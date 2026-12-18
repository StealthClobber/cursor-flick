#!/usr/bin/env bash
# Builds cursor-flick.exe with Zig 0.17.0 (https://ziglang.org/download/), the version releases use.
#   bash build.sh            (from Git Bash)
# Which zig: $ZIG if set, else the path in a .zig-path file here (one line, not committed), else
# zig on your PATH.
# A running Cursor Flick locks its exe: the new build then waits in build/ until you quit it from the
# tray and run this again (or move build/cursor-flick.exe over the old one yourself).
set -euo pipefail
cd "$(dirname "$0")"
if [ -z "${ZIG:-}" ] && [ -f .zig-path ]; then ZIG=$(head -n 1 .zig-path | tr -d '\r'); fi
ZIG="${ZIG:-zig}"
if ! command -v "$ZIG" >/dev/null 2>&1; then
    echo "Zig not found ($ZIG): install Zig 0.17.0 and put it on PATH, or set ZIG=/path/to/zig"
    exit 1
fi
zv=$("$ZIG" version)
[ "$zv" = "0.17.0" ] || echo "note: Zig $zv, releases are built with 0.17.0 (the exe may differ)"
mkdir -p build
"$ZIG" cc -target x86_64-windows-gnu -O2 -std=c11 -Wall -Werror -Wno-unused-parameter \
    src/cursor_flick.c src/cursor_flick.rc -o build/cursor-flick.exe -s -Wl,--subsystem,windows \
    -luser32 -lgdi32 -lshell32 -lshcore -ladvapi32 -lcomdlg32 -ldwmapi -lgdiplus -luxtheme
# (src/settings_ui.c is #included by cursor_flick.c, so it is not listed here.)
rm -f build/cursor-flick.pdb build/cursor-flick.lib
if mv -f build/cursor-flick.exe cursor-flick.exe 2>/dev/null; then
    ls -l cursor-flick.exe
else
    echo "Cursor Flick is running: quit it from the tray, then run this again. New build: build/cursor-flick.exe"
fi
