#!/usr/bin/env bash
# One script: LiveArea assets -> configure -> build -> infected.vpk -> dist/  (ELF unstripped, README-VITA.md, the VPK; the release documents are in vita/release, make_release.sh assembles them).
#   usage: vita/app/build.sh [--outdir DIR] [--dist DIR] [--vitagl release|debug|fast|store] [--ffmpeg nopt|pt] [--attr2 N]
#                            [--heap-mib N] [--lean-lib FILE | --aot-only] [--portablekit DIR] [--shader-cache DIR|NONE]
#                            [--pgo-gen | --pgo-use DIR | --no-pgo] [--order-file FILE] [--define NAME[=VALUE]] [--art DIR] [--clean] [--target NAME]
# Used without being asked for, when present: vita/shaders/shaders.vgxpack (--shader-cache), vita/app/pgo/*.gcda (--pgo-use) and
# vita/app/pgo/order.ld (--order-file); --no-pgo builds without the last two. vita/scripts/check_pgo.py says how well they match.
# --art DIR: the bubble and RetroFlow pictures to use (the layout of vita/vita/assets/art_from_disc.py and gen_bubble.py: DIR/livearea,
#            DIR/retroflow). Without it the committed pictures of vita/vita/art are used (original artwork, nothing from the game), so
#            that every machine packs the same bytes; --art draw runs gen_bubble.py with this machine's fonts instead.
# Defaults: build in build/vita and dist in dist/ of this repository (both ignored by git); PortableKit in third_party/PortableKit
#           (scripts/get-portablekit.sh) or next to this repository. Needs VITASDK set and --lean-lib (docs/BUILDING.md).
# The machine is shared: everything runs under nice and -j2.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)             # vita/app
tree=$(cd "$here/.." && pwd)                    # vita
proj=$(cd "$tree/.." && pwd)                    # repository root
source "$here/env.sh"
outdir="$proj/build/vita"; dist="$proj/dist"; vgl=release; ffm=nopt; attr2=12; heap=""; lean=""; aot_only=0; pk=""; shcache=""; pgo_mode=OFF; pgo_dir=""; order_ld=""; art=""; clean=0; target=""; no_pgo=0; defines=""
while [ $# -gt 0 ]; do
  case "$1" in
    --outdir) outdir=$2; shift 2;;
    --dist) dist=$2; shift 2;;
    --vitagl) vgl=$2; shift 2;;
    --ffmpeg) ffm=$2; shift 2;;
    --attr2) attr2=$2; shift 2;;
    --heap-mib) heap=$2; shift 2;;
    --lean-lib) lean=$2; shift 2;;
    --aot-only) aot_only=1; shift;;
    --portablekit) pk=$2; shift 2;;
    --shader-cache) shcache=$2; shift 2;;
    --pgo-gen)
      [ "$pgo_mode" = USE ] && { echo "error: --pgo-gen and --pgo-use are mutually exclusive" >&2; exit 2; }
      pgo_mode=GEN; shift;;
    --pgo-use)
      [ "$pgo_mode" = GEN ] && { echo "error: --pgo-gen and --pgo-use are mutually exclusive" >&2; exit 2; }
      [ $# -ge 2 ] || { echo "error: --pgo-use requires DIR" >&2; exit 2; }
      pgo_mode=USE; pgo_dir=$2; shift 2;;
    --order-file)
      [ $# -ge 2 ] || { echo "error: --order-file requires FILE" >&2; exit 2; }
      order_ld=$2; shift 2;;
    --no-pgo) no_pgo=1; shift;;
    --define)
      [[ "${2:-}" =~ ^[A-Za-z_][A-Za-z0-9_]*(=[A-Za-z0-9_.+-]*)?$ ]] || { echo "error: --define needs NAME or NAME=VALUE, got '${2:-}'" >&2; exit 2; }
      defines="${defines:+$defines;}$2"; shift 2;;
    --art) art=$2; shift 2;;
    --target) target=$2; shift 2;;
    --clean) clean=1; shift;;
    -h|--help) sed -n 2,14p "$0"; exit 0;;
    *) echo "unknown argument $1"; exit 2;;
  esac
done
[ $clean = 1 ] && rm -rf "$outdir"
mkdir -p "$outdir" "$dist"
if [ "$no_pgo" = 0 ] && [ "$pgo_mode" != GEN ]; then
  [ "$pgo_mode" = OFF ] && compgen -G "$here/pgo/*.gcda" >/dev/null && { pgo_mode=USE; pgo_dir=$here/pgo; }
  [ -z "$order_ld" ] && [ -f "$here/pgo/order.ld" ] && order_ld=$here/pgo/order.ld
fi
echo "== bubble and RetroFlow art"
[ -z "$art" ] && [ -f "$tree/vita/art/livearea/sce_sys/icon0.png" ] && art=$tree/vita/art
[ "$art" = draw ] && art=""
if [ -n "$art" ]; then
  [ -f "$art/livearea/sce_sys/icon0.png" ] || { echo "error: $art/livearea/sce_sys/icon0.png not found (see --art in the usage line)"; exit 2; }
  [ -f "$art/retroflow/COVERS/Homebrew/INFC00001.png" ] || echo "note: no RetroFlow cover in $art/retroflow; the package will not carry one"
else
  art="$outdir/art"
  rm -rf "$art"
  python3 -I "$tree/vita/assets/gen_bubble.py" "$art"
