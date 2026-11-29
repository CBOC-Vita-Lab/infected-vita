#!/bin/bash
# Quick launcher for Linux: builds infected.vpk from your Infected.iso
# and optionally sends it straight to VitaShell over Wi-Fi FTP or USB.
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$DIR"
chmod +x "$DIR/infected-build" 2>/dev/null || true
exec "$DIR/infected-build" "$@"
