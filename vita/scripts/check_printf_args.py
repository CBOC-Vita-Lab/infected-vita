#!/usr/bin/env python3
"""
check_printf_args.py
Scans C/C++ source and header files under vita/ and port/ for VitaSDK newlib printf format traps,
specifically %zu, %zd, %zi, %zx, %zX in formatting functions like printf, fprintf, snprintf,
vsnprintf, logf, sceClibPrintf, boot_line, etc.
"""

import os
from pathlib import Path
import re
import sys

# Target functions to scan for
PRINTF_FUNCS = {
    "printf", "fprintf", "sprintf", "snprintf", "vprintf", "vfprintf", "vsprintf", "vsnprintf",
    "logf", "sceClibPrintf", "sceClibFprintf", "sceClibSnprintf", "sceClibVsnprintf",
    "boot_line", "dbg_printf", "debug_printf", "LOG", "INFO", "WARN", "ERROR"
}

# Regex to find function calls with string literals, or generic format strings.
# We'll search for %z[dhuixX] inside source files.
# More specifically, let's look for %z followed by d, i, o, u, x, X, n, etc.
Z_FORMAT_REGEX = re.compile(r'%z[diuoxXn]', re.IGNORECASE)

EXCLUDE_DIRS = {'.git', 'build', 'third_party', 'sysroot'}

def scan_files(root_dirs):
    matches = []
    for root_dir in root_dirs:
        if not os.path.exists(root_dir):
            continue
        for dirpath, dirnames, filenames in os.walk(root_dir):
            # Prune exclude dirs
            dirnames[:] = [d for d in dirnames if d not in EXCLUDE_DIRS]
            for filename in filenames:
                if filename.endswith(('.c', '.cpp', '.h', '.hpp', '.cc', '.cxx')):
                    filepath = os.path.join(dirpath, filename)
                    try:
                        with open(filepath, 'r', encoding='utf-8', errors='ignore') as f:
                            for line_num, line in enumerate(f, 1):
                                if Z_FORMAT_REGEX.search(line):
                                    matches.append((filepath, line_num, line.strip()))
                    except Exception as e:
                        print(f"Error reading {filepath}: {e}", file=sys.stderr)
    return matches

def main():
    if len(sys.argv) > 1:
        root_dirs = sys.argv[1:]
    else:
        repo_root = Path(__file__).resolve().parents[2]
        root_dirs = [str(repo_root / "vita"), str(repo_root / "port")]
    print(f"Scanning directories {root_dirs} for VitaSDK newlib %z format traps (%zu, %zd, etc.)...")
    matches = scan_files(root_dirs)
    
    if matches:
        print(f"\n[!] FOUND {len(matches)} potential %z format string violation(s):")
        for filepath, line_num, line_text in matches:
            print(f"  {filepath}:{line_num}: {line_text}")
        sys.exit(1)
    else:
        print("\n[+] SUCCESS: No %z format string violations found in vita/ or port/!")
        sys.exit(0)

if __name__ == '__main__':
    main()
