#!/usr/bin/env bash
# Which rows this machine's compiler takes: every row source is checked, not built, at the lowest priority.
#   check_rows.sh <build folder> <report folder> [jobs]      one line a row in <report folder>/rows.txt, the errors beside it
set -uo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd) build=$(cd "$1" && pwd) out=$2 jobs=${3:-2}
mkdir -p "$out"; out=$(cd "$out" && pwd); rm -f "$out"/*.err "$out/rows.txt"
flags=$(cd "$build" && ninja -t compdb | python3 -c '
import json,sys,shlex
c=next(e for e in json.load(sys.stdin) if e["file"].endswith("module_library/source/tools/nodus_link.cpp"))
a=shlex.split(c["command"]); print(" ".join(shlex.quote(x) for x in a[1:] if x.startswith(("-I","-D","-std","-isystem","-f","-m","/")) and not x.endswith((".cpp",".o"))))')
export repo out flags
check() {
  name=$(basename "$1" .cpp)
  if nice -n 19 g++ $flags -I"$repo" -I"$repo/include" -I"$repo/module_library/source/tools" -DNOMINMAX -std=c++20 -w -fsyntax-only "$1" 2> "$out/$name.err"
  then echo "ok   $1"; rm "$out/$name.err"; else echo "FAIL $1"; fi >> "$out/rows.txt"
}
export -f check
cd "$repo" && git ls-files 'module_library/source/tools/*.cpp' | grep -vE '_ver_[^/]*\.cpp$|/imported_|/compiled_table_' | xargs -P "$jobs" -I{} bash -c 'check {}'
echo "$(grep -c '^ok' "$out/rows.txt") rows pass, $(grep -c '^FAIL' "$out/rows.txt") fail"
