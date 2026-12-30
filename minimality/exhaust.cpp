// Exhaustive search for a Program of m gates, over sets of gate functions instead of Programs.
//
//   exhaust EXAMPLES LENGTH [--threads N] [--log FILE] [--sample P SEED] [--no-symmetry] [--all] [--replay PROGRAMS]
//
// EXAMPLES has one line per Example, at most 128: the Input bits, a space and the Output bit (exhaust.py writes it).
// The search for LENGTH gates relies on the refutation of every smaller Length.  README.md in this directory explains
// the method and argues why it misses nothing; the comments here connect the code with that text and use its words.
//
//   --log FILE         append a line for every finished task, and skip the tasks that FILE already lists
//   --sample P SEED    run a random share P of the tasks, to estimate the work
//   --all              find and print every Program of this Length, as sets of functions, instead of stopping at one
//   --replay PROGRAMS  test: does the search find each of these Programs of LENGTH gates, among their gate functions?
//
// Exit status: 20 if no Program of this Length exists, 10 if one was found, 2 if not every task was run or on an error;
// with --replay, 0 if no Program is missed and 1 otherwise.
//
//   g++ -O3 -march=native -std=c++20 exhaust.cpp -o exhaust -pthread          (needs AVX2)
#include <immintrin.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Vec = __m256i;

constexpr int MAX_GATES = 16, MAX_SOURCES = 28, MAX_OPTIONS = 1024;
constexpr int PAIRS_PER_VEC = 256, MAX_PAIR_VECS = 16;  // 128 Examples have at most 64 * 64 = 4096 on/off pairs
constexpr int WORDS = 4;                                // 64-bit words per Vec

Vec zero() {
    return _mm256_setzero_si256();
}
bool isZero(Vec v) {
    return _mm256_testz_si256(v, v) != 0;
}
Vec without(Vec v, Vec removed) {
    return _mm256_andnot_si256(removed, v);
}

// ---------------------------------------------------------------------------------------------------- the problem

// The values of a function on the Examples, one bit each.
struct Values {
    u64 lo = 0, hi = 0;
    constexpr bool operator==(const Values &) const = default;
    constexpr bool at(int e) const {
        return ((e < 64 ? lo >> e : hi >> (e - 64)) & 1) != 0;
    }
    void set(int e) {
        (e < 64 ? lo : hi) |= u64{1} << (e & 63);
    }
};

using Pair = std::pair<int, int>;  // an Example with Output 1 and one with Output 0

struct Problem {
    int inputs = 0, examples = 0;
    Values all, target;
    std::vector<Values> input;
    u64 fingerprint = 0;                       // of the Examples, in any order
    u32 essential = 0;                         // the inputs that every Program must read
    std::vector<std::vector<int>> symmetries;  // input permutations that keep the problem, as maps of the Examples
    std::vector<Pair> pairs;                   // every on/off pair; the first PAIRS_PER_VEC form the quick filter
    int pairVecs() const {
        return static_cast<int>((pairs.size() + PAIRS_PER_VEC - 1) / PAIRS_PER_VEC);
    }
};

[[noreturn]] void fail(const std::string &message) {
    std::fprintf(stderr, "exhaust: %s\n", message.c_str());
    std::exit(2);
}

Problem readProblem(const std::string &path) {
    Problem p;
    std::vector<std::vector<int>> rows;
    std::vector<int> outputs;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream fields(line);
        std::string bits;
        int output = -1;
        if (!(fields >> bits >> output) || (output != 0 && output != 1)) fail("cannot read the line: " + line);
        rows.emplace_back();
        for (const char c : bits) {
            if (c != '0' && c != '1') fail("cannot read the line: " + line);
            rows.back().push_back(c - '0');
        }
        if (rows.back().size() != rows.front().size()) fail("the Examples differ in their number of Inputs");
        outputs.push_back(output);
        u64 hash = 0xcbf29ce484222325ull;  // FNV-1a
        for (const char c : bits + ' ' + std::to_string(output))
            hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
        p.fingerprint += hash;
    }
    if (rows.empty() || rows.size() > 128) fail("the search needs 1 to 128 Examples");
    p.inputs = static_cast<int>(rows[0].size());
    p.examples = static_cast<int>(rows.size());
    p.input.resize(static_cast<std::size_t>(p.inputs));
    std::map<std::vector<int>, int> index;
    std::vector<int> on, off;
    for (int e = 0; e < p.examples; ++e) {
        if (!index.emplace(rows[e], e).second) fail("an Example occurs twice");
        p.all.set(e);
        (outputs[e] ? on : off).push_back(e);
        if (outputs[e]) p.target.set(e);
        for (int i = 0; i < p.inputs; ++i)
            if (rows[e][i]) p.input[i].set(e);
    }
    for (const int a : on)
        for (const int b : off)
            p.pairs.emplace_back(a, b);
    if (p.pairs.empty()) fail("the target is constant");
    for (const Values &v : p.input)
        if (v == p.target) fail("the target is an input");
    for (int i = 0; i < p.inputs; ++i)
        for (int e = 0; e < p.examples; ++e) {
            auto row = rows[e];
            row[i] ^= 1;
            const auto other = index.find(row);
            if (other != index.end() && outputs[other->second] != outputs[e]) p.essential |= u32{1} << i;
        }
    std::vector<int> order(static_cast<std::size_t>(p.inputs));
    for (int i = 0; i < p.inputs; ++i)
        order[i] = i;
    while (std::next_permutation(order.begin(), order.end())) {
        std::vector<int> map(rows.size());
        bool keeps = true;
        for (int e = 0; e < p.examples && keeps; ++e) {
            std::vector<int> row(rows[e].size());
            for (int i = 0; i < p.inputs; ++i)
                row[order[i]] = rows[e][i];
            const auto image = index.find(row);
            keeps = image != index.end() && outputs[image->second] == outputs[e];
            if (keeps) map[e] = image->second;
        }
        if (keeps) p.symmetries.push_back(map);
    }
    return p;
}

