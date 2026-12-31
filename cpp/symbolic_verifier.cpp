#include "symbolic_verifier.hpp"

#include "encoding.hpp"

#include <boost/dynamic_bitset.hpp>
#include <z3++.h>

#include <bit>
#include <chrono>
#include <cstdint>

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

// Integer expressions are lowered to signed bit-vectors that are as wide as the integers of the native evaluator. Both
// then agree on every value, also where arithmetic wraps around; with fewer bits a wrong program could be proven.
constexpr unsigned kWidth = 64;
// Quantified variables range over [0, 2^kMaxQuantifiedBits], below the sign bit of a lowered integer.
constexpr unsigned kMaxQuantifiedBits = 30;
constexpr std::int64_t kMaxQuantifiedValue = std::int64_t{1} << kMaxQuantifiedBits;
static_assert(kMaxQuantifiedBits < kWidth - 1);

using Bit = std::pair<z3::expr, z3::expr>;  // (value, care)

z3::expr balanced_sum(z3::context &ctx, std::vector<z3::expr> terms) {
    if (terms.empty()) return ctx.bv_val(0, kWidth);
    while (terms.size() > 1) {
        std::vector<z3::expr> next;
        next.reserve((terms.size() + 1) / 2);
        for (std::size_t i = 0; i + 1 < terms.size(); i += 2) {
            next.push_back(terms[i] + terms[i + 1]);
        }
        if (terms.size() % 2 == 1) {
            next.push_back(std::move(terms.back()));
        }
        terms = std::move(next);
    }
    return std::move(terms.front());
}

class Lowering {
public:
    Lowering(z3::context &ctx, const QuantifiedSpecification &specification)
        : ctx_(ctx), static_env_(specification.env), path_(ctx.bool_val(true)) {
        scalars_.resize(specification.env.scalars.size());
        is_static_slot_.assign(specification.env.scalars.size(), false);
        for (std::size_t slot = 0; slot < specification.static_slot_count; ++slot) {
            scalars_[slot] = bv(specification.env.scalars[slot]);
            is_static_slot_[slot] = true;
        }
        tuples_.resize(specification.env.tuples.size());
    }

    void bind_scalar(std::size_t slot, const z3::expr &value) {
        scalars_[slot] = value;
        is_static_slot_[slot] = false;
    }

    void bind_let_example(std::size_t slot, const Expr &ast) {
        if (const std::optional<std::int64_t> value = known_value(ast)) {
            static_env_.scalars[slot] = *value;
            scalars_[slot] = bv(*value);
            is_static_slot_[slot] = true;
        } else {
            scalars_[slot] = to_int(ast);
            is_static_slot_[slot] = false;
        }
    }

    void bind_tuple_cell(std::size_t tuple_slot, const z3::expr &value) {
        tuples_[tuple_slot].push_back(value);
    }

    // Conditions on the quantified variables, one of which holds wherever the native evaluator throws because an
    // expression divides by zero or reads outside a tuple, or because an input is null. Like that evaluator, they
    // leave out what is not evaluated: the branch of a conditional that is not taken, and the right operand of `&&` or
    // `||` if the left one decides.
    const std::vector<z3::expr> &failures() const {
        return failures_;
    }

    // Notes that the evaluation of what is being lowered fails where `condition` holds.
    void fail_where(const z3::expr &condition) {
        const z3::expr failure = condition.simplify();
        if (!failure.is_false()) failures_.push_back(path_ && failure);
    }

    // Lowers with `lower` what the native evaluator only evaluates where `condition` holds.
    template <typename Lower>
    decltype(auto) lower_where(const z3::expr &condition, const Lower &lower) {
        const PathScope scope(path_, condition);
        return lower();
    }

    z3::expr bv(std::int64_t value) const {
        return ctx_.bv_val(value, kWidth);
    }

