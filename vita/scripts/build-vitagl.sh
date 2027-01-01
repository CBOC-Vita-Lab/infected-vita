#!/usr/bin/env bash
# Build one vitaGL variant into $VITA_SYSROOT/lib/libvitaGL<suffix>.a
#   usage: build-vitagl.sh release|debug|fast|store|profile
# Source tree: third_party/vitaGL (vitaGL at e119b3e plus vita/scripts/patches/vitagl-*.patch; fetch-third-party.sh makes it). Each variant is built in its own copy.
# NOTE: GCC 15 defaults to -std=gnu23; vitaGL (C) needs -std=gnu17 (e.g. K&R-style () prototypes). Passed through CC.
set -euo pipefail
source "$(dirname "$0")/env.sh"
variant=${1:-release}

# --- flag sets (documented in VITAGL_NOTES.md section "Build flags") ---------------------------------------------
COMMON="NO_SPLASHSCREEN=1 HAVE_SHADER_CACHE=1 HAVE_VERTEX_LAYOUT_CACHE=1 NO_TEX_COMBINER=1 HAVE_ACCURATE_MSAA=1"
# The two vitaGL speed options the port's own GL calls were checked against (VITAGL_NOTES.md section 1, "Speed options"): in
# every shipping-style variant (release, store, profile). INDICES_SPEEDHACK: the vertex streams keep their 16-bit index source
# (the port draws 16-bit indices only, never instanced). SAMPLERS_SPEEDHACK: no null check per texture unit (every program has
# one sampler, unit 0, or none). Not in debug (bring-up keeps the checks) and not in fast (measurement build, its own list).
SPEED="INDICES_SPEEDHACK=1 SAMPLERS_SPEEDHACK=1"
case "$variant" in
  release) FLAGS="$COMMON NO_DEBUG=1 $SPEED"; SUFFIX="";;
  debug)   FLAGS="$COMMON LOG_ERRORS=1 HAVE_SHARK_LOG=1 HAVE_PROFILING=1 DEBUG_THREAD_SAFENESS=1 DEBUG_GLSL_TRANSLATOR=1"; SUFFIX="_debug";;
  # release + unsafe draw hacks: no client-array copy, no vertex-layout cache, no samplers null checks, in-place buffer
  # updates, and scratch (circular-pool) memory for GL_STREAM_DRAW/GL_DYNAMIC_DRAW buffers (see VITAGL_NOTES.md)
  fast)    FLAGS="$COMMON NO_DEBUG=1 DRAW_SPEEDHACK=1 SAMPLERS_SPEEDHACK=1 BUFFERS_SPEEDHACK=1 USE_SCRATCH_MEMORY=1"; SUFFIX="_fast";;
  # release + depth/stencil kept between GXM scenes (needed when the port goes default-FB -> FBO -> default-FB and keeps
  # depth-testing / scissoring / stencilling afterwards). Costs one depth+stencil load/store per scene.
  store)   FLAGS="$COMMON NO_DEBUG=1 $SPEED STORE_DEPTH_STENCIL=1"; SUFFIX="_store";;
  # release + vitaGL's own per-30-frame profile (time in draw calls, time waiting for the GPU, vertex-program cache hits),
  # printed through vgl_hook_printf into log.txt. For measuring on the console only.
  profile) FLAGS="$COMMON NO_DEBUG=1 $SPEED HAVE_PROFILING=1 LOG_ERRORS=1"; SUFFIX="_profile";;
  *) echo "unknown variant $variant"; exit 2;;