Values permuted(const Values &v, const std::vector<int> &map) {
    Values result;
    for (std::size_t e = 0; e < map.size(); ++e)
        if (v.at(static_cast<int>(e))) result.set(map[e]);
    return result;
}

// ----------------------------------------------------------------------------------------------------- the search

struct Gate {
    std::uint8_t a, b, op;  // op: 0 AND, 1 OR, 2 XOR; b == NOT_GATE: XOR(1, a)
};
constexpr std::uint8_t NOT_GATE = 255;

Vec apply(int op, Vec x, Vec y) {
    return op == 0 ? _mm256_and_si256(x, y) : op == 1 ? _mm256_or_si256(x, y) : _mm256_xor_si256(x, y);
}

// An option: a function that one more gate can compute.  Its Values, and its values on the first (p) and the second (q)
// members of the pairs of the quick filter.  It separates a pair where p and q differ.
struct Option {
    Vec values, p, q;
    Gate gate;
    Values get() const {
        alignas(32) u64 w[WORDS];
        _mm256_store_si256(reinterpret_cast<Vec *>(w), values);
        return {w[0], w[1]};
    }
};

// The values of a source on the members of all pairs, and the pairs that it separates.
struct PairValues {
    Vec p[MAX_PAIR_VECS], q[MAX_PAIR_VECS], separates[MAX_PAIR_VECS];
};

struct Statistics {
    u64 tested[MAX_GATES + 1] = {}, kept[MAX_GATES + 1] = {}, programs = 0;
};

// Functions that separate the pairs of the quick filter, but not every pair.
using FalsePositive = std::vector<Values>;

class Search {
public:
    Statistics statistics;
    std::vector<std::string> found;
    bool useSymmetry = true;
    const std::vector<Values> *only = nullptr;  // if set, gates may compute only these functions
    int taskLevel = 0;                          // partial Programs of this many gates are tasks,
    std::function<bool()> claim;                // which this function accepts or declines
    std::atomic<bool> *stop = nullptr;  // ends the search of every thread; set by the first Program unless `all`
    bool all = false;
    std::vector<FalsePositive> *falsePositives = nullptr;  // if set, dive: follow each branch down to this many gates
    std::size_t falsePositivesWanted = 0;                  // with a probability that makes it about two per node
    int diveDepth = 0;
    std::minstd_rand random;

    Search(const Problem &problem, int length)
        : P(problem), m(length), pairVecs(problem.pairVecs()), levels(MAX_GATES) {
        if (m > MAX_GATES || P.inputs + m > MAX_SOURCES) fail("too many gates or inputs");
        lastMask = pairMask(P.pairs.size() - static_cast<std::size_t>(pairVecs - 1) * PAIRS_PER_VEC);
        quickPairs = pairVecs == 1 ? lastMask : _mm256_set1_epi64x(-1);
        for (auto &slot : table)
            slot = VACANT;
        setSource(P.all, ones, onesPairs);
        insert({0, 0});
        insert(P.all);
        for (int i = 0; i < P.inputs; ++i) {
            setSource(P.input[i], source[i], pairs[i]);
            index(i);
            insert(P.input[i]);
        }
    }

    void run() {
        std::vector<int> group;
        for (std::size_t s = 0; useSymmetry && s < P.symmetries.size(); ++s)
            group.push_back(static_cast<int>(s));
        node(0, nullptr, nullptr, 0, P.essential, group);
    }

private:
    struct Level {
        Option list[MAX_OPTIONS];
        int count = 0;
    };
    static constexpr int HASH_BITS = 12;
    static constexpr Values VACANT{~u64{0}, ~u64{0}};

    const Problem &P;
    const int m, pairVecs;
    // The sources: the constant 1 is kept apart from the Inputs and the chosen gates.
    Option source[MAX_SOURCES], ones;
    PairValues pairs[MAX_SOURCES], onesPairs;
    Vec quick[MAX_SOURCES];                              // pairs[s].separates[0]
    alignas(32) u64 quickWord[WORDS][MAX_SOURCES] = {};  // the same, by word
    Gate gate[MAX_SOURCES] = {};
    std::vector<Level> levels;
    Values table[1 << HASH_BITS];  // the functions that must not be offered again
    // The supports of the current node, see cover().
    std::vector<u32> full, tight;
    bool roomy = false;
    Vec lastMask, quickPairs;  // the pairs in the last and in the first Vec