    bool is_static(const Expr &expr) const {
        return std::visit(
            [&](const auto &n) -> bool {
                using T = std::decay_t<decltype(n)>;
                if constexpr (std::is_same_v<T, Expr::Literal>) {
                    return true;
                } else if constexpr (std::is_same_v<T, Expr::NullLiteral>) {
                    return false;
                } else if constexpr (std::is_same_v<T, Expr::ScalarVar>) {
                    return n.slot < is_static_slot_.size() && is_static_slot_[n.slot];
                } else if constexpr (std::is_same_v<T, Expr::Unary>) {
                    return is_static(*n.operand);
                } else if constexpr (std::is_same_v<T, Expr::Binary>) {
                    return is_static(*n.left) && is_static(*n.right);
                } else if constexpr (std::is_same_v<T, Expr::Ternary>) {
                    return is_static(*n.cond) && is_static(*n.then_expr) && is_static(*n.else_expr);
                } else if constexpr (std::is_same_v<T, Expr::RequiredBits> || std::is_same_v<T, Expr::Popcount> ||
                                     std::is_same_v<T, Expr::Bit>) {
                    return is_static(*n.arg);
                } else {
                    return false;  // tuple access, count, bits and state_bits depend on quantified variables
                }
            },
            expr.node);
    }

    std::int64_t static_value(const Expr &expr) const {
        return evaluate_scalar(expr, static_env_);
    }

    // The value of an expression without quantified variables; nullopt if it has some, or if its evaluation fails,
    // which only matters where the expression is evaluated at all.
    std::optional<std::int64_t> known_value(const Expr &expr) const {
        if (!is_static(expr)) return std::nullopt;
        try {
            return static_value(expr);
        } catch (const std::runtime_error &) {
            return std::nullopt;
        }
    }

