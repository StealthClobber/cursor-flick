#!/usr/bin/env bash
# Builds cursor-flick.exe and makes the bundle to share with friends:
#   dist/Cursor-Flick-<version>.zip  =  Cursor Flick/cursor-flick.exe + Cursor Flick/README.txt
#   dist/SHA256SUMS.txt              =  SHA-256 of the zip and of the exe inside it
#   bash package.sh            (from Git Bash)
# Only those two files go in (an allow-list): your own cursor-flick.ini (settings and your Windows
# user paths), the log and the cursors folder never do. Each friend gets a fresh .ini on first run.
# The version comes from src/version.h.
set -euo pipefail
cd "$(dirname "$0")"

bash build.sh
exe=cursor-flick.exe
[ -f build/cursor-flick.exe ] && exe=build/cursor-flick.exe   # the running copy kept the old one in place

# no imports that could touch another program, fake input, load extra code or reach the network
python -I tools/check_imports.py "$exe"

ver=$(sed -n 's/^#define APP_VERSION_STR "\(.*\)".*/\1/p' src/version.h | tr -d '\r')
[ -n "$ver" ] || { echo "no APP_VERSION_STR in src/version.h"; exit 1; }
out="dist/Cursor-Flick-$ver.zip"

# nothing personal inside: your Windows user name and profile folder, as plain or UTF-16 text
python -I - "$exe" bundle/README.txt <<'PY'
import os, sys
needles = [n for n in (os.environ.get('USERNAME'), os.environ.get('USERPROFILE')) if n]
for path in sys.argv[1:]:
    data = open(path, 'rb').read().lower()
    for n in needles:
        for enc in ('utf-8', 'utf-16-le'):
            if n.lower().encode(enc) in data:
                sys.exit(f'{path} contains "{n}": not packaged')
print(f'  checked: no user name or profile path in {", ".join(sys.argv[1:])}')
PY

mkdir -p dist
rm -f "$out" dist/SHA256SUMS.txt
python -I - "$exe" bundle/README.txt "$out" <<'EOF'
import sys, zipfile
exe, readme, out = sys.argv[1:4]
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
    z.write(exe, 'Cursor Flick/cursor-flick.exe')
    # README with Windows line ends, for Notepad
    text = open(readme, encoding='utf-8').read().replace('\r\n', '\n').replace('\n', '\r\n')
    z.writestr('Cursor Flick/README.txt', text.encode('utf-8'))
with zipfile.ZipFile(out) as z:
    for i in z.infolist():
        print(f'  {i.filename}  ({i.file_size:,} bytes)')
# checksums, for the release notes and for anyone checking a download
import hashlib, os
sums = [(hashlib.sha256(open(out, 'rb').read()).hexdigest(), os.path.basename(out)),
        (hashlib.sha256(open(exe, 'rb').read()).hexdigest(), 'Cursor Flick/cursor-flick.exe')]
with open(os.path.join(os.path.dirname(out), 'SHA256SUMS.txt'), 'w', newline='\n') as f:
    for h, name in sums:
        f.write(f'{h}  {name}\n')
        print(f'  SHA-256 {h}  {name}')
EOF
ls -l "$out"