    void setSource(const Values &v, Option &s, PairValues &on) const {
        for (int j = 0; j < pairVecs; ++j) {
            alignas(32) u64 p[WORDS] = {}, q[WORDS] = {};
            for (int i = 0; i < PAIRS_PER_VEC && static_cast<std::size_t>(j * PAIRS_PER_VEC + i) < P.pairs.size();
                 ++i) {
                const Pair &pair = P.pairs[static_cast<std::size_t>(j * PAIRS_PER_VEC + i)];
                p[i / 64] |= static_cast<u64>(v.at(pair.first)) << (i % 64);
                q[i / 64] |= static_cast<u64>(v.at(pair.second)) << (i % 64);
            }
            on.p[j] = _mm256_load_si256(reinterpret_cast<const Vec *>(p));
            on.q[j] = _mm256_load_si256(reinterpret_cast<const Vec *>(q));
            on.separates[j] = _mm256_xor_si256(on.p[j], on.q[j]);
        }
        s = {_mm256_set_epi64x(0, 0, static_cast<long long>(v.hi), static_cast<long long>(v.lo)), on.p[0], on.q[0], {}};
    }
    void index(int s) {  // after a change of source s
        quick[s] = pairs[s].separates[0];
        alignas(32) u64 word[WORDS];
        _mm256_store_si256(reinterpret_cast<Vec *>(word), quick[s]);
        for (int w = 0; w < WORDS; ++w)
            quickWord[w][s] = word[w];
    }

    // ------------------------------------------------------------------ a hash set of functions, erased last in first
    // out
    static u32 slotOf(const Values &v) {
        return static_cast<u32>(((v.lo ^ (v.hi << 29 | v.hi >> 35)) * 0x9E3779B97F4A7C15ull) >> (64 - HASH_BITS));
    }
    static u32 nextSlot(u32 i) {
        return (i + 1) & ((1u << HASH_BITS) - 1);
    }
    bool contains(const Values &v) const {
        if (v == VACANT) return true;  // the constant 1 on 128 Examples
        for (u32 i = slotOf(v);; i = nextSlot(i)) {
            if (table[i] == v) return true;
            if (table[i] == VACANT) return false;
        }
    }
    void insert(const Values &v) {
        if (v == VACANT) return;
        u32 i = slotOf(v);
        while (!(table[i] == VACANT))
            i = nextSlot(i);
        table[i] = v;
    }
    void eraseLastInserted(const Values &v) {
        u32 i = slotOf(v);
        while (!(table[i] == v))
            i = nextSlot(i);
        table[i] = VACANT;
    }

    // ------------------------------------------------------------------------------------------ the support filter
    Vec quickUnion(u32 set) const {
        Vec d = zero();
        for (; set; set &= set - 1)
            d = _mm256_or_si256(d, quick[__builtin_ctz(set)]);
        return d;
    }
    Vec openPairs(int j, u32 set) const {  // the pairs of the j-th Vec that no source of `set` separates
        Vec d = zero();
        for (; set; set &= set - 1)
            d = _mm256_or_si256(d, pairs[__builtin_ctz(set)].separates[j]);
        return without(j == pairVecs - 1 ? lastMask : _mm256_set1_epi64x(-1), d);
    }
    // Do the option and the sources of `set`, which separate the quick pairs, separate the others too?
    bool separateRest(const Gate &g, u32 set) const {
        const PairValues &a = pairs[g.a], &b = g.b == NOT_GATE ? onesPairs : pairs[g.b];
        for (int j = 1; j < pairVecs; ++j) {
            const Vec d = _mm256_xor_si256(apply(g.op, a.p[j], b.p[j]), apply(g.op, a.q[j], b.q[j]));
            if (!isZero(without(openPairs(j, set), d))) return false;
        }
        return true;
    }

