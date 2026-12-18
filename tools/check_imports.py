"""Checks which Windows functions cursor-flick.exe can call, and fails if any of them could be used
to touch another program, fake input or load extra code, or if the exe links a Windows library
outside a short allow-list (so no networking library can slip in).

    python tools/check_imports.py cursor-flick.exe          check (package.sh and the GitHub build run this)
    python tools/check_imports.py cursor-flick.exe --list   also print every imported function

An exe has to declare in its import table every DLL function it calls directly; this reads that
table (and the delay-load table, the other place imports can hide). It is a guard against an
accidental change, readable by anyone, not a proof against deliberately hidden code: that is what the
source code is for.
"""
import struct
import sys

# Windows libraries the app may link. A new feature that needs another one has to be added here on
# purpose, which makes it visible in review.
ALLOWED_DLLS = {
    'kernel32.dll', 'user32.dll', 'gdi32.dll', 'gdiplus.dll', 'shell32.dll', 'shcore.dll',
    'advapi32.dll', 'comdlg32.dll', 'dwmapi.dll', 'uxtheme.dll',
}
ALLOWED_PREFIXES = ('api-ms-win-crt-',)   # the Universal C Runtime (printf, malloc, ...)

# Functions that are never allowed, whatever library they come from.
FORBIDDEN = {
    # opening or changing another program
    'OpenProcess', 'OpenThread', 'ReadProcessMemory', 'WriteProcessMemory', 'VirtualAllocEx',
    'VirtualProtectEx', 'VirtualQueryEx', 'CreateRemoteThread', 'CreateRemoteThreadEx',
    'QueueUserAPC', 'SetThreadContext', 'DebugActiveProcess', 'NtReadVirtualMemory',
    'NtWriteVirtualMemory', 'NtOpenProcess',
    # hooks into other programs' input or windows
    'SetWindowsHookExA', 'SetWindowsHookExW', 'SetWinEventHook',
    # making up mouse or keyboard input
    'SendInput', 'mouse_event', 'keybd_event',
    # loading code that is not in the import table
    'LoadLibraryA', 'LoadLibraryW', 'LoadLibraryExA', 'LoadLibraryExW', 'GetProcAddress',
    'LdrLoadDll', 'LdrGetProcedureAddress',
}


def read_imports(path):
    d = open(path, 'rb').read()
    if d[:2] != b'MZ':
        sys.exit(f'{path}: not an exe')
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    if d[pe:pe + 4] != b'PE\0\0':
        sys.exit(f'{path}: not a PE file')
    nsec, = struct.unpack_from('<H', d, pe + 6)
    optsz, = struct.unpack_from('<H', d, pe + 20)
    opt = pe + 24
    if struct.unpack_from('<H', d, opt)[0] != 0x20B:
        sys.exit(f'{path}: not a 64-bit exe')
    dirs = opt + 112                       # PE32+ data directories
    secs = []
    for i in range(nsec):
        o = opt + optsz + 40 * i
        vsz, va, raw_sz, raw = struct.unpack_from('<IIII', d, o + 8)
        secs.append((va, max(vsz, raw_sz), raw))

    def off(rva):
        for va, sz, raw in secs:
            if va <= rva < va + sz:
                return rva - va + raw
        raise ValueError(f'address {rva:#x} is in no section')

    def cstr(o):
        return d[o:d.index(b'\0', o)].decode('ascii')

    def names(table):
        out, t = [], off(table)
        while True:
            e, = struct.unpack_from('<Q', d, t)
            if not e:
                return out
            out.append(f'#{e & 0xFFFF}' if e >> 63 else cstr(off(e & 0x7FFFFFFF) + 2))
            t += 8

    imports = {}
    rva, size = struct.unpack_from('<II', d, dirs + 8 * 1)      # import table
    if rva:
        o = off(rva)
        while True:
            ilt, _, _, name, iat = struct.unpack_from('<IIIII', d, o)
            if not name:
                break
            imports.setdefault(cstr(off(name)), []).extend(names(ilt or iat))
            o += 20
    rva, size = struct.unpack_from('<II', d, dirs + 8 * 13)     # delay-load import table
    if rva:
        o = off(rva)
        while True:
            _, name, _, _, int_rva = struct.unpack_from("<IIIII", d, o)
            if not name:
                break
            imports.setdefault(cstr(off(name)) + ' (delay-loaded)', []).extend(names(int_rva))
            o += 32
    return imports


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    imports = read_imports(path)
    problems = []
    for dll, funcs in sorted(imports.items(), key=lambda x: x[0].lower()):
        low = dll.lower()
        if '(delay-loaded)' in low:
            problems.append(f'{dll}: delay-loaded imports are not expected')
        elif low not in ALLOWED_DLLS and not low.startswith(ALLOWED_PREFIXES):
            problems.append(f'{dll}: library not on the allow-list')
        for f in funcs:
            if f in FORBIDDEN:
                problems.append(f'{dll}: {f} is forbidden')
            elif f.startswith('#'):
                problems.append(f'{dll}: import by number ({f}) hides which function it is')
        if '--list' in sys.argv:
            print(f'  {dll} ({len(funcs)}): {", ".join(sorted(funcs))}')
    count = sum(len(f) for f in imports.values())
    if problems:
        print(f'{path}: import check FAILED')
        for p in problems:
            print(f'  {p}')
        sys.exit(1)
    libs = ', '.join(sorted(d for d in imports if not d.lower().startswith(ALLOWED_PREFIXES)))
    print(f'  import check passed: {count} functions from {libs} and the C runtime; none forbidden')


if __name__ == '__main__':
    main()
