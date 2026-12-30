#!/bin/sh
# Build exhaust from exhaust.cpp, tuned for this machine with a profile of its own run.
#
#   ./build_exhaust.sh [COMPILER]        e.g. clang++-22 or g++; default: the first of the list below that works
#
# The list is in the order of speed, as far as that was measured (see README.md).  The profile comes from the search for
# 9 and 10 gates for gol and from a part of the search for 11.  If the compiler cannot use a profile here, exhaust is
# built without one, which makes it slower but no less correct.  The result replaces exhaust only if it keeps as many
# sets of functions as results/gol-gates.exhaust.tsv says.
set -eu
cd "$(dirname "$0")"

compilers=${1:-clang++-23 clang++-24 clang++-22 clang++-21 clang++ g++-16 g++ c++}
rm -rf ./work/profile
work=$PWD/work/profile
mkdir -p "$work"

compile() {
    "$compiler" -O3 -march=native -std=c++20 exhaust.cpp -pthread "$@"
}

search() {  # EXHAUST LENGTH [OPTION...]
    program=$1
    shift
    status=0
    "$program" "$work/gol.txt" "$@" > "$work/out.txt" || status=$?
    [ "$status" -eq 20 ] || [ "$status" -eq 2 ]  # no program, or only a sample of the tasks was run
}

# Build $work/tuned with a profile; fails if the compiler cannot do that here.
tune() {
    case $("$compiler" --version) in
    *clang*)
        merge=$("$compiler" -print-prog-name=llvm-profdata)
        command -v "$merge" || { echo "$compiler has no llvm-profdata" && return 1; }
        ;;
    *) merge= ;;
    esac
    compile -fprofile-generate="$work/raw" -o "$work/tuned" || return 1
    search "$work/tuned" 9 && search "$work/tuned" 10 && search "$work/tuned" 11 --sample 0.2 1 || return 1
    if [ -n "$merge" ]; then
        "$merge" merge -o "$work/exhaust.profdata" "$work/raw" && compile -fprofile-use="$work/exhaust.profdata" -o "$work/tuned"
    else  # GCC finds the profile by the name of the output, which is why both builds have the same
        compile -fprofile-use="$work/raw" -Werror=missing-profile -o "$work/tuned"
    fi
}

found=
for compiler in $compilers; do
    command -v "$compiler" > /dev/null || continue
    echo "compiling with $compiler"
    if compile -o "$work/plain" 2>> "$work/plain.log"; then
        found=$compiler
        break
    fi
    echo "$compiler cannot build exhaust.cpp, see $work/plain.log"
done
if [ -z "$found" ]; then
    echo "no compiler works, tried: $compilers.  exhaust.cpp needs C++20 and a processor with AVX2; exhaust is unchanged" >&2
    exit 1
fi

python3 -B - "$work/gol.txt" <<'PYTHON'
import sys
from pathlib import Path

import exhaust
import validate_exhaust

exhaust.write_examples(Path(sys.argv[1]), validate_exhaust.gol_examples())
PYTHON
echo "tuning with a profile"
if tune > "$work/tune.log" 2>&1; then
    result=tuned
else
    result=plain
    echo "that does not work here (see $work/tune.log), so exhaust is built without a profile"
fi

search "$work/$result" 10
if [ "$(sed -n 's/^kept: //p' "$work/out.txt")" != "$(awk -F '\t' '$1 == 10 {print $4}' results/gol-gates.exhaust.tsv)" ]; then
    echo "the new build keeps other sets of functions than results/gol-gates.exhaust.tsv says; exhaust is unchanged" >&2
    exit 1
fi
mv "$work/$result" exhaust
echo "built exhaust with $compiler ($result)"