    z3::expr to_int(const Expr &expr) {
        if (const std::optional<std::int64_t> value = known_value(expr)) return bv(*value);

        struct Visitor {
            Lowering *self;

            z3::expr operator()(const Expr::Literal &n) const {
                return self->bv(n.value);
            }

            static z3::expr operator()(const Expr::NullLiteral &) {
                throw std::runtime_error("null cannot be evaluated as a scalar");
            }

            z3::expr operator()(const Expr::ScalarVar &n) const {
                if (!self->scalars_[n.slot].has_value()) {
                    throw std::runtime_error("dataset expression uses a variable before it is defined");
                }
                return *self->scalars_[n.slot];
            }

            z3::expr operator()(const Expr::TupleIndex &n) const {
                const auto &cells = self->tuples_.at(n.tuple_slot);
                const std::optional<std::int64_t> known = self->known_value(*n.index);
                if (known.has_value() && *known >= 0 && std::cmp_less(*known, cells.size())) {
                    return cells[static_cast<std::size_t>(*known)];
                }
                const z3::expr idx = self->to_int(*n.index);
                self->fail_where(idx < self->bv(0) || idx >= self->bv(static_cast<std::int64_t>(cells.size())));
                if (cells.empty()) return self->bv(0);  // Any value will do, because the evaluation fails.
                auto select_range = [lowering = self, &cells, idx](this auto &recurse, std::size_t lo,
                                                                   std::size_t hi) -> z3::expr {
                    if (lo + 1 == hi) return cells[lo];
                    const std::size_t mid = lo + (hi - lo) / 2;
                    return z3::ite(idx < lowering->bv(static_cast<std::int64_t>(mid)), recurse(lo, mid),
                                   recurse(mid, hi));
                };
                return select_range(0, cells.size());
            }

            z3::expr operator()(const Expr::Unary &n) const {
                switch (n.op) {
                    case UnaryOp::LogicalNot:
                        return self->from_bool(!self->to_bool(*n.operand));
                    case UnaryOp::Negate:
                        return -self->to_int(*n.operand);
                    case UnaryOp::BitNot:
                        return ~self->to_int(*n.operand);
                }
                throw std::logic_error("unreachable unary operator");
            }

            z3::expr operator()(const Expr::Binary &n) const {
                if (n.op == BinaryOp::LogicalAnd) return self->from_bool(self->conjunction(n));
                if (n.op == BinaryOp::LogicalOr) return self->from_bool(self->disjunction(n));
                const z3::expr lhs = self->to_int(*n.left);
                const z3::expr rhs = self->to_int(*n.right);
                switch (n.op) {
                    case BinaryOp::Add:
                        return lhs + rhs;
                    case BinaryOp::Sub:
                        return lhs - rhs;
                    case BinaryOp::Mul:
                        return lhs * rhs;
                    case BinaryOp::Div:
                        self->fail_where(rhs == self->bv(0));
                        return z3::to_expr(self->ctx_, Z3_mk_bvsdiv(self->ctx_, lhs, rhs));
                    case BinaryOp::Mod:
                        self->fail_where(rhs == self->bv(0));
                        return z3::srem(lhs, rhs);
                    case BinaryOp::Shl:
                        return z3::shl(lhs, rhs);
                    case BinaryOp::Shr:
                        return z3::ashr(lhs, rhs);
                    case BinaryOp::Lt:
                        return self->from_bool(lhs < rhs);
                    case BinaryOp::Le:
                        return self->from_bool(lhs <= rhs);
                    case BinaryOp::Gt:
                        return self->from_bool(lhs > rhs);
                    case BinaryOp::Ge:
                        return self->from_bool(lhs >= rhs);
                    case BinaryOp::Eq:
                        return self->from_bool(lhs == rhs);
                    case BinaryOp::Ne:
                        return self->from_bool(lhs != rhs);
                    case BinaryOp::BitAnd:
                        return lhs & rhs;
                    case BinaryOp::BitXor:
                        return lhs ^ rhs;
                    case BinaryOp::BitOr:
                        return lhs | rhs;
                    case BinaryOp::LogicalAnd:
                    case BinaryOp::LogicalOr:
                        break;
                }
                throw std::logic_error("unreachable binary operator");
            }

            z3::expr operator()(const Expr::Ternary &n) const {
                return self->conditional(n, [this](const Expr &branch) { return self->to_int(branch); });
            }

            z3::expr operator()(const Expr::RequiredBits &n) const {
                if (!self->is_static(*n.arg)) {
                    throw std::runtime_error("required_bits() argument must not depend on quantified variables");
                }
                return self->to_int(*n.arg);  // It has no value (see `known_value`), and this notes the failure.
            }

            z3::expr operator()(const Expr::Popcount &n) const {
                const z3::expr arg = self->to_int(*n.arg);
                std::vector<z3::expr> terms;
                terms.reserve(kWidth);
                for (unsigned bit = 0; bit < kWidth; ++bit) {
                    terms.push_back(z3::zext(arg.extract(bit, bit), kWidth - 1));
                }
                return balanced_sum(self->ctx_, std::move(terms));
            }

            z3::expr operator()(const Expr::Count &n) const {
                const auto &cells = self->tuples_.at(n.tuple_slot);
                std::int64_t first = 0;
                if (n.start_index) {
                    if (!self->is_static(*n.start_index)) {
                        throw std::runtime_error("count() start index must not depend on quantified variables");
                    }
                    const std::optional<std::int64_t> start = self->known_value(*n.start_index);
                    if (!start.has_value()) static_cast<void>(self->to_int(*n.start_index));  // notes the failure
                    first = std::max<std::int64_t>(0, start.value_or(0));
                }
                const z3::expr target = self->to_int(*n.target);
                std::vector<z3::expr> terms;
                for (std::size_t cell = static_cast<std::size_t>(first); cell < cells.size(); ++cell) {
                    terms.push_back(z3::ite(cells[cell] == target, self->bv(1), self->bv(0)));
                }
                return balanced_sum(self->ctx_, std::move(terms));
            }

            z3::expr operator()(const Expr::Bit &n) const {
                return self->from_bool(self->to_bool(*n.arg));
            }

            static z3::expr operator()(const Expr::Bits &) {
                throw std::runtime_error("bit-list expression used where a scalar is required");
            }

            static z3::expr operator()(const Expr::StateBits &) {
                throw std::runtime_error("bit-list expression used where a scalar is required");
            }
        } const visitor{this};

        return std::visit(visitor, expr.node);
    }

