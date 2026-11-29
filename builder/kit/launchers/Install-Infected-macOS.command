#!/bin/bash
# Double-click launcher for macOS: builds infected.vpk from your Infected.iso
# and optionally sends it straight to VitaShell over Wi-Fi FTP or USB.
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$DIR"
# Clear macOS Gatekeeper quarantine on unpacked kit binaries if present.
xattr -dr com.apple.quarantine "$DIR" 2>/dev/null || true
chmod +x "$DIR/infected-build" 2>/dev/null || true
exec "$DIR/infected-build" "$@"
