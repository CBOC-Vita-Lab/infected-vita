#!/usr/bin/env bash
# apt-get install for the hosted runners, which now and then sit on a stalled mirror for half an hour: each try has a time limit.
#   usage: .github/scripts/apt-install.sh PACKAGE...
set -euo pipefail
sudo rm -f /var/lib/man-db/auto-update       # no man page index after the install
opts=(-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o DPkg::Lock::Timeout=120)
for try in 1 2 3; do
  if sudo timeout 240 apt-get "${opts[@]}" update -qq && sudo DEBIAN_FRONTEND=noninteractive timeout 420 apt-get "${opts[@]}" install -y -qq "$@"; then
    exit 0
  fi
  echo "::warning title=apt-get::try $try failed or ran out of time"
  sudo dpkg --configure -a || true
done
exit 1
