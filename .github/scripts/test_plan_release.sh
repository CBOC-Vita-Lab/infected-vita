#!/usr/bin/env bash
# What may publish and what never does:  .github/scripts/test_plan_release.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fail=0
check() {  # HEADING EVENT REF RELEASED WANTED-build,release
  printf '# Changelog\n\n%s\n\ntext\n\n## Version 1.0 — old\n' "$1" > "$tmp/CHANGELOG.md"
  got=$(RELEASED=$4 "$here/plan-release.sh" "$tmp/CHANGELOG.md" "$2" "$3" | awk -F= '$1=="build"{b=$2} $1=="release"{r=$2} END{print b "," r}')
  [ "$got" = "$5" ] || { echo "FAIL: '$1' $2 $3 released=$4: $got, wanted $5"; fail=1; }
}
check '## Version 2.2 — Controls (December 2026)' push refs/heads/main false true,true
check '## Version 2.1.1 — Hotfix (December 2026)' push refs/heads/main false true,true
check '## Version 2.2 — (unreleased)'              push refs/heads/main false false,false
check '## Version 2.2 — Controls (Unreleased)'     push refs/heads/main false false,false
check '## Version 2.2 (unreleased) — Controls'     push refs/heads/main false false,false
check '## Unreleased'                              push refs/heads/main false false,false
check '## Version 2.2 — Controls (December 2026)' push refs/heads/main true  false,false
check '## Version 2.2 — Controls (December 2026)' workflow_dispatch refs/heads/main false false,false
check '## Version 2.2 — Controls (December 2026)' push refs/heads/builder-x false true,false
check '## Version 2.2 — Controls (December 2026)' pull_request refs/pull/1/merge false true,false
[ $fail = 0 ] && echo "plan-release: ok"
exit $fail