    // List the supports: the sets of sources that contain `chosen` and separate every pair.  `open` holds the quick
    // pairs that `chosen` leaves, and `picks` more sources may join it.  Some source of the support separates the first
    // open pair; each is tried in turn and is not `allowed` in the later branches, so that a support is listed once.
    //   full:  supports without a pick to spare, checked on the quick pairs only (the gates over them are checked
    //   fully) tight: supports with one pick to spare roomy: there is a support with two picks to spare
    void cover(Vec open, u32 chosen, u32 allowed, int picks, int sources) {
        u32 separators = 0;
        const int zeroWords = _mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpeq_epi64(open, zero())));
        if (zeroWords != (1 << WORDS) - 1) {
            const int w = __builtin_ctz(~static_cast<unsigned>(zeroWords));
            alignas(32) u64 word[WORDS];
            _mm256_store_si256(reinterpret_cast<Vec *>(word), open);
            const __m128i shift = _mm_cvtsi32_si128(63 - __builtin_ctzll(word[w]));
            for (int s = 0; s < sources; s += 4) {
                const Vec words = _mm256_load_si256(reinterpret_cast<const Vec *>(quickWord[w] + s));
                separators |= static_cast<u32>(_mm256_movemask_pd(_mm256_castsi256_pd(_mm256_sll_epi64(words, shift))))
                              << s;
            }
        } else if (picks == 0) {
            full.push_back(chosen);
            if (falsePositives) keepFalsePositive(chosen);
            return;
        } else {
            int j = 1;
            while (j < pairVecs && isZero(openPairs(j, chosen)))
                ++j;
            if (j >= pairVecs) {
                if (picks == 1)
                    tight.push_back(chosen);
                else
                    roomy = true;
                return;
            }
            alignas(32) u64 word[WORDS];
            _mm256_store_si256(reinterpret_cast<Vec *>(word), openPairs(j, chosen));
            int w = 0;
            while (word[w] == 0)
                ++w;
            for (int s = 0; s < sources; ++s) {
                alignas(32) u64 other[WORDS];
                _mm256_store_si256(reinterpret_cast<Vec *>(other), pairs[s].separates[j]);
                separators |= static_cast<u32>(other[w] >> __builtin_ctzll(word[w]) & 1) << s;
            }
        }
        for (u32 rest = separators & allowed; rest && !roomy; rest &= rest - 1) {
            const int s = __builtin_ctz(rest);
            const Vec left = without(open, quick[s]);
            allowed &= ~(u32{1} << s);
            if (picks > 1 || isZero(left)) cover(left, chosen | u32{1} << s, allowed, picks - 1, sources);
        }
    }

    // ------------------------------------------------------------------------------------------------ the search tree
    // k gates are chosen; `need` are the sources that a later gate must still read.  `inherited` holds the options of
    // the parent, those from `from` on being allowed here (through `order`, if given).
    void node(int k, const Level *inherited, const std::vector<int> *order, int from, u32 need,
              const std::vector<int> &group) {
        const int N = P.inputs + k, later = m - k - 1;  // `later` gates follow the one chosen here
        Level &level = levels[static_cast<std::size_t>(k)];
        level.count = 0;

        // The support filter.  The gate chosen here and the later ones read at most later + 2 of the sources, among
        // them all of `need`, and what they read must separate every pair: such a set is a support.  A gate over a and
        // b leaves at most `later` sources of its support to the later gates, and with these it must still separate
        // every pair.
        const int size = later + 2, unread = __builtin_popcount(need);
        if (unread > size) return;
        full.clear(), tight.clear(), roomy = false;
        const u32 everySource = (u32{1} << N) - 1;
        cover(without(quickPairs, quickUnion(need)), need, everySource & ~need, size - unread, N);
        if (!roomy)  // the supports without a spare pick include every extension of those with one
            for (const u32 support : tight)
                for (u32 rest = everySource & ~support; rest; rest &= rest - 1)
                    full.push_back(support | (rest & -rest));
        // Can the later gates read the option, which separates d, and the sources `rest`, which separate r?
        const auto completes = [&](const Option &c, Vec d, u32 rest, Vec r) {
            return _mm256_testc_si256(_mm256_or_si256(d, r), quickPairs) != 0 && separateRest(c.gate, rest);
        };
        const auto viable = [&](const Option &c) {
            if (roomy) return true;
            const u32 a = u32{1} << c.gate.a, b = c.gate.b == NOT_GATE ? 0 : u32{1} << c.gate.b;
            const Vec d = _mm256_xor_si256(c.p, c.q);
            for (const u32 support : tight) {
                if ((support & (a | b)) != (a | b)) continue;
                if (b == 0 || completes(c, d, support & ~a, quickUnion(support & ~a)) ||
                    completes(c, d, support & ~b, quickUnion(support & ~b)))
                    return true;
            }
            for (const u32 support : full)
                if (b != 0 && (support & (a | b)) == (a | b) &&
                    completes(c, d, support & ~(a | b), quickUnion(support & ~(a | b))))
                    return true;
            return false;
        };
        for (int j = from; inherited && j < inherited->count; ++j) {
            const int i = order ? (*order)[static_cast<std::size_t>(j)] : j;
            if (i < 0) continue;
            ++statistics.tested[k + 1];
            if (viable(inherited->list[i])) level.list[level.count++] = inherited->list[i];
        }
        const int old = level.count;
        const auto combine = [&](int a, int b, int op) {
            const Option &x = source[a], &y = b == NOT_GATE ? ones : source[b];
            return Option{apply(op, x.values, y.values),
                          apply(op, x.p, y.p),
                          apply(op, x.q, y.q),
                          {static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b), static_cast<std::uint8_t>(op)}};
        };
        const auto offer = [&](const Option &c) {
            const Values v = c.get();
            if (contains(v) || (only && std::find(only->begin(), only->end(), v) == only->end())) return;
            if (level.count == MAX_OPTIONS) fail("too many options");
            insert(v);
            level.list[level.count++] = c;
        };
        const auto offerIfViable = [&](const Option &c) {
            if (viable(c)) offer(c);
        };
        if (roomy || k == 0) {  // every gate over the newest source; without gates, every gate
            for (int b = k == 0 ? 0 : N - 1; b < N; ++b) {
                statistics.tested[k + 1] += static_cast<u64>(3 * b + 1);
                for (int a = 0; a < b; ++a)
                    for (int op = 0; op < 3; ++op)
                        offerIfViable(combine(a, b, op));
                offerIfViable(combine(b, NOT_GATE, 2));
            }
        } else {  // the same, but all gates of a support at once; every support contains the newest source
            const int g = N - 1;
            Option made[MAX_SOURCES][3];
            Vec separates[MAX_SOURCES][3];
            u32 ready = 0, good[3] = {};
            const auto test = [&](int a, u32 rest, Vec r) {
                if ((ready >> a & 1) == 0) {
                    ready |= u32{1} << a;
                    statistics.tested[k + 1] += 3;
                    for (int op = 0; op < 3; ++op)
                        made[a][op] = combine(a, g, op),
                        separates[a][op] = _mm256_xor_si256(made[a][op].p, made[a][op].q);
                }
                for (int op = 0; op < 3; ++op)
                    if ((good[op] >> a & 1) == 0 && completes(made[a][op], separates[a][op], rest, r))
                        good[op] |= u32{1} << a;
            };
            for (const std::vector<u32> *supports : {&tight, &full})
                for (const u32 support : *supports) {
                    int member[MAX_SOURCES], n = 0;
                    Vec below[MAX_SOURCES + 1], above = zero();  // unions over the members before and after one
                    below[0] = zero();
                    for (u32 rest = support & ~(u32{1} << g); rest; rest &= rest - 1, ++n) {
                        member[n] = __builtin_ctz(rest);
                        below[n + 1] = _mm256_or_si256(below[n], quick[member[n]]);
                    }
                    for (int i = n - 1; i >= 0; --i) {
                        const int a = member[i];
                        const u32 others = support & ~(u32{1} << g) & ~(u32{1} << a);
                        const Vec r = _mm256_or_si256(below[i], above);
                        if (supports == &full) {
                            test(a, others, r);
                        } else {  // one of the two operands may be read again
                            test(a, others | u32{1} << a, below[n]);
                            test(a, others | u32{1} << g, _mm256_or_si256(r, quick[g]));
                        }
                        above = _mm256_or_si256(above, quick[a]);
                    }
                }
            for (u32 rest = good[0] | good[1] | good[2]; rest; rest &= rest - 1) {
                const int a = __builtin_ctz(rest);
                for (int op = 0; op < 3; ++op)
                    if (good[op] >> a & 1) offer(made[a][op]);
            }
            ++statistics.tested[k + 1];
            if (!tight.empty()) offer(combine(g, NOT_GATE, 2));
        }
        statistics.kept[k + 1] += static_cast<u64>(level.count);

        // Of the options that a symmetry maps to each other, only the first is a branch.
        std::vector<int> first;
        if (!group.empty()) {
            for (int i = 0; i < level.count; ++i) {
                first.push_back(i);
                for (const int s : group) {
                    const Values image = permuted(level.list[i].get(), P.symmetries[static_cast<std::size_t>(s)]);
                    for (int j = 0; j < first.back(); ++j)
                        if (level.list[j].get() == image) first.back() = j;
                }
            }
        }
        for (int i = 0; i < level.count; ++i) {
            const Option &c = level.list[i];
            if (!group.empty() && first[static_cast<std::size_t>(i)] != i) continue;
            if (c.get() == P.target) {
                gate[N] = c.gate;
                report(k + 1);
                continue;
            }
            if (later == 0 || (stop && stop->load(std::memory_order_relaxed))) continue;
            if (falsePositives &&
                (k + 1 > diveDepth || static_cast<int>(random() % static_cast<unsigned>(level.count)) >= 2))
                continue;
            if (k + 1 == taskLevel && !claim()) continue;
            extend(N, c);
            const u32 read = u32{1} << c.gate.a | (c.gate.b == NOT_GATE ? 0 : u32{1} << c.gate.b);
            const u32 stillNeeded = (need & ~read) | u32{1} << N;
            if (group.empty()) {
                node(k + 1, &level, nullptr, i + 1, stillNeeded, group);
            } else {
                std::vector<int> fixing, allowed(static_cast<std::size_t>(level.count), -1);
                for (const int s : group)
                    if (permuted(c.get(), P.symmetries[static_cast<std::size_t>(s)]) == c.get()) fixing.push_back(s);
                for (int j = i + 1; j < level.count; ++j)
                    if (first[static_cast<std::size_t>(j)] >= i) allowed[static_cast<std::size_t>(j)] = j;
                node(k + 1, &level, &allowed, i + 1, stillNeeded, fixing);
            }
        }
        for (int i = level.count - 1; i >= old; --i)
            eraseLastInserted(level.list[i].get());
    }

    static Vec pairMask(std::size_t count) {
        alignas(32) u64 mask[WORDS] = {};
        for (std::size_t i = 0; i < std::min<std::size_t>(count, PAIRS_PER_VEC); ++i)
            mask[i / 64] |= u64{1} << (i % 64);
        return _mm256_load_si256(reinterpret_cast<const Vec *>(mask));
    }

    void extend(int N, const Option &c) {
        const PairValues &a = pairs[c.gate.a], &b = c.gate.b == NOT_GATE ? onesPairs : pairs[c.gate.b];
        PairValues &s = pairs[N];
        const auto combine = [&](auto f) {
            for (int j = 0; j < pairVecs; ++j) {
                s.p[j] = f(a.p[j], b.p[j]);
                s.q[j] = f(a.q[j], b.q[j]);
                s.separates[j] = _mm256_xor_si256(s.p[j], s.q[j]);
            }
        };
        if (c.gate.op == 0)
            combine([](Vec x, Vec y) { return _mm256_and_si256(x, y); });
        else if (c.gate.op == 1)
            combine([](Vec x, Vec y) { return _mm256_or_si256(x, y); });
        else
            combine([](Vec x, Vec y) { return _mm256_xor_si256(x, y); });
        gate[N] = c.gate;
        source[N] = c;
        index(N);
    }

    void keepFalsePositive(u32 set) const {
        int j = 1;
        while (j < pairVecs && isZero(openPairs(j, set)))
            ++j;
        if (j == pairVecs || falsePositives->size() >= falsePositivesWanted) return;
        FalsePositive f;
        for (; set; set &= set - 1)
            f.push_back(source[__builtin_ctz(set)].get());
        falsePositives->push_back(f);
    }

    void report(int gates) {
        ++statistics.programs;
        if (stop && !all) stop->store(true);
        if (found.size() >= 100000) return;
        const auto name = [&](int s) {
            return s < P.inputs ? "I" + std::to_string(s) : "T" + std::to_string(s - P.inputs);
        };
        const char *names[] = {"AND", "OR", "XOR"};
        std::string text;
        for (int i = 0; i < gates; ++i) {
            const Gate &g = gate[P.inputs + i];
            text += "T" + std::to_string(i) + ": " + names[g.op] + "(" +
                    (g.b == NOT_GATE ? "1, " + name(g.a) : name(g.a) + ", " + name(g.b)) + ")\n";
        }
        if (gates < m) fail("a shorter Program exists, so the lengths were not tried in ascending order:\n" + text);
        found.push_back(text + "OUT0: T" + std::to_string(gates - 1) + "\n");
    }
};