    z3::expr to_bool(const Expr &expr) {
        if (const std::optional<std::int64_t> value = known_value(expr)) return ctx_.bool_val(*value != 0);
        if (const auto *unary = std::get_if<Expr::Unary>(&expr.node); unary != nullptr && unary->op == UnaryOp::LogicalNot) {
            return !to_bool(*unary->operand);
        }
        if (const auto *binary = std::get_if<Expr::Binary>(&expr.node)) {
            switch (binary->op) {
                case BinaryOp::LogicalAnd:
                    return conjunction(*binary);
                case BinaryOp::LogicalOr:
                    return disjunction(*binary);
                case BinaryOp::Lt:
                    return to_int(*binary->left) < to_int(*binary->right);
                case BinaryOp::Le:
                    return to_int(*binary->left) <= to_int(*binary->right);
                case BinaryOp::Gt:
                    return to_int(*binary->left) > to_int(*binary->right);
                case BinaryOp::Ge:
                    return to_int(*binary->left) >= to_int(*binary->right);
                case BinaryOp::Eq:
                    return to_int(*binary->left) == to_int(*binary->right);
                case BinaryOp::Ne:
                    return to_int(*binary->left) != to_int(*binary->right);
                default:
                    break;
            }
        }
        if (const auto *ternary = std::get_if<Expr::Ternary>(&expr.node)) {
            return conditional(*ternary, [this](const Expr &branch) { return to_bool(branch); });
        }
        if (const auto *bit = std::get_if<Expr::Bit>(&expr.node)) {
            return to_bool(*bit->arg);
        }
        return to_int(expr) != bv(0);
    }

    // Appends the (value, care) pairs produced by an input/output emitter.
    void emit(const Expr &expr, std::vector<Bit> &out) {
        if (std::holds_alternative<Expr::NullLiteral>(expr.node)) {
            out.emplace_back(ctx_.bool_val(false), ctx_.bool_val(false));
        } else if (const auto *bit = std::get_if<Expr::Bit>(&expr.node)) {
            out.emplace_back(to_bool(*bit->arg), ctx_.bool_val(true));
        } else if (const auto *bits = std::get_if<Expr::Bits>(&expr.node)) {
            emit_value_bits(to_int(*bits->value), static_width(*bits->width), out);
        } else if (const auto *state_bits = std::get_if<Expr::StateBits>(&expr.node)) {
            const unsigned width = static_width(*state_bits->width);
            for (const z3::expr &cell : tuples_.at(state_bits->tuple_slot)) {
                emit_value_bits(cell, width, out);
            }
        } else if (const auto *ternary = std::get_if<Expr::Ternary>(&expr.node)) {
            if (const std::optional<std::int64_t> known = known_value(*ternary->cond)) {
                emit(*known != 0 ? *ternary->then_expr : *ternary->else_expr, out);
                return;
            }
            const z3::expr cond = to_bool(*ternary->cond);
            std::vector<Bit> then_bits;
            std::vector<Bit> else_bits;
            lower_where(cond, [&] { emit(*ternary->then_expr, then_bits); });
            lower_where(!cond, [&] { emit(*ternary->else_expr, else_bits); });
            if (then_bits.size() != else_bits.size()) {
                throw std::runtime_error("ternary branches of a bit emitter must produce the same number of bits");
            }
            for (std::size_t idx = 0; idx < then_bits.size(); ++idx) {
                out.emplace_back(z3::ite(cond, then_bits[idx].first, else_bits[idx].first),
                                 z3::ite(cond, then_bits[idx].second, else_bits[idx].second));
            }
        } else {
            out.emplace_back(to_bool(expr), ctx_.bool_val(true));
        }
    }

private:
    // Adds `condition` to the path condition `path` for as long as it lives.
    class [[nodiscard, maybe_unused]] PathScope {
    public:
        PathScope(z3::expr &path, const z3::expr &condition) : path_(path), outer_(path) {
            path_ = outer_ && condition;
        }
        ~PathScope() { path_ = outer_; }

        PathScope(const PathScope &) = delete;
        PathScope(PathScope &&) = delete;

        PathScope &operator=(const PathScope &) = delete;
        PathScope &operator=(PathScope &&) = delete;

    private:
        z3::expr &path_;
        z3::expr outer_;
    };

    z3::context &ctx_;
    EvalEnv static_env_;
    std::vector<std::optional<z3::expr>> scalars_;
    std::vector<bool> is_static_slot_;
    std::vector<std::vector<z3::expr>> tuples_;
    z3::expr path_;  // holds where the expression that is being lowered is evaluated
    std::vector<z3::expr> failures_;

    z3::expr conjunction(const Expr::Binary &n) {
        if (const std::optional<std::int64_t> known = known_value(*n.left)) {
            return *known != 0 ? to_bool(*n.right) : ctx_.bool_val(false);
        }
        const z3::expr left = to_bool(*n.left);
        return left && lower_where(left, [&] { return to_bool(*n.right); });
    }

