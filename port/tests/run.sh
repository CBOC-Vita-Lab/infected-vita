#!/usr/bin/env bash
# Tests of the port's own native code that need no game data and no console.
#   usage: port/tests/run.sh PORTABLEKIT_DIR [CASES [SEED]]
# Needs an ARM compiler (arm-linux-gnueabihf-g++, or CXX_ARM) and qemu-arm (or QEMU_ARM; empty on an ARM machine).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
pk=$(cd "${1:?usage: run.sh PORTABLEKIT_DIR [CASES [SEED]]}" && pwd); shift
cxx=${CXX_ARM:-arm-linux-gnueabihf-g++}; qemu=${QEMU_ARM-qemu-arm}
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
# The flags of vita/app/CMakeLists.txt for the native code; the model is compiled apart, without any fast-math either.
flags=(-std=c++20 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -ffp-contract=off -Wall -Wextra -ffunction-sections -DPORTABLEKIT_ARM_AOT=1 -I"$pk/include")
"$cxx" "${flags[@]}" -O3 -c "$here/../host/infected_native.cpp" -o "$out/native.o"
"$cxx" "${flags[@]}" -O1 -c "$here/native_kernels_test.cpp" -o "$out/test.o"
"$cxx" "${flags[@]}" -O1 -c "$here/native_stubs.cpp" -o "$out/stubs.o"
"$cxx" -static -Wl,--gc-sections "$out/test.o" "$out/native.o" "$out/stubs.o" -o "$out/test"
$qemu "$out/test" "$@"
