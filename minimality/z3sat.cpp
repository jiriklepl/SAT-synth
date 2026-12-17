// Minimal DIMACS front end for the SAT core of libz3, for machines with the library but without the z3 binary.
//   z3sat FILE.cnf [--threads N] [--timeout SECONDS] [--seed N]
// Prints `s SATISFIABLE` with the model in `v` lines (exit status 10), `s UNSATISFIABLE` (20) or `s UNKNOWN` (0),
// as the solvers of the SAT competition do.
//   g++ -O2 -std=c++20 z3sat.cpp -o z3sat -lz3
#include <z3++.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    unsigned timeout_s = 0;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string key = argv[i];
        if (key == "--threads") z3::set_param("sat.threads", argv[i + 1]);
        else if (key == "--seed") z3::set_param("sat.random_seed", argv[i + 1]);
        else if (key == "--timeout") timeout_s = static_cast<unsigned>(std::atoi(argv[i + 1]));
        else return 2;
    }

    z3::context ctx;
    std::ifstream in(argv[1]);
    std::string line;
    std::vector<z3::expr> vars;
    z3::goal goal(ctx);
    std::size_t clauses = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == 'c') continue;
        std::istringstream ls(line);
        if (line[0] == 'p') {
            std::string p, cnf;
            int nvars = 0;
            ls >> p >> cnf >> nvars;
            vars.reserve(static_cast<std::size_t>(nvars));
            for (int v = 1; v <= nvars; ++v) vars.push_back(ctx.bool_const(("v" + std::to_string(v)).c_str()));
            continue;
        }
        z3::expr_vector lits(ctx);
        for (long lit = 0; ls >> lit && lit != 0;) {
            const z3::expr &v = vars.at(static_cast<std::size_t>(std::labs(lit) - 1));
            lits.push_back(lit > 0 ? v : !v);
        }
        goal.add(lits.empty() ? ctx.bool_val(false) : z3::mk_or(lits));
        ++clauses;
    }

    z3::solver solver = z3::tactic(ctx, "sat").mk_solver();
    if (timeout_s != 0) {
        z3::params params(ctx);
        params.set("timeout", timeout_s * 1000);
        solver.set(params);
    }
    for (unsigned i = 0; i < goal.size(); ++i) solver.add(goal[i]);

    const auto start = std::chrono::steady_clock::now();
    const z3::check_result result = solver.check();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << "c vars=" << vars.size() << " clauses=" << clauses << " seconds=" << seconds << '\n';
    if (result == z3::unsat) {
        std::cout << "s UNSATISFIABLE\n";
        return 20;
    }
    if (result != z3::sat) {
        std::cout << "s UNKNOWN\n";
        return 0;
    }
    std::cout << "s SATISFIABLE\n";
    const z3::model model = solver.get_model();
    for (std::size_t v = 0; v < vars.size(); ++v) {
        if (v % 16 == 0) std::cout << (v == 0 ? "v" : "\nv");
        std::cout << ' ' << (model.eval(vars[v], true).is_true() ? "" : "-") << (v + 1);
    }
    std::cout << (vars.empty() ? "v 0\n" : " 0\n");
    return 10;
}
