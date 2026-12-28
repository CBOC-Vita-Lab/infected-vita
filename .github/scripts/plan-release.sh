#!/usr/bin/env bash
# Reads the first "## " heading of CHANGELOG.md and decides what the kits workflow does.
#   usage: plan-release.sh CHANGELOG EVENT REF      prints build=, release=, version= (the release check for an existing tag is the
#                                                   caller's: released=true|false in RELEASED, default false)
# A release needs ALL of: a push to main, a heading "## Version X.Y[.Z] - <text>" whose whole line does not say "unreleased", and no
# release of that version yet. A push to main that is not one builds nothing.
set -euo pipefail
changelog=${1:?changelog}; event=${2:?event}; ref=${3:?ref}
heading="$(grep -m1 '^## ' "$changelog" || true)"
version="$(printf '%s\n' "$heading" | sed -nE 's/^## +Version +([0-9]+(\.[0-9]+)+) +(—|–|-) +.*$/\1/p')"
release=false
if [ -n "$version" ] && ! printf '%s' "$heading" | grep -qi 'unreleased'; then
  if [ "$event" = push ] && [ "$ref" = refs/heads/main ] && [ "${RELEASED:-false}" != true ]; then release=true; fi
fi
build=true
if [ "$ref" = refs/heads/main ] && [ "$release" != true ]; then build=false; fi
printf 'build=%s\nrelease=%s\nversion=%s\n' "$build" "$release" "$version"
