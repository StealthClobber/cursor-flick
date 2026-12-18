Cursor Flick
============

Makes your mouse cursor easy to spot when you flick it fast, for example over to another
monitor. While you flick, the cursor grows and flashes, then it goes back to normal.


Install
-------
1. Extract this zip to a folder you will keep, for example Documents\Cursor Flick.
   Don't run it from inside the zip: it keeps its settings next to cursor-flick.exe.

2. Double-click cursor-flick.exe.
   Windows may say "Windows protected your PC", because the app isn't code-signed.
   Click "More info", then "Run anyway".

3. The Settings window opens the first time. After that, Cursor Flick lives in the tray at
   the bottom right of the taskbar. It may be hidden under the ^ arrow: drag it onto the
   taskbar to keep it in view.
   - Double-click the tray icon (or run cursor-flick.exe again) to open Settings.
   - Right-click it for the menu: turn it on or off, preview the effect, quit.

To have it start with Windows, turn on "Start with Windows" in Settings.


Getting it to trigger
---------------------
"Flick speed" decides how fast a movement counts as a flick. It starts at 10,000 pixels per
second, which suits a 1440p screen. With Settings open, flick your mouse: your speed shows
under the slider. Set the slider a little below the speed of a deliberate flick. On a smaller
screen, try 6,000 to 8,000.

"Preview flick" shows the effect without flicking.


What you can change
-------------------
- Cursor colour: your everyday cursor's fill and outline. This changes your Windows cursors,
  so it stays even when Cursor Flick is closed. Reset puts Windows' own cursors back.
- Grow: how big the cursor gets, and how fast it shrinks back.
- Strobe: the colours it flashes, the outline while it flashes, and how fast. Your starting
  strobe is your own cursor with its fill and outline colours swapped.
  Zebra stripes: diagonal stripes that swap colours instead, with adjustable width.
- Pause for fullscreen apps, and Ignored apps: programs it leaves alone.

Flashing: the strobe flashes the cursor while you flick. If flashing bothers you, turn Strobe
off. Grow alone still makes the cursor easy to find.


Games and anti-cheat
--------------------
Cursor Flick only swaps Windows' own cursors, the same way the mouse pointer page in Windows
Settings does. To know where the pointer is, it asks Windows, and Windows tells it when the
mouse moves. It doesn't open, read or change other programs, inject anything, install hooks
or drivers, send any mouse or keyboard input, or use the internet. It leaves the cursor alone
while a fullscreen game is in front or a game hides or locks the cursor, and you can add any
game to Ignored apps.

Even so, nobody can promise how every anti-cheat judges every program. If a game's rules
worry you, quit Cursor Flick (tray menu > Quit) before playing it.


Uninstall
---------
1. In Settings, click Reset next to Cursor colour (if you changed it), and turn off
   "Start with Windows".
2. Right-click the tray icon > Quit.
3. Delete the folder.

Keep this order. If you delete the folder first while a cursor colour is set, Windows is left
pointing at cursor files that are gone. To fix that, pick a pointer style again in Windows
Settings (search for "mouse pointer style").


Files
-----
Everything it makes stays in its own folder: cursor-flick.ini (your settings, which you can
also edit in a text editor), cursor-flick.log, and a cursors folder.
"Start with Windows" adds an entry under
HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run.

Made and tested on Windows 11. It should also work on an up-to-date Windows 10 (64-bit).