fi
echo "== configure (vitaGL=$vgl ffmpeg=$ffm ATTRIBUTE2=$attr2 pgo=$pgo_mode)"
extra=()
[ -n "$heap" ] && extra+=("-DNEWLIB_HEAP_MIB=$heap")
if [ "$aot_only" = 1 ]; then
  extra+=("-DINFECTED_AOT_ONLY=ON")
else
  [ -n "$lean" ] && extra+=("-DLEAN_LIB=$lean")
  case "$lean" in *_lto.a) extra+=("-DINFECTED_LEAN_LTO=ON");; ?*) extra+=("-DINFECTED_LEAN_LTO=OFF");; esac   # build_lib.sh LEAN_LTO=1 names it so
fi
[ -n "$pk" ] && extra+=("-DPORTABLEKIT_DIR=$pk")
nocache=0; [ "$shcache" = NONE ] && { shcache=""; nocache=1; }
if [ -n "$shcache" ]; then
  [ -d "$shcache" ] || { echo "error: --shader-cache dir not found: $shcache" >&2; exit 2; }
  shcache=$(cd "$shcache" && pwd)
  echo "== shader cache: $shcache"
  extra+=("-DINFECTED_SHADER_CACHE_DIR=$shcache")
elif [ "$nocache" = 1 ]; then
  extra+=("-DINFECTED_SHADER_CACHE_DIR=")
fi
extra+=("-DINFECTED_PGO=$pgo_mode")
extra+=("-DINFECTED_EXTRA_DEFINES=$defines")
if [ "$pgo_mode" = USE ]; then
  [ -n "$pgo_dir" ] && [ -d "$pgo_dir" ] || { echo "error: --pgo-use dir not found: $pgo_dir" >&2; exit 2; }
  pgo_dir=$(cd "$pgo_dir" && pwd)
  echo "== PGO use: $pgo_dir"
  extra+=("-DINFECTED_PGO_DIR=$pgo_dir")
else
  extra+=("-DINFECTED_PGO_DIR=")
fi
if [ -n "$order_ld" ]; then
  [ -f "$order_ld" ] || { echo "error: --order-file not found: $order_ld" >&2; exit 2; }
  order_ld="$(cd "$(dirname "$order_ld")" && pwd)/$(basename "$order_ld")"
  echo "== section order: $order_ld"
  extra+=("-DINFECTED_ORDER_LD=$order_ld")
else
  extra+=("-DINFECTED_ORDER_LD=")
fi
nice -n 10 cmake -S "$here" -B "$outdir" -DVITAGL_VARIANT="$vgl" -DFFMPEG_VARIANT="$ffm" -DVITA_ATTRIBUTE2="$attr2" \
      -DLIVEAREA_DIR="$art/livearea" -DRETROFLOW_DIR="$art/retroflow" -DCMAKE_BUILD_TYPE=Release ${extra[@]+"${extra[@]}"} > "$outdir/configure.log" 2>&1 \
      || { tail -40 "$outdir/configure.log"; exit 1; }
echo "== build"
: > "$outdir/build.log"      # every step appends: warnings.txt and check_pgo.py read the whole build
if [ -n "$target" ]; then
  nice -n 10 cmake --build "$outdir" --target "$target" -j2 >> "$outdir/build.log" 2>&1 || { grep -n "error\|Error" "$outdir/build.log" | head -40; exit 1; }
  exit 0
fi
build_or_fail() { nice -n 10 cmake --build "$outdir" --target "$1" -j2 >> "$outdir/build.log" 2>&1 || { grep -n "error\|Error" "$outdir/build.log" | head -40; exit 1; }; }
build_or_fail infected
# vita-elf-create needs >= 8 KiB between the end of the code segment and the next (64 KiB aligned) segment: measure, pad, relink.
need=8192
measure_free() { arm-vita-eabi-readelf -lW "$outdir/infected" | python3 -c "
import sys
loads=[l.split() for l in sys.stdin if l.strip().startswith('LOAD')]
# LOAD offset vaddr paddr filesz memsz flags align: the code segment ends at vaddr+filesz, the data segment starts at its vaddr
print(int(loads[1][2],16) - (int(loads[0][2],16) + int(loads[0][4],16)) if len(loads) > 1 else 1 << 20)"; }
# Re-measure after each relink: padding moves the code end, and the data segment can move to the next 64 KiB boundary.
for attempt in 1 2 3 4; do
  free=$(measure_free)
  { [ -z "$free" ] || [ "$free" -ge "$need" ]; } && break
  pad=$(grep -o "INFECTED_TEXT_PAD:STRING=[0-9]*" "$outdir/CMakeCache.txt" | cut -d= -f2 || true)
  pad=$(( ${pad:-0} + need + 4096 - free ))
  echo "== padding .text by $pad bytes (only $free bytes before the data segment, attempt $attempt)"
  nice -n 10 cmake -S "$here" -B "$outdir" -DINFECTED_TEXT_PAD="$pad" > "$outdir/configure2.log" 2>&1 || { tail -20 "$outdir/configure2.log"; exit 1; }
  build_or_fail infected
done
build_or_fail infected.vpk-vpk
echo "== dist"
cp -f "$outdir/infected.vpk" "$dist/infected.vpk"
cp -f "$outdir/infected" "$dist/infected.elf"             # unstripped: addr2line -e dist/infected.elf <pc>
[ -f "$tree/README-VITA.md" ] && cp -f "$tree/README-VITA.md" "$dist/README-VITA.md"
ls -la "$dist"
arm-vita-eabi-size "$outdir/infected" | tail -2
echo "VPK: $dist/infected.vpk"