    z3::expr disjunction(const Expr::Binary &n) {
        if (const std::optional<std::int64_t> known = known_value(*n.left)) {
            return *known != 0 ? ctx_.bool_val(true) : to_bool(*n.right);
        }
        const z3::expr left = to_bool(*n.left);
        return left || lower_where(!left, [&] { return to_bool(*n.right); });
    }

    // `lower` turns a branch into an expression.
    template <typename Lower>
    z3::expr conditional(const Expr::Ternary &n, const Lower &lower) {
        if (const std::optional<std::int64_t> known = known_value(*n.cond)) {
            return lower(*known != 0 ? *n.then_expr : *n.else_expr);
        }
        const z3::expr cond = to_bool(*n.cond);
        const z3::expr then_value = lower_where(cond, [&] { return lower(*n.then_expr); });
        const z3::expr else_value = lower_where(!cond, [&] { return lower(*n.else_expr); });
        return z3::ite(cond, then_value, else_value);
    }

    z3::expr from_bool(const z3::expr &cond) const {
        return z3::ite(cond, bv(1), bv(0));
    }

    unsigned static_width(const Expr &expr) const {
        if (!is_static(expr)) throw std::runtime_error("bit widths must not depend on quantified variables");
        const std::int64_t width = static_value(expr);
        if (width < 0) throw std::runtime_error("bits() width must be non-negative");
        return static_cast<unsigned>(width);
    }

    void emit_value_bits(const z3::expr &value, unsigned width, std::vector<Bit> &out) const {
        for (unsigned bit = 0; bit < width; ++bit) {
            const unsigned source = std::min(bit, kWidth - 1);  // the bits beyond the integer replicate its sign bit
            out.emplace_back(value.extract(source, source) == ctx_.bv_val(1, 1), ctx_.bool_val(true));
        }
    }
};

unsigned bits_for_max(std::int64_t max_value) {
    return std::max(
        1U, static_cast<unsigned>(std::bit_width(static_cast<std::uint64_t>(std::max<std::int64_t>(0, max_value)))));
}

// The value of a lookup table as a multiplexer tree over its rows, one level per operand; the last operand is folded
// into the leaves. `row` holds the values of the operands before `slot`.
z3::expr lut_mux(z3::context &ctx, int table, std::span<const z3::expr, kLutOperands> selects, int slot = 0,
                 int row = 0) {
    const auto row_value = [&](int index) { return ((table >> index) & 1) != 0; };
    const z3::expr &select = selects[static_cast<std::size_t>(slot)];
    const int if_set_row = row | lut_slot_bit(slot);
    if (slot + 1 == kLutOperands) {
        if (row_value(row) == row_value(if_set_row)) return ctx.bool_val(row_value(row));
        return row_value(if_set_row) ? select : !select;
    }
    const z3::expr if_clear = lut_mux(ctx, table, selects, slot + 1, row);
    const z3::expr if_set = lut_mux(ctx, table, selects, slot + 1, if_set_row);
    return z3::ite(select, if_set, if_clear);
}

}  // namespace