esac
# debug: route sceClibPrintf (vgl_log + shark log) into our file logger (symbol vgl_hook_printf is in the platform layer)
dir="$VITA_WS/build/vitagl-$variant"
OPT_CFLAGS="-mcpu=cortex-a9 -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -mfp16-format=ieee -O3 -fno-math-errno -fno-trapping-math -fno-signed-zeros -freciprocal-math -fno-semantic-interposition -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -munaligned-access -ffunction-sections -fdata-sections"
# The committed profile (vita/app/pgo) is used when there is one; VGL_PGO=OFF builds without it.
if [ -z "${VGL_PGO:-}" ] && compgen -G "$VITA_WS/app/pgo/*.gcda" >/dev/null; then
  VGL_PGO=USE; VGL_PGO_DIR=${VGL_PGO_DIR:-$VITA_WS/app/pgo}
fi
if [ "${VGL_PGO:-}" = "GEN" ]; then
  OPT_CFLAGS="$OPT_CFLAGS -fprofile-generate -fno-profile-values -fprofile-update=atomic -fprofile-info-section=gcov_info"
elif [ "${VGL_PGO:-}" = "USE" ]; then
  PGO_PREFIX="${VGL_PGO_PREFIX:-$dir}"
  if [ -n "${VGL_PGO_DIR:-}" ]; then
    OPT_CFLAGS="$OPT_CFLAGS -fprofile-use=\"${VGL_PGO_DIR}\" -fprofile-prefix-path=\"${PGO_PREFIX}\" -fno-profile-values -fprofile-partial-training -fprofile-correction -Wmissing-profile -Wno-error=coverage-mismatch"
  else
    OPT_CFLAGS="$OPT_CFLAGS -fprofile-use -fprofile-prefix-path=\"${PGO_PREFIX}\" -fno-profile-values -fprofile-partial-training -fprofile-correction -Wmissing-profile -Wno-error=coverage-mismatch"
  fi
fi
if [ -n "${VGL_EXTRA_CFLAGS:-}" ]; then
  OPT_CFLAGS="$OPT_CFLAGS ${VGL_EXTRA_CFLAGS}"
fi
CCX="arm-vita-eabi-gcc -std=gnu17 -I\"$VITA_SYSROOT/include\" $OPT_CFLAGS"
CXXX="arm-vita-eabi-g++ -I\"$VITA_SYSROOT/include\" $OPT_CFLAGS"
if [ "$variant" = debug ] || [ "$variant" = profile ]; then CCX="$CCX -DsceClibPrintf=vgl_hook_printf"; CXXX="$CXXX -DsceClibPrintf=vgl_hook_printf"; fi

rm -rf "$dir"; cp -r "$VITA_WS/third_party/vitaGL" "$dir"
cd "$dir"
for p in "$VITA_WS"/scripts/patches/vitagl-*.patch; do
  [ -f "$p" ] || continue
  if git apply --reverse --check "$p" >/dev/null 2>&1; then
    continue
  elif git apply --check "$p" >/dev/null 2>&1; then
    echo "Applying $(basename "$p")..."
    git apply "$p"
  fi
done
# The loop is silent about a patch that is neither in nor applicable, which is normal for one that a later patch builds on. The newest one
# has nothing after it: when it is not in, the library would be built without it.
last=$(ls "$VITA_WS"/scripts/patches/vitagl-*.patch | tail -n 1)
git apply --reverse --check "$last" >/dev/null 2>&1 || { echo "error: $(basename "$last") is not in the vitaGL source; remake it with fetch-third-party.sh" >&2; exit 1; }
nice -n 10 make -j${VGL_JOBS:-2} CC="$CCX" CXX="$CXXX" $FLAGS 2>&1 | tee make.log | tail -25
cp libvitaGL.a "$VITA_SYSROOT/lib/libvitaGL$SUFFIX.a"
cp source/vitaGL.h "$VITA_SYSROOT/include/vitaGL.h"
cp make.log "$VITA_SYSROOT/lib/libvitaGL$SUFFIX.log"      # check_pgo.py reads it
ls -la "$VITA_SYSROOT/lib/libvitaGL$SUFFIX.a"
echo "$variant: $FLAGS" > "$VITA_SYSROOT/lib/libvitaGL$SUFFIX.flags"