// ------------------------------------------------------------------------------- the choice of the quick filter's
// pairs Any choice is sound, because a Program has to separate every pair; a good one lets few hopeless sets pass.

// Put first the pairs that reject the given false positives: again and again the pair that rejects most of the rest.
void choosePairs(Problem &P, const std::vector<FalsePositive> &pool) {
    const std::size_t total = P.pairs.size();
    std::vector<std::vector<std::uint16_t>> open;  // for each false positive, the pairs that it does not separate
    for (const FalsePositive &f : pool) {
        open.emplace_back();
        for (std::size_t i = 0; i < total; ++i) {
            const Pair &pair = P.pairs[i];
            if (std::all_of(f.begin(), f.end(), [&](const Values &v) { return v.at(pair.first) == v.at(pair.second); }))
                open.back().push_back(static_cast<std::uint16_t>(i));
        }
    }
    std::vector<std::size_t> order;
    std::vector<char> taken(total, 0), rejected(pool.size(), 0);
    const auto take = [&](std::size_t i) {
        if (!taken[i]) order.push_back(i);
        taken[i] = 1;
    };
    while (order.size() < PAIRS_PER_VEC) {
        std::vector<int> votes(total, 0);
        for (std::size_t n = 0; n < pool.size(); ++n)
            for (std::size_t j = 0; j < open[n].size() && !rejected[n]; ++j)
                ++votes[open[n][j]];
        const std::size_t best = static_cast<std::size_t>(std::max_element(votes.begin(), votes.end()) - votes.begin());
        if (votes[best] == 0) break;
        take(best);
        for (std::size_t n = 0; n < pool.size(); ++n)
            if (std::binary_search(open[n].begin(), open[n].end(), static_cast<std::uint16_t>(best))) rejected[n] = 1;
    }
    std::minstd_rand random(1);
    std::vector<std::size_t> others(total);
    for (std::size_t i = 0; i < total; ++i)
        others[i] = i;
    std::shuffle(others.begin(), others.end(), random);
    for (const std::size_t i : others)
        take(i);
    std::vector<Pair> pairs;
    for (const std::size_t i : order)
        pairs.push_back(P.pairs[i]);
    P.pairs = pairs;
}

