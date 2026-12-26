#!/usr/bin/env bash
# The tensor math on this machine: builds the core for this processor in a folder of its own, runs the tensor tests and
# says whether Eigen's kernels are in use and give the right answers. At the lowest priority; it starts and stops nothing.
#   check_tensor_math.sh <build folder> [jobs] [test...]      2 jobs unless said; every test below unless some are named
# Exit 0: no test failed, with Eigen in use. The output of each step is in <build folder>/check/.
# The machine is one provision_linux.sh made; run it as the owner of /opt/vcpkg, which vcpkg writes to. A folder that is
# already configured is built again as it was configured. VCPKG_DEFAULT_BINARY_CACHE and CXXFLAGS are taken as they are.
set -uo pipefail
[ $# -ge 1 ] || { sed -n '2,8p' "$0"; exit 2; }
repo=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$1/check" || exit 2
build=$(cd "$1" && pwd) jobs=${2:-2}; shift; [ $# -gt 0 ] && shift
log=$build/check
# test_vocab_tool_dll is not here: on Linux it skips itself.
tests=(tensor_engine_compare_test tensor_calculator_bridge_test test_eigen_kernel test_generic_object
  test_tensor_backend_smoke test_tensor_registry test_tensor_compare test_tensor_handle_dup test_tensor_ops_lowering
  test_abstract_tensor_pool_torture test_kpath_pipeline test_kpath_api_fill_token test_kpath_functional_intersection)
[ $# -gt 0 ] && tests=("$@")

case "$(uname -m)" in
  aarch64|arm64) triplet=arm64-linux native=-mcpu=native; export VCPKG_FORCE_SYSTEM_BINARIES=1 ;;
  x86_64) triplet=x64-linux native=-march=native ;;
  *) echo "unsupported machine $(uname -m)" >&2; exit 2 ;;
esac
if [ -z "${VCPKG_DEFAULT_BINARY_CACHE:-}" ] && [ -w /srv/nodus-vcpkg-cache ]; then   # bootstrap_linux.sh's
  export VCPKG_DEFAULT_BINARY_CACHE=/srv/nodus-vcpkg-cache
fi
echo "source    $(git -C "$repo" rev-parse --short HEAD 2>/dev/null || echo 'not a git checkout')"
echo "machine   $(uname -m), $(lscpu | sed -n 's/^Model name: *//p' | head -1), $(nproc) processors"
echo "compiler  $(g++ --version | head -1)"
echo "vectors  $(g++ $native -dM -E -x c++ /dev/null | grep -oE '__(AVX2__|AVX512F__|FMA__|ARM_NEON|ARM_FEATURE_FMA|ARM_FEATURE_SVE|ARM_FEATURE_SVE2) ' | sort | tr '\n' ' ' | sed 's/__//g')"

if [ ! -f "$build/build.ninja" ]; then
  nice -n 19 cmake -S "$repo" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNODUS_ENABLE_TORCH=OFF \
    -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET="$triplet" \
    -DNODUS_TENSOR_CPU=native > "$log/configure.log" 2>&1 ||
    { tail -25 "$log/configure.log"; echo "FAIL configure"; exit 1; }
fi
flags=$(cd "$build" && ninja -t commands nodus_tensor_eigen | grep -m1 'tensor_math_eigen\.cpp')
case " $flags " in
  *" $native "*) echo "kernels   built with $native" ;;
  *) echo "FAIL the Eigen kernels are not built with $native"; exit 1 ;;
esac

if [ -z "${KPATH_TEST_FONT:-}" ]; then   # test_kpath_api_fill_token draws with one
  KPATH_TEST_FONT=$(find /usr/share/fonts /usr/local/share/fonts -name '*.ttf' 2>/dev/null | sort | head -1)
fi
[ -n "$KPATH_TEST_FONT" ] && export KPATH_TEST_FONT || unset KPATH_TEST_FONT

rm -f "$log"/*test*.log
failed=0 passed=0 skipped=0
start=$SECONDS
nice -n 19 cmake --build "$build" -j "$jobs" -- -k 0 nodus_tensor_core "${tests[@]}" > "$log/build.log" 2>&1 ||
  { grep -E 'error|FAILED' "$log/build.log" | head -25; echo "FAIL build, in part or whole"; failed=1; }
echo "built     in $((SECONDS - start)) s"
for t in "${tests[@]}"; do
  [ -x "$build/$t" ] || { echo "FAIL $t: not built"; failed=$((failed + 1)); continue; }
  if [ "$t" = test_kpath_api_fill_token ] && [ -z "${KPATH_TEST_FONT:-}" ]; then
    echo "skip $t: no .ttf font here; name one in KPATH_TEST_FONT"; skipped=$((skipped + 1)); continue
  fi
  arg=(); [ "$t" = tensor_engine_compare_test ] && arg=(--survey)
  (cd "$build" && nice -n 19 timeout 600 "./$t" "${arg[@]}") > "$log/$t.log" 2>&1; code=$?
  # That one also exits 0 where the core does not use Eigen at all, so its last line is what counts.
  if [ "$t" = tensor_engine_compare_test ] && ! grep -qE '[1-9][0-9]* operations and types, 0 failures' "$log/$t.log"; then
    [ $code -eq 0 ] && code='0, but not a comparison'
  fi
  if [ "$code" = 0 ]; then echo "ok   $t"; passed=$((passed + 1)); else echo "FAIL $t (exit $code)"; failed=$((failed + 1)); tail -12 "$log/$t.log"; fi
done
grep -hE 'steps' "$log/tensor_engine_compare_test.log" 2>/dev/null | grep -vE ', +0 differ' | cut -c1-110
echo "$([ $failed -eq 0 ] && echo PASS || echo FAIL): $passed passed, $failed failed, $skipped skipped; the output is in $log"
[ $failed -eq 0 ]
