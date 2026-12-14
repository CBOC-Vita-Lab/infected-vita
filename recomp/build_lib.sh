#!/bin/bash
# Compile the generated lean corpus into a static library.
#
#   build_lib.sh vita|x86 [GEN_DIR] [OUT_DIR] [JOBS]
#
#   GEN_DIR  directory written by `lean_gen.py --out` (default: $LEAN_GEN or ./gen)
#   OUT_DIR  where objects and the archive go (default: ./build_<target>)
#   JOBS     parallel compiles (default 1; the TUs are 300 KB of C++ each, keep this small on a shared machine)
#
# Environment:
#   PK_INCLUDE   PortableKit include dir (psprecomp/allegrex_context.hpp); default: $LEAN_PK/include, ../third_party/PortableKit/include or ../../PortableKit/include
#   VITASDK      Vita SDK root (required for the vita target)
#   LEAN_EXTRA   extra compiler flags, e.g. -DLEAN_NO_HOOKS or -DLEAN_CHECK_VFPU_ENTRY
#   LEAN_OPT     optimisation level (default -O3)
#   LEAN_CLANG=1 vita: build with clang++-20 targeting arm-vita-eabi (default: GCC arm-vita-eabi-g++)
#   LEAN_LTO=1   vita: link-time optimisation objects (GCC GIMPLE, archived with gcc-ar as liblean_vita_lto.a). The application
#                then links with -DINFECTED_LEAN_LTO=ON, which inlines across the 73 units at link time (the generated functions
#                are small and call across units all the time). Objects go to OUT/lto. Each unit gets a fixed -frandom-seed=<its name>:
#                without it GCC seeds the LTO objects from the clock and two builds of the same sources link to slightly different code.
#   LEAN_PGO=GEN|USE  vita: profile-guided optimisation (USE requires LEAN_PGO_DIR=<merged gcda dir>).
#   LEAN_STAGE=DIR  the staging folder the units are compiled in (default OUT/lto/stage; its name ends up in the objects).
#   LEAN_PRINT_FLAGS=1  print the compiler flags (one line) and stop (builder/kit/make-kit.sh records them in the builder kit).
#
# The flags are the contract: -ffp-contract=off (no fused multiply-add; the guest has none), -fno-math-errno, no exceptions/RTTI.
# vita: Cortex-A9 + NEON + hard float, Thumb-2.  x86: the scalar fallback of the NEON forms (no LEAN_NEON_SHIM).
set -e
TARGET=${1:?usage: build_lib.sh vita|x86 [GEN_DIR] [OUT_DIR] [JOBS]}
HERE=$(cd "$(dirname "$0")" && pwd)
GEN=$(cd "${2:-${LEAN_GEN:-gen}}" && pwd)
OUT=${3:-build_$TARGET}
JOBS=${4:-1}
PK=${PK_INCLUDE:-${LEAN_PK:+$LEAN_PK/include}}
PK=${PK:-$HERE/../third_party/PortableKit/include}
[ -d "$PK" ] || PK=$HERE/../../PortableKit/include
OPT=${LEAN_OPT:--O3}
COMMON="-std=c++20 $OPT -fno-exceptions -fno-rtti -fno-math-errno -ffp-contract=off -fno-semantic-interposition -I$PK -I$HERE -I$GEN ${LEAN_EXTRA:-}"
case $TARGET in
  vita)
    SDK=${VITASDK:?set VITASDK to the root of the Vita SDK}
    if [ "${LEAN_CLANG:-0}" = 1 ]; then
      CXX=${LEAN_CLANG_CXX:-clang++-20}
      AR=${AR:-$SDK/bin/arm-vita-eabi-ar}
      FLAGS="$COMMON --target=arm-vita-eabi --gcc-toolchain=$SDK --sysroot=$SDK/arm-vita-eabi -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -munaligned-access -ffunction-sections -fdata-sections"
    else
      CXX=$SDK/bin/arm-vita-eabi-g++
      AR=$SDK/bin/arm-vita-eabi-ar
      FLAGS="$COMMON -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -munaligned-access -ffunction-sections -fdata-sections"
    fi
    case ${LEAN_PGO:-} in
      GEN|gen)
        FLAGS="$FLAGS -fprofile-generate -fno-profile-values -fprofile-update=atomic -fprofile-info-section=gcov_info"
        ;;
      USE|use)
        PGO_DIR=${LEAN_PGO_DIR:-}
        if [ -n "$PGO_DIR" ] && [ -d "$PGO_DIR" ]; then PGO_DIR=$(cd "$PGO_DIR" && pwd); fi
        PGO_PREFIX=${LEAN_PGO_PREFIX:-$OUT}
        [ "${LEAN_LTO:-0}" = 1 ] && [ -z "${LEAN_PGO_PREFIX:-}" ] && PGO_PREFIX=$PGO_PREFIX/lto
        mkdir -p "$PGO_PREFIX"
        PGO_PREFIX=$(cd "$PGO_PREFIX" && pwd)
        if [ -n "$PGO_DIR" ]; then
          FLAGS="$FLAGS -fprofile-use=$PGO_DIR -fprofile-prefix-path=$PGO_PREFIX -fno-profile-values -fprofile-partial-training -fprofile-correction -Wno-missing-profile"
        else
          FLAGS="$FLAGS -fprofile-use -fprofile-prefix-path=$PGO_PREFIX -fno-profile-values -fprofile-partial-training -fprofile-correction -Wno-missing-profile"
        fi
        ;;
      "") ;;
      *) echo "unknown LEAN_PGO=$LEAN_PGO (expected GEN or USE)" >&2; exit 2 ;;
    esac
    if [ "${LEAN_LTO:-0}" = 1 ]; then
      AR=$SDK/bin/arm-vita-eabi-gcc-ar
      # The LTO streams carry the file names of the headers, and the final link lays the code out differently for different names
      # (a few hundred bytes of branch stubs). So the units are compiled from a small staging folder, with the same relative
      # names on every machine: -Iinc -Igen, gen/lean_NNN.cpp (builder/kit compiles exactly like this).
      FLAGS="${FLAGS//"-I$PK -I$HERE -I$GEN"/-Iinc -Igen} -flto"
      SUFFIX=_lto
    fi
    ;;
  x86)
    CXX=${CXX:-g++}
    AR=${AR:-ar}
    FLAGS="$COMMON"
    ;;
  *) echo "unknown target $TARGET" >&2; exit 2 ;;