void tunePairs(Problem &P, int length) {
    if (P.pairs.size() <= PAIRS_PER_VEC) return;
    constexpr int ROUNDS = 8;
    constexpr std::size_t PER_ROUND = 4000;
    std::vector<FalsePositive> pool;
    choosePairs(P, pool);
    for (int round = 0; round < ROUNDS; ++round) {
        Search search(P, length);
        std::vector<FalsePositive> fresh, one;
        search.falsePositives = &one;
        search.falsePositivesWanted = 20000;
        search.diveDepth = std::max(1, length - 5);
        search.random.seed(static_cast<unsigned>(round + 1));
        for (int dive = 0; dive < 60 && fresh.size() < PER_ROUND; ++dive) {
            one.clear();
            search.run();
            std::shuffle(one.begin(), one.end(), search.random);
            one.resize(std::min<std::size_t>(one.size(), PER_ROUND / 20));
            fresh.insert(fresh.end(), one.begin(), one.end());
        }
        pool.insert(pool.end(), fresh.begin(), fresh.end());
        choosePairs(P, pool);
    }
}

// ------------------------------------------------------------------------------------------------------------- driver

double threadSeconds() {  // processor time of the calling thread, which other load does not change much
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) + 1e-9 * static_cast<double>(t.tv_nsec);
}

