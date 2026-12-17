// Minimal DIMACS front end for libcryptominisat5, for machines with the shared library but without the solver
// binary and the development header: the declarations of its C interface (cryptominisat_c.h, version 5.11) are
// repeated here, so check them against the header when the library is another version.
//   cmsat FILE.cnf [--threads N] [--timeout SECONDS] [--verb N]
// Prints `s SATISFIABLE` with the model in `v` lines (exit status 10), `s UNSATISFIABLE` (20) or `s UNKNOWN` (0).
//   gcc -O2 cmsat.c -o cmsat /usr/lib/x86_64-linux-gnu/libcryptominisat5.so.5.11
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct SATSolver SATSolver;
typedef struct c_Lit { uint32_t x; } c_Lit;
typedef struct c_lbool { uint8_t x; } c_lbool;  // 0 true, 1 false, 2 undefined
typedef struct slice_lbool { const c_lbool *vals; size_t num_vals; } slice_lbool;
SATSolver *cmsat_new(void);
void cmsat_free(SATSolver *);
void cmsat_new_vars(SATSolver *, size_t);
bool cmsat_add_clause(SATSolver *, const c_Lit *, size_t);
c_lbool cmsat_solve(SATSolver *);
slice_lbool cmsat_get_model(const SATSolver *);
void cmsat_set_num_threads(SATSolver *, unsigned);
void cmsat_set_verbosity(SATSolver *, unsigned);
void cmsat_set_max_time(SATSolver *, double);

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    SATSolver *solver = cmsat_new();
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--threads")) cmsat_set_num_threads(solver, (unsigned)atoi(argv[i + 1]));
        else if (!strcmp(argv[i], "--timeout")) cmsat_set_max_time(solver, atof(argv[i + 1]));
        else if (!strcmp(argv[i], "--verb")) cmsat_set_verbosity(solver, (unsigned)atoi(argv[i + 1]));
        else return 2;
    }
    FILE *in = fopen(argv[1], "r");
    if (!in) return 2;
    char *line = NULL;
    size_t cap = 0;
    c_Lit *lits = NULL;
    size_t lits_cap = 0;
    long nvars = 0, nclauses = 0;
    while (getline(&line, &cap, in) > 0) {
        if (line[0] == 'c' || line[0] == '\n') continue;
        if (line[0] == 'p') {
            sscanf(line, "p cnf %ld", &nvars);
            cmsat_new_vars(solver, (size_t)nvars);
            continue;
        }
        size_t count = 0;
        char *cursor = line;
        for (;;) {
            char *end;
            long lit = strtol(cursor, &end, 10);
            if (end == cursor || lit == 0) break;
            cursor = end;
            if (count == lits_cap) lits = realloc(lits, (lits_cap = lits_cap ? 2 * lits_cap : 64) * sizeof *lits);
            lits[count++].x = (uint32_t)((labs(lit) - 1) * 2 + (lit < 0));
        }
        cmsat_add_clause(solver, lits, count);
        ++nclauses;
    }
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    c_lbool result = cmsat_solve(solver);
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("c vars=%ld clauses=%ld seconds=%.2f\n", nvars, nclauses,
           (double)(b.tv_sec - a.tv_sec) + 1e-9 * (double)(b.tv_nsec - a.tv_nsec));
    if (result.x == 1) { puts("s UNSATISFIABLE"); return 20; }
    if (result.x != 0) { puts("s UNKNOWN"); return 0; }
    puts("s SATISFIABLE");
    slice_lbool model = cmsat_get_model(solver);
    for (size_t v = 0; v < model.num_vals; ++v) {
        if (v % 16 == 0) fputs(v == 0 ? "v" : "\nv", stdout);
        printf(" %s%zu", model.vals[v].x == 0 ? "" : "-", v + 1);
    }
    puts(model.num_vals == 0 ? "v 0" : " 0");
    return 10;
}