SymbolicVerifier::SymbolicVerifier(std::shared_ptr<const QuantifiedSpecification> specification)
    : specification_(std::move(specification)), where_(ctx_.bool_val(true)) {
    if (!specification_) throw std::invalid_argument("SymbolicVerifier requires a quantified specification");
    Lowering lowering(ctx_, *specification_);

    // Declares one narrow variable per quantified scalar/cell and constrains it to [start, end).
    const auto declare_range = [&](const std::string &name, std::int64_t start, std::int64_t end) -> z3::expr {
        if (start < 0 || end > kMaxQuantifiedValue) {
            throw std::runtime_error(std::format(
                "quantifier domain is outside the supported symbolic range [0, 2^{}]", kMaxQuantifiedBits));
        }
        if (end <= start) {
            ranges_.push_back(ctx_.bool_val(false));
            return ctx_.bv_const(name.c_str(), 1);
        }
        const unsigned width = bits_for_max(end - 1);
        const z3::expr raw = ctx_.bv_const(name.c_str(), width);
        if (start > 0) ranges_.push_back(z3::uge(raw, ctx_.bv_val(start, width)));
        if (end < (std::int64_t{1} << width)) ranges_.push_back(z3::ult(raw, ctx_.bv_val(end, width)));
        return raw;
    };
    const auto scalar_name = [](std::size_t slot) { return std::format("q_s{}", slot); };
    const auto widen = [&](const z3::expr &raw) { return z3::zext(raw, kWidth - raw.get_sort().bv_size()); };

    for (const Quantifier &quantifier : specification_->quantifiers) {
        std::visit(
            [&](const auto &q) {
                using T = std::decay_t<decltype(q)>;
                if constexpr (std::is_same_v<T, Quantifier::Range>) {
                    const z3::expr raw = declare_range(scalar_name(q.slot), q.start, q.end);
                    lowering.bind_scalar(q.slot, widen(raw));
                    bindings_.push_back({VarBinding::Kind::Scalar, q.slot, 0, raw});
                } else if constexpr (std::is_same_v<T, Quantifier::Values>) {
                    if (q.values.empty()) {
                        ranges_.push_back(ctx_.bool_val(false));
                    }
                    std::int64_t max_value = 0;
                    for (const std::int64_t value : q.values) {
                        if (value < 0 || value > kMaxQuantifiedValue) {
                            throw std::runtime_error("quantifier value is outside the supported symbolic range");
                        }
                        max_value = std::max(max_value, value);
                    }
                    const unsigned width = bits_for_max(max_value);
                    const z3::expr raw = ctx_.bv_const(scalar_name(q.slot).c_str(), width);
                    z3::expr any = ctx_.bool_val(false);
                    for (const std::int64_t value : q.values)
                        any = any || (raw == ctx_.bv_val(value, width));
                    ranges_.push_back(any);
                    lowering.bind_scalar(q.slot, widen(raw));
                    bindings_.push_back({VarBinding::Kind::Scalar, q.slot, 0, raw});
                } else {
                    for (std::size_t cell = 0; cell < q.size; ++cell) {
                        const z3::expr raw = declare_range(
                            std::format("q_t{}_{}", q.tuple_slot, cell), q.start, q.end);
                        lowering.bind_tuple_cell(q.tuple_slot, widen(raw));
                        bindings_.push_back({VarBinding::Kind::TupleCell, q.tuple_slot, cell, raw});
                    }
                }
            },
            quantifier.domain);
    }

    for (const auto &[slot, ast] : specification_->example_lets) {
        lowering.bind_let_example(slot, *ast);
    }
    if (specification_->where) where_ = lowering.to_bool(*specification_->where);

    std::vector<Bit> input_bits;
    std::vector<Bit> output_bits;
    lowering.lower_where(where_, [&] {
        for (const auto &ast : specification_->inputs) lowering.emit(*ast, input_bits);
        for (const auto &ast : specification_->outputs) lowering.emit(*ast, output_bits);
        for (const auto &[value, care] : input_bits) lowering.fail_where(!care);  // An input cannot be null.
    });
    if (static_cast<int>(input_bits.size()) != specification_->num_inputs ||
        static_cast<int>(output_bits.size()) != specification_->num_outputs) {
        throw std::runtime_error("Example length does not match declared input/output sizes");
    }
    for (const auto &[value, care] : input_bits) input_values_.push_back(value);
    for (const auto &[value, care] : output_bits) {
        output_values_.push_back(value);
        output_cares_.push_back(care);
    }
    failures_ = lowering.failures();
}

SymbolicVerifier::Answer SymbolicVerifier::find_assignment(const z3::expr &condition, std::optional<int> timeout_ms,
                                                           ProfileData *profile) {
    if (timeout_ms.has_value() && *timeout_ms <= 0) return {};
    // Every query has a solver of its own: once Z3 has given up on a check, the next one of the same solver may return
    // a model that does not satisfy the constraints.
    z3::solver solver = make_solver(ctx_);
    for (const z3::expr &range : ranges_) solver.add(range);
    solver.add(condition);
    if (timeout_ms.has_value()) solver.set("timeout", static_cast<unsigned>(*timeout_ms));
    if (profile != nullptr) ++profile->symbolic_verifier_checks;

    Answer answer{.result = solver.check(), .assignment = std::nullopt};
    if (answer.result != z3::sat) return answer;
    const z3::model model = solver.get_model();
    EvalEnv &env = answer.assignment.emplace(specification_->env);
    for (const VarBinding &binding : bindings_) {
        const auto value = static_cast<std::int64_t>(model.eval(binding.raw, true).get_numeral_uint64());
        if (binding.kind == VarBinding::Kind::Scalar) {
            env.scalars[binding.slot] = value;
        } else {
            env.tuples[binding.slot][binding.cell] = value;
        }
    }
    return answer;
}