// The functions of the gates of each Program in a file (in the text form of sat_synth_cpp).
std::vector<std::vector<Values>> readPrograms(const Problem &P, const std::string &path) {
    std::vector<std::vector<Values>> programs;
    std::vector<Values> gates;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        for (char &c : line)
            if (c == '(' || c == ',' || c == ')' || c == ':') c = ' ';
        std::istringstream fields(line);
        std::string name, op, x, y;
        if (!(fields >> name) || name[0] == '#') continue;
        if (name == "OUT0") {
            programs.push_back(gates);
            gates.clear();
            continue;
        }
        const auto value = [&](const std::string &source) {
            const auto i = source == "1" ? 0 : static_cast<std::size_t>(std::stoi(source.substr(1)));
            return source == "1" ? P.all : source[0] == 'I' ? P.input.at(i) : gates.at(i);
        };
        if (!(fields >> op >> x >> y)) fail("cannot read the line: " + line);
        const Values a = value(x), b = value(y);
        if (op == "AND")
            gates.push_back({a.lo & b.lo, a.hi & b.hi});
        else if (op == "OR")
            gates.push_back({a.lo | b.lo, a.hi | b.hi});
        else if (op == "XOR")
            gates.push_back({a.lo ^ b.lo, a.hi ^ b.hi});
        else
            fail("unknown operator " + op);
    }
    return programs;
}

struct Arguments {
    std::string examples, log, replay;
    int length = 0, threads = 1, taskLevel = 3;
    bool symmetry = true, all = false;
    double sample = 1;
    unsigned seed = 1;
};

Arguments parse(int argc, char **argv) {
    if (argc < 3)
        fail("usage: exhaust EXAMPLES LENGTH [--threads N] [--log FILE] [--sample P SEED] [--no-symmetry] [--all] "
             "[--replay PROGRAMS]");
    Arguments o;
    o.examples = argv[1];
    o.length = std::atoi(argv[2]);
    for (int i = 3; i < argc; ++i) {
        const std::string key = argv[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= argc) fail(key + " needs a value");
            return argv[++i];
        };
        if (key == "--threads")
            o.threads = std::stoi(value());
        else if (key == "--log")
            o.log = value();
        else if (key == "--sample")
            o.sample = std::stod(value()), o.seed = static_cast<unsigned>(std::stoul(value()));
        else if (key == "--no-symmetry")
            o.symmetry = false;
        else if (key == "--replay")
            o.replay = value();
        else if (key == "--all")
            o.all = true;
        else
            fail("unknown option " + key);
    }
    if (o.length < 1) fail("LENGTH must be positive");
    if (o.length <= o.taskLevel) o.taskLevel = 0, o.threads = 1;
    return o;
}

