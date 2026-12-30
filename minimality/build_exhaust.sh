#!/bin/sh
# Build exhaust from exhaust.cpp, tuned for this machine with a profile of its own run.
#
#   ./build_exhaust.sh [CLANG_VERSION]        default: 23, for clang++-23 and llvm-profdata-23
#
# The profile comes from the search for 9 and 10 gates for gol and from a part of the search for 11.  The result replaces
# exhaust only if it keeps as many sets of functions as results/gol-gates.exhaust.tsv says.  Any C++20 compiler builds a
# correct, but slower exhaust: g++ -O3 -march=native -std=c++20 exhaust.cpp -o exhaust -pthread
set -eu
cd "$(dirname "$0")"

version=${1:-23}
if ! command -v "clang++-$version" > /dev/null || ! command -v "llvm-profdata-$version" > /dev/null; then
    echo "needs clang++-$version and llvm-profdata-$version; give another version, or build as the comment here says" >&2
    exit 1
fi
work=work/profile
rm -rf "$work"
mkdir -p "$work"

compile() {
    "clang++-$version" -O3 -march=native -std=c++20 exhaust.cpp -pthread "$@"
}

echo "compiling for the profile with clang++-$version"
compile -fprofile-generate="$work/raw" -o "$work/exhaust"
python3 -B - "$work/gol.txt" <<'PYTHON'
import sys
from pathlib import Path

import exhaust
import validate_exhaust

exhaust.write_examples(Path(sys.argv[1]), validate_exhaust.gol_examples())
PYTHON
search() {
    status=0
    "$work/exhaust" "$work/gol.txt" "$@" > "$work/out.txt" || status=$?
    [ "$status" -eq 20 ] || [ "$status" -eq 2 ]  # no program, or only a sample of the tasks was run
}
search 9
search 10
search 11 --sample 0.2 1
"llvm-profdata-$version" merge -o "$work/exhaust.profdata" "$work/raw"

echo "compiling with the profile"
compile -fprofile-use="$work/exhaust.profdata" -o "$work/exhaust"
search 10
if [ "$(sed -n 's/^kept: //p' "$work/out.txt")" != "$(awk -F '\t' '$1 == 10 {print $4}' results/gol-gates.exhaust.tsv)" ]; then
    echo "the new build keeps other sets of functions than results/gol-gates.exhaust.tsv says; exhaust is unchanged" >&2
    exit 1
fi
mv "$work/exhaust" exhaust
echo "built exhaust"