bool SymbolicVerifier::prove_defined(std::optional<int> timeout_ms, ProfileData *profile) {
    if (failures_.empty()) return true;
    const ScopedTimer timer(profile == nullptr ? nullptr : &profile->symbolic_verifier_seconds);
    z3::expr_vector any(ctx_);
    for (const z3::expr &failure : failures_) any.push_back(failure);
    Answer answer = find_assignment(z3::mk_or(any), timeout_ms, profile);
    if (answer.result == z3::unknown) return false;
    if (answer.assignment.has_value()) {
        static_cast<void>(specification_->example_at(*answer.assignment));  // throws, and says what is wrong
        throw std::logic_error("the native evaluator accepts what its symbolic counterpart rejects");
    }
    failures_.clear();  // None of them can occur.
    return true;
}

std::vector<Example> SymbolicVerifier::find_counterexamples(const Program &program, std::size_t max_counterexamples,
                                                            std::optional<int> timeout_ms, ProfileData *profile,
                                                            bool *gave_up) {
    if (gave_up != nullptr) *gave_up = false;
    const auto give_up = [&]() -> std::vector<Example> {
        if (gave_up == nullptr) throw std::runtime_error("symbolic verification returned unknown");
        *gave_up = true;
        return {};
    };
    if (!prove_defined(timeout_ms, profile)) return give_up();

    const ScopedTimer timer(profile == nullptr ? nullptr : &profile->symbolic_verifier_seconds);
    const int num_inputs = specification_->num_inputs;
    const int num_outputs = specification_->num_outputs;
    if (static_cast<int>(program.outputs.size()) != num_outputs) {
        throw std::invalid_argument("program output count does not match the dataset");
    }

    // Wire 0 is constant one, wires 1..n are the inputs, the rest are the program's instructions.
    std::vector<z3::expr> wires;
    wires.reserve(1 + input_values_.size() + program.instrs.size());
    wires.push_back(ctx_.bool_val(true));
    for (const z3::expr &input : input_values_) wires.push_back(input);
    const auto wire = [&](int source) -> const z3::expr & {
        if (source < 0 || static_cast<std::size_t>(source) >= wires.size()) {
            throw std::invalid_argument("program references an undefined source");
        }
        return wires[static_cast<std::size_t>(source)];
    };
    for (const Instruction &instr : program.instrs) {
        const z3::expr left = wire(instr.s1);
        const z3::expr right = wire(instr.s2);
        switch (instr.op) {
            case kOpAnd:
                wires.push_back(left && right);
                break;
            case kOpXor:
                wires.push_back(left != right);
                break;
            case kOpOr:
                wires.push_back(left || right);
                break;
            case kOpLut: {
                const std::array<z3::expr, kLutOperands> selects{left, right, wire(instr.s3)};
                wires.push_back(lut_mux(ctx_, instr.table, selects));
                break;
            }
            default:
                throw std::invalid_argument("program uses an unknown operator");
        }
    }

    z3::expr miter = ctx_.bool_val(false);
    for (int out_idx = 0; out_idx < num_outputs; ++out_idx) {
        const auto idx = static_cast<std::size_t>(out_idx);
        miter = miter || (output_cares_[idx] && (wire(program.outputs[idx]) != output_values_[idx]));
    }

    std::vector<Example> counterexamples;
    Answer answer = find_assignment(where_ && miter, timeout_ms, profile);
    if (answer.result == z3::unknown) return give_up();
    if (!answer.assignment.has_value()) return counterexamples;

    EvalEnv &env = *answer.assignment;
    std::optional<Example> primary = specification_->example_at(env);
    if (!primary.has_value()) {
        throw std::runtime_error("symbolic counterexample violates the dataset's where clause");
    }
    if (verify_program(program, std::span<const Example>(&*primary, 1), num_inputs, num_outputs).empty()) {
        throw std::runtime_error("symbolic counterexample is not reproducible by the native evaluator");
    }

    std::set<boost::dynamic_bitset<>> seen_inputs;
    seen_inputs.insert(primary->inputs);
    counterexamples.push_back(std::move(*primary));

    const std::size_t target_count = std::max<std::size_t>(max_counterexamples, 1);
    if (counterexamples.size() < target_count) {
        auto try_neighbor = [&](EvalEnv &candidate_env) {
            if (counterexamples.size() >= target_count) return;
            std::optional<Example> neighbor = specification_->example_at(candidate_env);
            if (!neighbor.has_value()) return;
            if (seen_inputs.contains(neighbor->inputs)) return;
            if (!verify_program(program, std::span<const Example>(&*neighbor, 1), num_inputs, num_outputs).empty()) {
                seen_inputs.insert(neighbor->inputs);
                counterexamples.push_back(std::move(*neighbor));
            }
        };

        for (const Quantifier &quantifier : specification_->quantifiers) {
            if (counterexamples.size() >= target_count) break;
            std::visit(
                [&](const auto &q) {
                    using T = std::decay_t<decltype(q)>;
                    if constexpr (std::is_same_v<T, Quantifier::Range>) {
                        const std::int64_t orig = env.scalars[q.slot];
                        for (const std::int64_t cand : {orig - 1, orig + 1, orig ^ 1, q.start, q.end - 1}) {
                            if (cand >= q.start && cand < q.end && cand != orig) {
                                env.scalars[q.slot] = cand;
                                try_neighbor(env);
                            }
                        }
                        env.scalars[q.slot] = orig;
                    } else if constexpr (std::is_same_v<T, Quantifier::Values>) {
                        const std::int64_t orig = env.scalars[q.slot];
                        for (const std::int64_t cand : q.values) {
                            if (cand != orig) {
                                env.scalars[q.slot] = cand;
                                try_neighbor(env);
                            }
                        }
                        env.scalars[q.slot] = orig;
                    } else {
                        for (std::size_t cell = 0; cell < q.size && counterexamples.size() < target_count; ++cell) {
                            const std::int64_t orig = env.tuples[q.tuple_slot][cell];
                            for (const std::int64_t cand : {orig - 1, orig + 1, q.start, q.end - 1}) {
                                if (cand >= q.start && cand < q.end && cand != orig) {
                                    env.tuples[q.tuple_slot][cell] = cand;
                                    try_neighbor(env);
                                }
                            }
                            env.tuples[q.tuple_slot][cell] = orig;
                        }
                    }
                },
                quantifier.domain);
        }
    }

    if (profile != nullptr) profile->symbolic_counterexamples += counterexamples.size();
    return counterexamples;
}