int main2(int argc, char **argv) {
    const Arguments arguments = parse(argc, argv);
    Problem problem = readProblem(arguments.examples);
    const int m = arguments.length;
    if (arguments.taskLevel != 0) tunePairs(problem, m);
    if (!arguments.replay
             .empty()) {  // does the search find each of these Programs of LENGTH gates among their functions?
        const auto programs = readPrograms(problem, arguments.replay);
        std::size_t missed = 0;
        for (const auto &gates : programs) {
            Search search(problem, m);
            search.useSymmetry = false;
            search.only = &gates;
            search.run();
            missed += static_cast<int>(gates.size()) != m || gates.back() != problem.target ||
                      search.statistics.programs != 1;
        }
        std::printf("length %d: %zu programs replayed, %zu missed\n", m, programs.size(), missed);
        return missed == 0 && !programs.empty() ? 0 : 1;
    }

    Statistics total;
    std::set<long> done;
    double secondsBefore = 0;
    // The order of the tasks depends only on the problem, the length and the use of symmetries, so a log fits exactly
    // those.
    std::ostringstream header;
    header << "# exhaust 1: length " << m << ", examples " << std::hex << problem.fingerprint << std::dec
           << ", symmetries " << (arguments.symmetry ? "used" : "not used")
           << "; task, programs, processor seconds, states tested and kept";
    bool newLog = true;
    if (!arguments.log.empty()) {
        std::ifstream in(arguments.log);
        for (std::string line; std::getline(in, line);) {
            if (newLog && line != header.str()) fail(arguments.log + " is the log of another problem, or not a log");
            newLog = false;
            std::istringstream fields(line);
            long task = 0;
            u64 programs = 0;
            double seconds = 0;
            std::string end;
            Statistics s;
            if (!(fields >> task >> programs >> seconds)) continue;
            for (int k = 1; k <= m; ++k)
                fields >> s.tested[k] >> s.kept[k];
            if (!(fields >> end) || end != "." || !done.insert(task).second) continue;  // a line cut off by a kill
            total.programs += programs;
            secondsBefore += seconds;
            for (int k = 1; k <= m; ++k)
                total.tested[k] += s.tested[k], total.kept[k] += s.kept[k];
        }
        if (!done.empty()) std::fprintf(stderr, "%zu tasks were done before\n", done.size());
    }
    std::ofstream log;
    if (!arguments.log.empty()) {
        log.open(arguments.log, std::ios::app);
        if (!log) fail("cannot write " + arguments.log);
        log << (newLog ? header.str() : "") << std::endl;  // the last line may have been cut off
    }

    std::mutex mutex;
    std::atomic<long> next{0};
    std::atomic<bool> stop{false};
    std::vector<std::string> found;
    long tasks = 0, finished = 0;
    double busy = 0;
    const auto now = [] { return std::chrono::steady_clock::now(); };
    const auto start = now();
    const auto work = [&](int self) {
        Search search(problem, m);
        search.useSymmetry = arguments.symmetry;
        search.taskLevel = arguments.taskLevel;
        search.stop = &stop;
        search.all = arguments.all;
        // Every thread walks the tree above the tasks; a task ends when the next one is offered.
        long offered = -1, mine = next.fetch_add(1), open = -1;
        Statistics before;
        double opened = threadSeconds();
        u64 inTasks = 0;  // Programs found in the tasks of this thread
        const auto close = [&] {
            if (open < 0) return;
            const double seconds = threadSeconds() - opened;
            const Statistics &s = search.statistics;
            const std::lock_guard<std::mutex> guard(mutex);
            busy += seconds;
            ++finished;
            total.programs += s.programs - before.programs;
            inTasks += s.programs - before.programs;
            std::ostringstream line;
            line << open << ' ' << s.programs - before.programs << ' ' << seconds;
            for (int k = 1; k <= m; ++k) {
                const u64 tested = k > arguments.taskLevel ? s.tested[k] - before.tested[k] : 0;
                const u64 kept = k > arguments.taskLevel ? s.kept[k] - before.kept[k] : 0;
                total.tested[k] += tested, total.kept[k] += kept;
                line << ' ' << tested << ' ' << kept;
            }
            if (log.is_open() && !stop) log << line.str() << " ." << std::endl;
            open = -1;
        };
        std::minstd_rand random(arguments.seed);
        search.claim = [&] {
            close();
            const bool sampled =  // the standard fixes the values of this generator, but not those of its distributions
                arguments.sample >= 1 ||
                static_cast<double>(random()) < arguments.sample * static_cast<double>(random.max());
            if (++offered != mine) return false;
            mine = next.fetch_add(1);
            if (!sampled || done.count(offered)) return false;
            open = offered;
            before = search.statistics;
            opened = threadSeconds();
            return true;
        };
        search.run();
        close();
        const std::lock_guard<std::mutex> guard(mutex);
        found.insert(found.end(), search.found.begin(), search.found.end());
        if (self == 0) {  // the part above the tasks is the same for every thread
            tasks = offered + 1;
            const int top = arguments.taskLevel == 0 ? m : arguments.taskLevel;
            for (int k = 1; k <= top; ++k)
                total.tested[k] = search.statistics.tested[k], total.kept[k] = search.statistics.kept[k];
            total.programs += search.statistics.programs - inTasks;
        }
    };
    std::vector<std::thread> pool;
    for (int i = 0; i < arguments.threads; ++i)
        pool.emplace_back(work, i);
    for (std::thread &t : pool)
        t.join();

    const double wall = std::chrono::duration<double>(now() - start).count();
    for (std::size_t i = 0; i < found.size() && (i == 0 || arguments.all); ++i)
        std::printf("%s", found[i].c_str());
    const bool complete = static_cast<long>(done.size()) + finished == tasks;
    const auto count = [](u64 value) { return static_cast<unsigned long long>(value); };
    std::printf("length: %d\nverdict: %s\nprograms: %llu\ntasks: %ld of %ld\n", m,
                total.programs != 0 ? "found"
                : complete          ? "refuted"
                                    : "none",
                count(total.programs), static_cast<long>(done.size()) + finished, tasks);
    std::printf("problem: %d inputs, %d examples, %zu symmetries%s\n", problem.inputs, problem.examples,
                problem.symmetries.size() + 1, arguments.symmetry ? "" : " (not used)");
    std::printf("processor seconds: %.1f\nseconds: %.1f\nkept:", busy + secondsBefore, wall);
    for (int k = 1; k <= m && total.tested[k]; ++k)
        std::printf(" %llu", count(total.kept[k]));
    std::printf(
        "\n");  // the sets of functions kept, by number of gates; the choice of the quick pairs does not change them
    return total.programs != 0 ? 10 : complete ? 20 : 2;
}

}  // namespace

int main(int argc, char **argv) {
    return main2(argc, argv);
}
