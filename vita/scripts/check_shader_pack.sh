#!/usr/bin/env bash
# The gate of the shipped shader pack: vita/shaders/shaders.vgxpack must hold both programs of every variant of
# vita/app/shader_variants.txt as the CURRENT shader sources write them (vitaGL finds a program by the hash of its source text, so any
# edit of gl_shaders.cpp makes the affected programs miss, and a player without libshacccg then gets a broken picture).
# The blit (the loading and error screens draw with it too), overlay, FXAA and sharpen programs must be in it as well.
#   usage: vita/scripts/check_shader_pack.sh PORTABLEKIT_DIR [PACK_DIR]
# To replace the pack: run the game on a Vita with the new sources, take its shader_cache folder, then
#   python3 vita/scripts/pack_shaders.py shader_cache vita/shaders/shaders.vgxpack && cp shader_cache/variants.txt vita/shaders/
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
pk=$(cd "${1:?usage: check_shader_pack.sh PORTABLEKIT_DIR [PACK_DIR]}" && pwd)
packdir=${2:-$root/vita/shaders}
[ -f "$packdir/shaders.vgxpack" ] && [ -f "$packdir/variants.txt" ] || { echo "error: no shaders.vgxpack and variants.txt in $packdir" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
${CXX:-g++} -std=c++20 -O1 -DXXH_INLINE_ALL -I"$pk/host/gpu/gl" -I"$pk/third_party" \
    "$root/tools/shader_variants/variants_in_cache.cpp" "$pk/host/gpu/gl/gl_shaders.cpp" -o "$tmp/variants_in_cache"
python3 -I "$root/vita/scripts/pack_shaders.py" --unpack "$packdir/shaders.vgxpack" "$tmp/cache"
"$tmp/variants_in_cache" --aux "$tmp/cache" || { echo "error: a program the game always needs is not in the pack" >&2; exit 1; }
list() { grep '^0x' "$1" | tr 'A-F' 'a-f' | sort -u; }
list "$root/vita/app/shader_variants.txt" > "$tmp/want"
"$tmp/variants_in_cache" "$tmp/cache" "$root/vita/app/shader_variants.txt" > "$tmp/have.txt"
list "$tmp/have.txt" > "$tmp/have"
list "$packdir/variants.txt" > "$tmp/shipped"
want=$(wc -l < "$tmp/want"); have=$(wc -l < "$tmp/have")
echo "shader pack: $have of $want variants of the current sources are in $(basename "$packdir")/shaders.vgxpack"
[ "$want" -gt 0 ] || { echo "error: vita/app/shader_variants.txt lists no variant" >&2; exit 1; }
if ! cmp -s "$tmp/want" "$tmp/have"; then
  echo "error: variants without a compiled program in the pack (the first 20):" >&2
  comm -23 "$tmp/want" "$tmp/have" | head -20 >&2
  exit 1
fi
# the VPK carries the variants.txt beside the pack, so it must be the same list
cmp -s "$tmp/want" "$tmp/shipped" || { echo "error: $packdir/variants.txt and vita/app/shader_variants.txt differ" >&2; exit 1; }