VerificationOracle::VerificationOracle(std::span<const Example> initial_examples, int num_inputs, int num_outputs,
                                       SymbolicVerifier *verifier, ProfileData *profile)
    : examples_(initial_examples.begin(), initial_examples.end()),
      packed_(pack_examples(examples_, num_inputs, num_outputs)),
      num_inputs_(num_inputs),
      num_outputs_(num_outputs),
      verifier_(verifier),
      profile_(profile) {}

void VerificationOracle::mark_verified(const std::string &key) {
    if (!key.empty()) verified_keys_.insert(key);
}

void VerificationOracle::add_examples(std::span<const Example> learned) {
    if (learned.empty()) return;
    examples_.reserve(examples_.size() + learned.size());
    for (const Example &ex : learned) {
        examples_.push_back(ex);
        packed_.append_example(ex);
    }
    ++basis_generation_;
}

bool VerificationOracle::verify_candidate(const Program &candidate, const std::string &canonical_key,
                                          std::optional<int> timeout_ms, std::size_t max_counterexamples) {
    if (!verify_program_packed_ok(candidate, packed_, num_outputs_)) {
        return false;
    }
    if (verifier_ == nullptr) {
        return true;
    }
    if (!canonical_key.empty() && verified_keys_.contains(canonical_key)) {
        return true;
    }
    bool gave_up = false;
    const std::vector<Example> counterexamples =
        verifier_->find_counterexamples(candidate, max_counterexamples, timeout_ms, profile_, &gave_up);
    if (gave_up) {
        if (!timeout_ms.has_value()) throw Interrupted();  // Without a limit, it was Ctrl-C (or a lack of memory).
        return false;
    }
    if (counterexamples.empty()) {
        if (!canonical_key.empty()) verified_keys_.insert(canonical_key);
        return true;
    }
    add_examples(counterexamples);
    return false;
}
