# Cursor Flick

A small Windows tray app that makes your mouse cursor easier to spot with rapid movement. Flick the mouse fast, for example
over to another monitor, and for a moment the cursor grows and flashes (or turns into zebra stripes),
then goes back to normal.

<img src="docs/settings.png" alt="The Settings window" width="420">

## Download

Get **Cursor-Flick-*version*.zip** from [Releases](../../releases/latest), extract it to a folder you
keep (Documents\Cursor Flick, say) and run `cursor-flick.exe`. Settings opens the first time; after
that it lives in the tray. The README.txt in the zip explains the rest.

Made and tested on Windows 11; it should also work on an up-to-date 64-bit Windows 10.

The app isn't code-signed, so the first time Windows shows *"Windows protected your PC"*: click
**More info**, then **Run anyway**. You can [check your download](#check-your-download) first.

## What it does, and what it doesn't

While you flick, Cursor Flick swaps Windows' own system cursors for bigger or recoloured copies. If
you pick a cursor colour, it points your cursor scheme at recoloured copies of your cursor files, the
same setting Windows' mouse pointer page changes. To follow the pointer it asks Windows where it is
(`GetCursorPos`), and it registers for raw mouse input only as a "the mouse moved" wake-up signal.

It doesn't:

- open, read or change other programs: it never opens another process; Ignored apps reads exe names
  from the system's process list, the one Task Manager shows
- install hooks or drivers, or inject anything
- send mouse or keyboard input
- load code at run time, or use the network

It leaves the cursor alone while a fullscreen app is in front or a game hides or locks the cursor, and
it skips any program in Ignored apps.

**This is checked on every build.** An exe has to list every Windows function it calls directly in its
import table. [tools/check_imports.py](tools/check_imports.py) reads that table and fails the build if
it contains a function that can open another process, install a hook, fake input or load extra code, or
a library outside a short allow-list (so no networking library). Run it on any copy:
`python tools/check_imports.py cursor-flick.exe --list`.

No one can promise how every game's anti-cheat judges every program. If a game's rules worry you, quit
Cursor Flick before playing it.

Everything it writes stays in its own folder (cursor-flick.ini, cursor-flick.log and a cursors
folder), plus your Windows cursor scheme if you change the cursor colour, and an entry under
`HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run` if you turn on Start with Windows.

## Check your download

Releases are built by GitHub Actions ([.github/workflows/build.yml](.github/workflows/build.yml)) from
the tagged source, not on anyone's PC. Each release's notes list the SHA-256 of the zip and of the exe,
and the commands below with the names filled in.

- **Checksum.** In PowerShell, `Get-FileHash .\Cursor-Flick-1.0.0.zip`, and compare it with the release
  notes. This shows your file is the one that was published, unchanged.
- **Attestation.** GitHub signs a record of which repository, workflow and commit produced each release
  file, and keeps it in a public log. With the [GitHub CLI](https://cli.github.com/):
  `gh attestation verify Cursor-Flick-1.0.0.zip --repo <owner>/cursor-flick`.
- **Rebuild it.** The build is meant to be reproducible: the same source built with Zig 0.17.0 gives a
  byte-identical exe, in any folder and at any time. So the release's commit, built as below, should
  give an exe with the SHA-256 in the release notes.

## Build from source

You need [Git for Windows](https://gitforwindows.org/) (for Git Bash),
[Zig 0.17.0](https://ziglang.org/download/) and Python 3.

```bash
bash build.sh      # cursor-flick.exe
bash package.sh    # also: the import check, dist/Cursor-Flick-<version>.zip and dist/SHA256SUMS.txt
```

build.sh uses `zig` from your PATH. To use another one, set `ZIG=/path/to/zig.exe`, or put that path on
one line in a file named `.zig-path`. Releases use Zig 0.17.0: another version may build, but its exe
won't match the release byte for byte.

The source is in `src`: `cursor_flick.c` (tray, flick detection, cursor swapping), `settings_ui.c`
(the Settings window) and `base_colour.c` (recoloured cursors). `src/make_icon.py` redraws the icon
(needs Pillow); the .ico is committed. `autostart.ps1` turns Start with Windows on or off from
PowerShell, like the Settings switch.

## Making a release

1. Raise the version in `src/version.h`.
2. Commit, then tag and push: `git tag v1.0.1` and `git push origin main v1.0.1`.
3. The workflow builds, runs the checks, signs the attestation and creates a **draft** release with the
   zip and SHA256SUMS.txt. Look it over, add a VirusTotal link if you like, and click Publish.

## License

[MIT](LICENSE)