esac
if [ "${LEAN_PRINT_FLAGS:-0}" = 1 ]; then printf '%s\n' "$FLAGS"; exit 0; fi
# What builder/kit does about the machine's folders, so that these objects equal the ones infected-build compiles: the toolchain's
# system headers get a fixed name (the kit maps its own folder, in which the SDK sits as toolchain/, to /kit), and on Linux GCC is told
# that the working directory reads /proc/self/cwd (GCC streams the working directory into LTO objects and takes $PWD for it).
PWDFIX=
if [ -n "${SUFFIX:-}" ]; then
  FLAGS="$FLAGS -ffile-prefix-map=$SDK=/kit/toolchain"
  [ "$(uname -s)" = Linux ] && PWDFIX="PWD=/proc/self/cwd"
fi
[ -n "${SUFFIX:-}" ] && OUT=$OUT/lto
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
STAGE=.
if [ -n "${SUFFIX:-}" ]; then
  STAGE=${LEAN_STAGE:-$OUT/stage}      # GCC also streams the absolute working directory into the LTO objects: pass a fixed LEAN_STAGE to get identical objects
  rm -rf "$STAGE"; mkdir -p "$STAGE/inc/psprecomp"
  cp "$HERE"/lean_*.h "$STAGE/inc/"
  cp "$PK"/psprecomp/*.hpp "$STAGE/inc/psprecomp/"
  ln -sfn "$GEN" "$STAGE/gen"
fi
for f in "$GEN"/lean_[0-9]*.cpp "$GEN"/lean_table.cpp; do
  o=$OUT/$(basename "$f" .cpp).o
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$HERE/lean_abi.h" -nt "$o" ] || [ "$HERE/lean_vfpu.h" -nt "$o" ] || [ "$HERE/lean_vfpu_fast.h" -nt "$o" ] || [ "$GEN/lean_decls.h" -nt "$o" ]; then
    echo "$f"
  fi
done | nice -n 10 xargs -P "$JOBS" -I{} sh -c 'f={}; b=$(basename $f .cpp); o='"$OUT"'/$b.o; s=$(date +%s); seed=; src=$f; if [ "'"${SUFFIX:-}"'" = _lto ]; then seed=-frandom-seed=$b; src=gen/$b.cpp; cd '"$STAGE"'; fi; '"$PWDFIX $CXX $FLAGS"' $seed -c $src -o $o || exit 255; echo "$(basename $f) $(( $(date +%s) - s ))s" >> '"$OUT"'/compile_times.txt'
rm -f "$OUT/liblean_$TARGET${SUFFIX:-}.a"
"$AR" rcs "$OUT/liblean_$TARGET${SUFFIX:-}.a" "$OUT"/lean_[0-9]*.o "$OUT"/lean_table.o
echo "built $OUT/liblean_$TARGET${SUFFIX:-}.a"
