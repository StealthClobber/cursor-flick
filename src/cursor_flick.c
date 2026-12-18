// Cursor Flick: makes the Windows mouse cursor stand out while you flick the mouse fast, so you can see
// where it lands (for example on another monitor), and puts it back to normal when you slow down.
// Two effects, each on or off on its own: grow (the cursor gets bigger) and strobe (it flashes between
// your own colour and strobe_colors, or with zebra on, its fill becomes diagonal stripes that swap
// colours).
//
// How it works: while the mouse moves, the pointer position is polled every ~10-16 ms. When
// NextScale() asks for a bigger cursor, or the strobe changes colour, every system cursor role (arrow,
// I-beam, hand, ...) is swapped for a bigger and/or recoloured copy of YOUR cursor scheme with
// SetSystemCursor. Going back to normal reloads your own cursors with SPI_SETCURSORS, so Windows' own
// per-monitor sizing comes back untouched. Nothing is written to your cursor settings.
//
// It stays out of the way:
//   - never while a fullscreen app or game is in front, or the cursor is hidden or locked in a
//     rectangle (games do both), or an app from ignore_apps is in front
//   - apps that draw their own cursor shapes are never touched: only Windows' own cursors are swapped
//   - when the mouse is still it does not poll at all: it sleeps until Windows reports mouse input
//     (raw input), plus one cheap position check every 0.5 s as a safety net (pen, touch, remote)
//
// Anti-cheat: it never opens, reads, writes or injects into another process, installs no hooks,
// sends no input and loads no driver. It only asks Windows where the pointer is and which window is
// in front, and swaps Windows' own cursors, like the cursor settings page does.
//
// If the program is killed while the cursor is big, run it again: it restores the normal cursors on
// start, on Quit, on logoff and on a crash.
//
//   cursor-flick.exe             run in the tray (double-click the icon for Settings, right-click for
//                                the menu); started again while running, it opens the Settings window
//   cursor-flick.exe --settings [dpi]   only the Settings window, no tray (testing; dpi = lay it out
//                                as if at that scaling, e.g. 144 for 150%)
//   cursor-flick.exe --demo      show the flick effect for 2 s, then quit
//   cursor-flick.exe --base-color FILL [OUTLINE] | reset   set your everyday cursor colours as RRGGBB
//                                (or put your original cursors back), then quit
//   cursor-flick.exe --recolor-file SRC DST FILL OUTLINE|auto [FILL2 WIDTH]   recolour one cursor file
//                                (a test; with FILL2 and WIDTH: zebra stripes of FILL and FILL2)
//   cursor-flick.exe --selftest  load + swap + restore once, sizes and timings in cursor-flick.log
//   cursor-flick.exe --reset     put the normal cursors back and quit
//   autostart.ps1 [-Remove]      start with Windows (HKCU Run key) / stop doing so
//
// Settings: the Settings window (src/settings_ui.c), stored in cursor-flick.ini beside the exe (written
// with defaults on first run). Edits made to the .ini in a text editor are picked up within 2 s.

#define WIN32_LEAN_AND_MEAN
#define OEMRESOURCE
#include <windows.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <tlhelp32.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define APP_NAME L"Cursor Flick"
#include "version.h"
#define WM_TRAY (WM_APP + 1)
#define TIMER_POLL 1
#define TIMER_DEMO 2
#define TIMER_RELOAD 3
#define TIMER_INI 4         /* every 2 s: was cursor-flick.ini edited outside? (one file time-stamp check) */
#define POLL_MS 10          /* while moving; Windows rounds this up to its timer tick, ~15.6 ms */
#define GUARD_POLL_MS 250   /* while a game/fullscreen app/ignored app has the cursor */
#define IDLE_POLL_MS 500    /* safety-net position check while asleep */
#define IDLE_AFTER_MS 500   /* go to sleep after the pointer has been still this long */
#define SCALE_STEP 0.5      /* requested scales are rounded to these steps: each step is 17 cursor swaps */
#define DEMO_MS 2000
#define MAX_SETS 64
#define MAX_COLOURS 8

enum { CMD_ENABLED = 100, CMD_GROW, CMD_STROBE, CMD_DEMO, CMD_SETTINGS, CMD_OPENINI, CMD_QUIT };

/* OFF: disabled. IDLE: mouse still, woken by raw input. ACTIVE: mouse moving, fast polling.
   GUARDED: something else owns the cursor (game, fullscreen, ignored app), slow polling. */
enum { MODE_OFF, MODE_IDLE, MODE_ACTIVE, MODE_GUARDED };

/* The cursor roles in HKCU\Control Panel\Cursors and their OCR_* ids for SetSystemCursor. */
typedef struct { const wchar_t *reg; const char *name; DWORD ocr; } Role;
static const Role ROLES[] = {
    { L"Arrow", "Arrow", 32512 },       { L"IBeam", "IBeam", 32513 },
    { L"Wait", "Wait", 32514 },         { L"Crosshair", "Crosshair", 32515 },
    { L"UpArrow", "UpArrow", 32516 },   { L"SizeNWSE", "SizeNWSE", 32642 },
    { L"SizeNESW", "SizeNESW", 32643 }, { L"SizeWE", "SizeWE", 32644 },
    { L"SizeNS", "SizeNS", 32645 },     { L"SizeAll", "SizeAll", 32646 },
    { L"No", "No", 32648 },             { L"Hand", "Hand", 32649 },
    { L"Appstarting", "AppStarting", 32650 }, { L"Help", "Help", 32651 },
    { L"NWPen", "NWPen", 32631 },       { L"Pin", "Pin", 32671 },
    { L"Person", "Person", 32672 },
};
#define NROLES ((int)(sizeof ROLES / sizeof ROLES[0]))

/* Masters, never handed to Windows. colour 0 = your own colours, n = strobe_colors[n - 1],
   LOOK_ZEBRA = zebra stripes, LOOK_ZEBRA + 1 = the same stripes with the two colours swapped. */
#define LOOK_ZEBRA 100
typedef struct { int px, colour; HCURSOR cur[NROLES]; } CursorSet;

typedef struct {
    double flickSpeed;        /* px/s that counts as a flick */
    BOOL grow;                /* a flick makes the cursor bigger */
    double bigScale;          /* how big the cursor gets (1 = normal) */
    double holdMs;            /* how long it stays big / keeps flashing after the flick ends */
    double shrinkMs;          /* how long shrinking back to normal takes */
    BOOL strobe;              /* a flick makes the cursor flash */
    COLORREF colours[MAX_COLOURS];   /* strobe_colors */
    int ncolours;
    double strobeMs;          /* how long each strobe colour shows */
    int strobeOutline;        /* outline colour while it flashes (COLORREF), -1 = your cursor's outline */
    BOOL zebra;               /* the strobe shows stripes of zebraColours instead of strobe_colors */
    COLORREF zebraColours[2]; /* zebra_colors */
    double zebraWidth;        /* stripe width in px on a 32 px cursor (they grow with the cursor) */
    BOOL skipFullscreen;      /* never while a fullscreen window is in front */
    BOOL logFlicks;           /* log every movement's top speed (diagnosis) */
    wchar_t ignoreApps[1024]; /* exe names, comma-separated */
} Config;

static Config g_cfg;
static CursorSet g_sets[MAX_SETS];
static int g_nsets;
/* What is on screen. g_custom = FALSE: your own cursors as Windows loaded them. Otherwise our copies
   at size step g_appliedQ (g_appliedPx pixels) in strobe colour g_appliedC (0 = your own colours). */
static BOOL g_custom;
static double g_appliedQ = 1.0;
static int g_appliedC, g_appliedPx;
static double g_scale = 1.0;      /* what NextScale last asked for */
static double g_holdLeft;         /* ms the cursor still stays big (NextScale) */
static double g_strobeMs;         /* how long the current strobe has been flashing */
static BOOL g_enabled = TRUE, g_demo, g_quitAfterDemo;
static double g_demoLeft, g_demoT;
static int g_mode = MODE_OFF;
static int g_baseSize = 32;       /* HKCU\Control Panel\Cursors\CursorBaseSize (size at 100% scaling) */
static wchar_t g_dir[MAX_PATH], g_iniPath[MAX_PATH], g_logPath[MAX_PATH];
static HWND g_wnd;
static NOTIFYICONDATAW g_nid;
static UINT g_msgTaskbarCreated;
static LARGE_INTEGER g_freq, g_lastT;
static POINT g_lastP, g_idleP;
static BOOL g_havePrev;
static double g_stillMs;          /* how long the pointer has not moved (ACTIVE) */
static BOOL g_wasHidden;          /* the pointer was hidden at the last tick */
static HWND g_fgWnd;              /* foreground window whose ignore_apps answer is cached */
static BOOL g_fgIgnored;
static BOOL g_burst, g_burstHit;  /* the movement being measured (Settings readout, log_flicks) */
static POINT g_burstFrom, g_burstPrev;
static double g_burstPeak, g_burstMs;
static double g_lastPeak;         /* top speed of the last fast movement, shown in Settings */
static unsigned g_moveSeq;        /* counts fast movements, so Settings knows when to redraw */
static HWND g_settingsWnd;        /* the Settings window while it is open */
static FILETIME g_iniStamp;       /* cursor-flick.ini's time stamp after our last read or write */

/* ---------------------------------------------------------------- small helpers */

static void Log(const char *fmt, ...)
{
    FILE *f = _wfopen(g_logPath, L"a");
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputc('\n', f);
    fclose(f);
}

static double NowMs(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)g_freq.QuadPart;
}

static UINT DpiAt(POINT p)
{
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &x, &y))) x = 96;
    return x;
}

/* Your normal cursor size in pixels on a monitor with this DPI. */
static int NormalPx(UINT dpi) { return MulDiv(g_baseSize, (int)dpi, 96); }

/* Height in pixels of a cursor's image. */
static int CursorPx(HCURSOR c)
{
    ICONINFO ii;
    if (!c || !GetIconInfo(c, &ii)) return -1;
    BITMAP bm = { 0 };
    int h;
    if (ii.hbmColor) { GetObjectW(ii.hbmColor, sizeof bm, &bm); h = bm.bmHeight; }
    else { GetObjectW(ii.hbmMask, sizeof bm, &bm); h = bm.bmHeight / 2; }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return h;
}

/* RRGGBB of a cursor's brightest opaque pixel (the self-test's check of what is on screen, and your
   own colour's swatch in Settings). */
static unsigned long CursorPeak(HCURSOR c)
{
    ICONINFO ii;
    unsigned long best = 0;
    if (!c || !GetIconInfo(c, &ii)) return 0;
    BITMAP bm = { 0 };
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof bm, &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
        int w = bm.bmWidth, h = bm.bmHeight, bestV = -1;
        BITMAPINFO bi = { { sizeof bi.bmiHeader, w, -h, 1, 32, BI_RGB } };
        DWORD *p = (DWORD *)malloc((size_t)w * h * 4);
        HDC dc = GetDC(NULL);
        if (p && GetDIBits(dc, ii.hbmColor, 0, h, p, &bi, DIB_RGB_COLORS) == h)
            for (int i = 0; i < w * h; i++) {
                if ((p[i] >> 24) < 200) continue;
                int r = (p[i] >> 16) & 0xFF, g = (p[i] >> 8) & 0xFF, b = p[i] & 0xFF;
                if (r + g + b > bestV) { bestV = r + g + b; best = p[i] & 0xFFFFFF; }
            }
        ReleaseDC(NULL, dc);
        free(p);
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return best;
}

/* ---------------------------------------------------------------- when to stay out of the way */

/* CURSOR_FREE: visible and free to move. CURSOR_HIDDEN: hidden, for example by a video player while
   the pointer sits still over a playing video; it reappears on the first movement, so this only skips
   the effect, it does not back off. CURSOR_LOCKED: locked in a rectangle, as games do (they also
   recentre it every frame, which would read as non-stop flicking), or unreadable: back off. */
enum { CURSOR_FREE, CURSOR_HIDDEN, CURSOR_LOCKED };

static int CursorState(POINT *p)
{
    CURSORINFO ci = { sizeof ci };
    if (!GetCursorPos(p) || !GetCursorInfo(&ci)) return CURSOR_LOCKED;
    RECT c;
    if (GetClipCursor(&c)) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (c.left > vx || c.top > vy || c.right < vx + vw || c.bottom < vy + vh) return CURSOR_LOCKED;
    }
    return (ci.flags & CURSOR_SHOWING) ? CURSOR_FREE : CURSOR_HIDDEN;
}

/* A window with no title bar that covers its whole monitor: games (exclusive or borderless),
   fullscreen video, F11 browsers. The desktop itself also covers the monitor, so it is let through. */
static BOOL IsFullscreen(HWND f)
{
    if (f == GetShellWindow() || f == GetDesktopWindow()) return FALSE;
    wchar_t cls[16];
    if (GetClassNameW(f, cls, 16) && (!wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Progman"))) return FALSE;
    /* Normal windows, also maximized ones on a monitor with no taskbar, or with a custom title bar. */
    if ((GetWindowLongW(f, GWL_STYLE) & WS_CAPTION) == WS_CAPTION || IsZoomed(f)) return FALSE;
    RECT r;
    MONITORINFO mi = { sizeof mi };
    if (!GetWindowRect(f, &r) || !GetMonitorInfoW(MonitorFromWindow(f, MONITOR_DEFAULTTONEAREST), &mi)) return FALSE;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top &&
           r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

/* Is the program that owns window f listed in ignore_apps?
   Anti-cheat: the exe name comes from the system's process list (the same list Task Manager shows),
   NOT from opening the program. Cursor Flick never opens a handle to any other process, so a game's
   anti-cheat never sees it touch the game. */
static BOOL AppIgnored(HWND f)
{
    if (!g_cfg.ignoreApps[0]) return FALSE;
    DWORD pid = 0;
    GetWindowThreadProcessId(f, &pid);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return FALSE;
    PROCESSENTRY32W pe = { sizeof pe };
    BOOL found = FALSE;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (pe.th32ProcessID == pid) { found = TRUE; break; }
    CloseHandle(snap);
    if (!found) return FALSE;
    const wchar_t *exe = pe.szExeFile;
    size_t exeLen = wcslen(exe);
    for (const wchar_t *s = g_cfg.ignoreApps; *s;) {
        while (*s == L',' || *s == L' ') s++;
        const wchar_t *e = s;
        while (*e && *e != L',') e++;
        const wchar_t *t = e;
        while (t > s && t[-1] == L' ') t--;
        if (t > s && (size_t)(t - s) == exeLen && !_wcsnicmp(exe, s, exeLen)) return TRUE;
        s = e;
    }
    return FALSE;
}

/* The program in front wants the cursor left alone. The ignore_apps answer is looked up once per
   foreground window (a process list snapshot), the fullscreen test is a few cheap calls. */
static BOOL ForegroundBlocks(void)
{
    HWND f = GetForegroundWindow();
    if (!f) return FALSE;
    if (f != g_fgWnd) { g_fgWnd = f; g_fgIgnored = AppIgnored(f); }
    return g_fgIgnored || (g_cfg.skipFullscreen && IsFullscreen(f));
}

/* ---------------------------------------------------------------- settings */

static void IniStampNow(void);

/* "FF00FF, 00A0FF" (RRGGBB, # allowed) -> up to max COLORREFs; returns how many. */
static int ColourList(const wchar_t *list, COLORREF *out, int max)
{
    int n = 0;
    for (const wchar_t *s = list; *s && n < max;) {
        while (*s == L',' || *s == L' ' || *s == L'#') s++;
        wchar_t *end;
        unsigned long v = wcstoul(s, &end, 16);
        if (end - s == 6)   /* RRGGBB -> COLORREF (0x00BBGGRR) */
            out[n++] = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
        else if (end == s) { while (*s && *s != L',') s++; continue; }
        s = end;
    }
    return n;
}

static double IniNum(const wchar_t *key, double def, double lo, double hi)
{
    wchar_t buf[64], *end;
    GetPrivateProfileStringW(L"cursor-flick", key, L"", buf, 64, g_iniPath);
    double v = wcstod(buf, &end);
    if (end == buf) v = def;
    return v < lo ? lo : v > hi ? hi : v;
}

static void BaseColours(COLORREF *fill, COLORREF *outline);   /* base_colour.c */

static BOOL IniHas(const wchar_t *key)
{
    wchar_t buf[8];
    GetPrivateProfileStringW(L"cursor-flick", key, L"\x01", buf, 8, g_iniPath);
    return buf[0] != 1;
}

/* Settings added after your .ini was written are added with their comment at the end of the
   [cursor-flick] section (other sections, such as [original_cursors], may follow it); your values stay. */
static void EnsureIniKey(const wchar_t *key, const char *block)
{
    if (IniHas(key)) return;
    FILE *f = _wfopen(g_iniPath, L"rb");
    if (!f) return;
    char *text = NULL;
    long n = 0;
    if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) >= 0 && n < (1 << 20) && !fseek(f, 0, SEEK_SET) &&
        (text = (char *)malloc((size_t)n + 1)) && fread(text, 1, (size_t)n, f) == (size_t)n)
        text[n] = 0;
    else { free(text); text = NULL; }
    fclose(f);
    if (!text) return;
    /* where [cursor-flick] ends: the line of the next section header after it, else the end */
    long at = n;
    const char *sec = strstr(text, "[cursor-flick]");
    for (const char *p = sec ? sec + 14 : NULL; p && *p; p++)
        if (p[0] == '\n' && p[1] == '[') { at = (long)(p + 1 - text); break; }
    BOOL needNl = at > 0 && text[at - 1] != '\n', crlf = strstr(text, "\r\n") != NULL;   /* keep its line ends */
    f = _wfopen(g_iniPath, L"wb");
    if (f) {
        fwrite(text, 1, (size_t)at, f);
        if (needNl) fputs(crlf ? "\r\n" : "\n", f);
        for (const char *c = block; *c; c++) {
            if (*c == '\n' && crlf) fputc('\r', f);
            fputc(*c, f);
        }
        fwrite(text + at, 1, (size_t)(n - at), f);
        fclose(f);
    }
    free(text);
}

static void LoadConfig(void)
{
    if (GetFileAttributesW(g_iniPath) == INVALID_FILE_ATTRIBUTES) {
        FILE *f = _wfopen(g_iniPath, L"w");
        if (f) {
            fputs("[cursor-flick]\n"
                  "; How fast the pointer must move to count as a flick, in screen pixels per second.\n"
                  "; Careful aiming is usually under 1500; a flick across a 2560 px monitor is 10000+.\n"
                  "flick_speed=10000\n"
                  "; How big the cursor gets during a flick (1 = your normal size).\n"
                  "big_scale=2\n"
                  "; How long it stays big after the flick ends (ms), so you can spot where it landed.\n"
                  "hold_ms=800\n"
                  "; How long shrinking back to normal takes (ms). 0 = snap back.\n"
                  "shrink_ms=0\n", f);
            fclose(f);
        }
    }
    EnsureIniKey(L"skip_fullscreen",
                 "\n; Leave the cursor alone while a fullscreen game or app is in front (1 = on, 0 = off).\n"
                 "skip_fullscreen=1\n");
    EnsureIniKey(L"ignore_apps",
                 "; Programs whose cursor is never changed while they are in front: exe names, comma-separated.\n"
                 "; Example: ignore_apps=helldivers2.exe, photoshop.exe\n"
                 "ignore_apps=\n");
    EnsureIniKey(L"grow",
                 "\n; What a flick does. Each is 1 = on, 0 = off, and both can be on (also in the tray menu).\n"
                 "; grow: the cursor gets bigger (big_scale, hold_ms, shrink_ms above).\n"
                 "grow=1\n");
    EnsureIniKey(L"strobe",
                 "; strobe: the cursor flashes between your own colour and strobe_colors while you flick\n"
                 "; and for hold_ms after.\n"
                 "strobe=1\n");
    /* First run: the strobe starts as your own cursor with its colours swapped (a white cursor with a
       black outline flashes black with a white outline), and the zebra stripes use the same two. */
    char defStrobe[16] = "FF00FF", defOutline[16] = "", defZebra[24] = "000000, FFFFFF", block[400];
    if (!IniHas(L"strobe_colors") || !IniHas(L"strobe_outline") || !IniHas(L"zebra_colors")) {
        COLORREF fill, outline;
        BaseColours(&fill, &outline);
        int diff = abs(GetRValue(fill) - GetRValue(outline)) + abs(GetGValue(fill) - GetGValue(outline)) +
                   abs(GetBValue(fill) - GetBValue(outline));
        if (diff >= 96) {   /* clearly two colours; else magenta, which shows on anything */
            snprintf(defStrobe, sizeof defStrobe, "%02X%02X%02X", GetRValue(outline), GetGValue(outline), GetBValue(outline));
            snprintf(defOutline, sizeof defOutline, "%02X%02X%02X", GetRValue(fill), GetGValue(fill), GetBValue(fill));
            snprintf(defZebra, sizeof defZebra, "%02X%02X%02X, %02X%02X%02X", GetRValue(fill), GetGValue(fill), GetBValue(fill),
                     GetRValue(outline), GetGValue(outline), GetBValue(outline));
        }
        Log("first-run colours from your cursor: strobe %s, outline %s, zebra %s", defStrobe, defOutline[0] ? defOutline : "yours", defZebra);
    }
    snprintf(block, sizeof block,
             "; The colours it flashes, as RRGGBB hex, comma-separated, e.g. FF00FF or FF0000, 00A0FF.\n"
             "; It cycles: your own colour, then each of these, then your own again.\n"
             "strobe_colors=%s\n", defStrobe);
    EnsureIniKey(L"strobe_colors", block);
    snprintf(block, sizeof block,
             "; The outline colour while it flashes, as RRGGBB (e.g. 000000 for a black outline).\n"
             "; Empty = the same outline as your cursor.\n"
             "strobe_outline=%s\n", defOutline);
    EnsureIniKey(L"strobe_outline", block);
    EnsureIniKey(L"strobe_ms",
                 "; How long each colour shows (ms). Windows' timer rounds it to steps of about 16 ms.\n"
                 "strobe_ms=150\n");
    EnsureIniKey(L"zebra",
                 "; zebra: 1 = while it flashes, the cursor's fill is diagonal stripes of zebra_colors that swap\n"
                 "; colours every strobe_ms (instead of strobe_colors). Needs strobe=1. The outline is strobe_outline.\n"
                 "zebra=0\n");
    snprintf(block, sizeof block,
             "; The two stripe colours, as RRGGBB, e.g. 000000, FFFFFF.\n"
             "zebra_colors=%s\n", defZebra);
    EnsureIniKey(L"zebra_colors", block);
    EnsureIniKey(L"zebra_width",
                 "; Stripe width in pixels on a normal-size (32 px) cursor; the stripes grow with the cursor.\n"
                 "zebra_width=5\n");
    EnsureIniKey(L"log_flicks",
                 "\n; Diagnosis: 1 = write every fast mouse movement (top speed, from/to monitor) and every time\n"
                 "; the guard steps in to cursor-flick.log. Leave at 0 normally: the log grows all day.\n"
                 "log_flicks=0\n");
    g_cfg.flickSpeed = IniNum(L"flick_speed", 10000, 100, 1e6);
    g_cfg.grow = IniNum(L"grow", 1, 0, 1) >= 0.5;
    g_cfg.bigScale = IniNum(L"big_scale", 2, 1, 6);
    g_cfg.holdMs = IniNum(L"hold_ms", 800, 0, 10000);
    g_cfg.shrinkMs = IniNum(L"shrink_ms", 0, 0, 10000);
    g_cfg.strobe = IniNum(L"strobe", 1, 0, 1) >= 0.5;
    g_cfg.strobeMs = IniNum(L"strobe_ms", 150, 15, 2000);
    g_cfg.zebra = IniNum(L"zebra", 0, 0, 1) >= 0.5;
    g_cfg.zebraWidth = IniNum(L"zebra_width", 5, 0.5, 32);
    g_cfg.skipFullscreen = IniNum(L"skip_fullscreen", 1, 0, 1) >= 0.5;
    g_cfg.logFlicks = IniNum(L"log_flicks", 0, 0, 1) >= 0.5;
    GetPrivateProfileStringW(L"cursor-flick", L"ignore_apps", L"", g_cfg.ignoreApps, 1024, g_iniPath);

    wchar_t list[256];
    GetPrivateProfileStringW(L"cursor-flick", L"strobe_colors", L"FF00FF", list, 256, g_iniPath);
    g_cfg.ncolours = ColourList(list, g_cfg.colours, MAX_COLOURS);
    GetPrivateProfileStringW(L"cursor-flick", L"zebra_colors", L"000000, FFFFFF", list, 256, g_iniPath);
    int nz = ColourList(list, g_cfg.zebraColours, 2);
    if (nz < 1) g_cfg.zebraColours[0] = RGB(0, 0, 0);
    if (nz < 2) g_cfg.zebraColours[1] = g_cfg.zebraColours[0] == RGB(255, 255, 255) ? RGB(0, 0, 0) : RGB(255, 255, 255);

    wchar_t so[16], *soEnd;
    GetPrivateProfileStringW(L"cursor-flick", L"strobe_outline", L"", so, 16, g_iniPath);
    wchar_t *sos = so[0] == L'#' ? so + 1 : so;
    unsigned long sov = wcstoul(sos, &soEnd, 16);
    g_cfg.strobeOutline = soEnd - sos == 6 ? (int)RGB((sov >> 16) & 0xFF, (sov >> 8) & 0xFF, sov & 0xFF) : -1;

    g_fgWnd = NULL;   /* re-check the window in front against the new list */
    IniStampNow();
    Log("settings: flick_speed=%g grow=%d big_scale=%g hold_ms=%g shrink_ms=%g strobe=%d strobe_colors=%d "
        "strobe_ms=%g zebra=%d zebra_width=%g skip_fullscreen=%d ignore_apps=%ls", g_cfg.flickSpeed, g_cfg.grow,
        g_cfg.bigScale, g_cfg.holdMs, g_cfg.shrinkMs, g_cfg.strobe, g_cfg.ncolours, g_cfg.strobeMs, g_cfg.zebra,
        g_cfg.zebraWidth, g_cfg.skipFullscreen,
        g_cfg.ignoreApps);
}

/* Changes made in the tray menu or the Settings window are written back key by key (only that one
   value is rewritten, your comments stay). The file's time stamp is remembered after each of our own
   writes, so only edits made outside (in Notepad) trigger a reload. */
static void IniStampNow(void)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &a)) g_iniStamp = a.ftLastWriteTime;
}

static BOOL IniChangedOutside(void)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &a) &&
           CompareFileTime(&a.ftLastWriteTime, &g_iniStamp) != 0;
}

static void IniWrite(const wchar_t *key, const wchar_t *value)
{
    WritePrivateProfileStringW(L"cursor-flick", key, value, g_iniPath);
    IniStampNow();
}

static void IniWriteNum(const wchar_t *key, double v)
{
    wchar_t b[32];
    swprintf(b, 32, L"%g", v);
    IniWrite(key, b);
}

static void SaveSwitch(const wchar_t *key, BOOL on) { IniWrite(key, on ? L"1" : L"0"); }

static void ReadBaseSize(void)
{
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Cursors", L"CursorBaseSize", RRF_RT_REG_DWORD,
                     NULL, &v, &n) == ERROR_SUCCESS && v >= 16 && v <= 512)
        g_baseSize = (int)v;
    else
        g_baseSize = 32;
}

/* ---------------------------------------------------------------- big cursor sets */

/* One role of your current scheme at px pixels. LoadImage scales the hotspot along with the image. */
static HCURSOR LoadRole(int i, int px)
{
    wchar_t raw[MAX_PATH] = L"", path[MAX_PATH];
    DWORD bytes = sizeof raw;
    HCURSOR c = NULL;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Cursors", ROLES[i].reg,
                     RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, raw, &bytes) == ERROR_SUCCESS
        && raw[0] && ExpandEnvironmentStringsW(raw, path, MAX_PATH))
        c = (HCURSOR)LoadImageW(NULL, path, IMAGE_CURSOR, px, px, LR_LOADFROMFILE);
    if (!c)   /* empty in the registry = the built-in Windows cursor */
        c = (HCURSOR)LoadImageW(NULL, MAKEINTRESOURCEW(ROLES[i].ocr), IMAGE_CURSOR, px, px, 0);
    return c;
}

/* What a cursor's fill becomes: colour a, or (width > 0) diagonal stripes of a and b (zebra). */
typedef struct { COLORREF a, b; double width; } FillSpec;

static FillSpec SolidFill(COLORREF c) { FillSpec f = { c, c, 0 }; return f; }

/* The fill colour at pixel (x, y), counted from the top left, of an image w pixels wide. The stripes
   run from bottom left to top right, `width` pixels wide on a 32 px cursor: a bigger image (or the
   grown cursor) gets proportionally wider stripes, so every size looks the same. The edges between
   stripes are anti-aliased: a pixel within half a pixel of an edge mixes the two colours. */
static COLORREF StripeAt(const FillSpec *f, int x, int y, int w)
{
    if (f->width <= 0) return f->a;
    double t = f->width * w / 32.0;              /* stripe width in this image's pixels */
    double u = (x + y + 1) * 0.70710678 / t;     /* the pixel centre, measured across the stripes */
    double k = floor(u), frac = u - k;
    double edge = (frac < 0.5 ? frac : 1 - frac) * t;   /* pixels to the nearest edge */
    double own = edge + 0.5 > 1 ? 1 : edge + 0.5;      /* share of this stripe's colour */
    BOOL odd = (long long)k & 1;
    COLORREF c = odd ? f->b : f->a, o = odd ? f->a : f->b;
    return RGB(lround(GetRValue(o) + (GetRValue(c) - GetRValue(o)) * own),
               lround(GetGValue(o) + (GetGValue(c) - GetGValue(o)) * own),
               lround(GetBValue(o) + (GetBValue(c) - GetBValue(o)) * own));
}

/* Recolours n 32-bit pixels (bytes B, G, R, A, as in bitmaps and cursor files; rows of w, top row
   first) to the fill. Each pixel keeps its brightness relative to the brightest pixel and takes the
   fill's hue: the fill (white, or the colour you picked in Windows) becomes the fill colour (or its
   stripes), a black outline stays black, anti-aliased edges and the shadow stay smooth, alpha is
   untouched. The fallback for cursors without a file (Windows' built-in ones). */
static void TintPixels(BYTE *px, int w, int n, const FillSpec *fill)
{
    int peak = 0;
    BOOL alpha = FALSE;
    for (int i = 0; i < n; i++) if (px[i * 4 + 3]) { alpha = TRUE; break; }
    for (int i = 0; i < n; i++) {
        if (alpha && !px[i * 4 + 3]) continue;   /* fully transparent pixels do not count */
        BYTE *q = px + i * 4;
        int v = q[2] > q[1] ? (q[2] > q[0] ? q[2] : q[0]) : (q[1] > q[0] ? q[1] : q[0]);
        if (v > peak) peak = v;
    }
    if (peak == 0) return;
    for (int i = 0; i < n; i++) {
        BYTE *q = px + i * 4;
        COLORREF rgb = StripeAt(fill, i % w, i / w, w);
        int tr = GetRValue(rgb), tg = GetGValue(rgb), tb = GetBValue(rgb);
        int v = q[2] > q[1] ? (q[2] > q[0] ? q[2] : q[0]) : (q[1] > q[0] ? q[1] : q[0]);
        if (v > peak) v = peak;
        q[2] = (BYTE)(tr * v / peak);
        q[1] = (BYTE)(tg * v / peak);
        q[0] = (BYTE)(tb * v / peak);
    }
}

/* A copy of cursor src in the fill (see TintPixels). Old black-and-white cursors without a colour
   image cannot be recoloured: they get a plain copy. */
static HCURSOR TintCursor(HCURSOR src, const FillSpec *fill)
{
    ICONINFO ii;
    if (!src || !GetIconInfo(src, &ii)) return NULL;
    HCURSOR out = NULL;
    BITMAP bm = { 0 };
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof bm, &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
        int w = bm.bmWidth, h = bm.bmHeight;
        BITMAPINFO bi = { 0 };
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;   /* top-down */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void *bits = NULL;
        HBITMAP dib = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        HDC dc = GetDC(NULL);
        if (dib && GetDIBits(dc, ii.hbmColor, 0, h, bits, &bi, DIB_RGB_COLORS) == h) {
            TintPixels((BYTE *)bits, w, w * h, fill);
            ICONINFO o = { FALSE, ii.xHotspot, ii.yHotspot, ii.hbmMask, dib };
            out = CreateIconIndirect(&o);   /* copies both bitmaps */
        }
        ReleaseDC(NULL, dc);
        if (dib) DeleteObject(dib);
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return out ? out : (HCURSOR)CopyImage(src, IMAGE_CURSOR, 0, 0, 0);
}

/* your everyday cursor colours, and the strobe colours' cursor files */
#include "base_colour.c"

static void FlushSets(void)
{
    for (int s = 0; s < g_nsets; s++)
        for (int i = 0; i < NROLES; i++)
            if (g_sets[s].cur[i]) DestroyCursor(g_sets[s].cur[i]);
    g_nsets = 0;
}

/* The zebra stripes in phase 0 or 1 (the colours swapped). */
static FillSpec ZebraFill(int phase)
{
    FillSpec f = { g_cfg.zebraColours[phase & 1], g_cfg.zebraColours[!(phase & 1)], g_cfg.zebraWidth };
    return f;
}

/* Your scheme at px pixels in look `colour` (0 = your own colours, else a strobe colour or LOOK_ZEBRA
   + phase). Loaded from disk once per size. A strobe look is made from your original cursor files
   (base_colour.c: the fill takes the colour or stripes, the outline stays); a role without a file
   (Windows' built-in cursor) is tinted in memory. */
static CursorSet *GetSet(int px, int colour)
{
    for (int s = 0; s < g_nsets; s++)
        if (g_sets[s].px == px && g_sets[s].colour == colour) return &g_sets[s];
    if (g_nsets >= MAX_SETS - 1) FlushSets();   /* leaves room for the uncoloured set below */
    CursorSet *base = colour ? GetSet(px, 0) : NULL;
    CursorSet *set = &g_sets[g_nsets++];
    double t0 = NowMs();
    set->px = px;
    set->colour = colour;
    int ok = 0, outline = !colour ? OUTLINE_AUTO : g_cfg.strobeOutline >= 0 ? g_cfg.strobeOutline : ChosenOutline();
    BOOL zebra = colour >= LOOK_ZEBRA;
    FillSpec fill = !colour ? SolidFill(0) : zebra ? ZebraFill(colour - LOOK_ZEBRA) : SolidFill(g_cfg.colours[colour - 1]);
    for (int i = 0; i < NROLES; i++) {
        wchar_t path[MAX_PATH];
        if (!base) set->cur[i] = LoadRole(i, px);
        else if (StrobeFile(i, &fill, outline, path))
            set->cur[i] = (HCURSOR)LoadImageW(NULL, path, IMAGE_CURSOR, px, px, LR_LOADFROMFILE);
        else set->cur[i] = NULL;
        if (!set->cur[i] && base) set->cur[i] = TintCursor(base->cur[i], &fill);
        if (set->cur[i]) ok++;
    }
    Log("made %d px cursors, %ls %d, outline %ls (%d of %d roles) in %.1f ms", px,
        zebra ? L"zebra stripes" : L"colour", zebra ? colour - LOOK_ZEBRA : colour,
        outline == OUTLINE_AUTO ? L"auto" : colour && g_cfg.strobeOutline >= 0 ? L"strobe's" : L"yours", ok, NROLES,
        NowMs() - t0);
    return set;
}

static double RoundScale(double scale)
{
    double q = floor(scale / SCALE_STEP + 0.5) * SCALE_STEP;
    return q < 1.0 + 1e-9 ? 1.0 : q;
}

/* Loads every size and colour a flick can ask for on every monitor now, so the first flick does not
   wait on disk. While it flashes the cursor is at full size (grow on) or normal size (grow off). */
static BOOL CALLBACK PreloadMonitor(HMONITOR m, HDC dc, LPRECT r, LPARAM lp)
{
    UINT dpi = 96, y = 96;
    if (FAILED(GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &dpi, &y))) dpi = 96;
    double qmax = RoundScale(g_cfg.bigScale);
    if (g_cfg.grow)
        for (double q = 1.0 + SCALE_STEP; q <= qmax + 1e-9; q += SCALE_STEP)
            GetSet((int)lround(NormalPx(dpi) * q), 0);
    if (g_cfg.strobe) {
        int px = (int)lround(NormalPx(dpi) * (g_cfg.grow ? qmax : 1.0));
        GetSet(px, 0);
        if (g_cfg.zebra) { GetSet(px, LOOK_ZEBRA); GetSet(px, LOOK_ZEBRA + 1); }
        else for (int c = 1; c <= g_cfg.ncolours; c++) GetSet(px, c);
    }
    return TRUE;
}

static void Preload(void) { EnumDisplayMonitors(NULL, NULL, PreloadMonitor, 0); }

/* Puts your own cursors back exactly as Windows had them. fWinIni = 0: nothing is saved or broadcast.
   This also resets cursors any other program set with SetSystemCursor, so outside of start-up and
   crashes it only runs when our cursors are actually showing (RestoreIfBig). */
static void RestoreNormal(void)
{
    SystemParametersInfoW(SPI_SETCURSORS, 0, NULL, 0);
    g_custom = FALSE;
    g_appliedQ = 1.0;
    g_appliedC = 0;
}

static void RestoreIfBig(void)
{
    if (g_custom) RestoreNormal();
}

/* SetSystemCursor takes ownership of (and later destroys) what it is given, so it gets copies. */
static void ShowSet(CursorSet *set)
{
    for (int i = 0; i < NROLES; i++) {
        if (!set->cur[i]) continue;
        HCURSOR c = (HCURSOR)CopyImage(set->cur[i], IMAGE_CURSOR, 0, 0, 0);
        if (c && !SetSystemCursor(c, ROLES[i].ocr)) DestroyCursor(c);
    }
}

/* Shows the cursor at size step q in strobe colour `colour`. With keep set (a strobe is running) our
   copies stay up even at normal size and colour, so the flashing does not go through the slower
   restore every other frame. The size in pixels is fixed when the step changes, so crossing to a
   monitor with other scaling mid-flick does not swap again. */
static void ApplyLook(double q, int colour, BOOL keep, POINT at)
{
    if (q == 1.0 && colour == 0 && !keep) { RestoreIfBig(); return; }
    if (g_custom && q == g_appliedQ && colour == g_appliedC) return;
    int px = (g_custom && q == g_appliedQ) ? g_appliedPx : (int)lround(NormalPx(DpiAt(at)) * q);
    ShowSet(GetSet(px, colour));
    g_custom = TRUE;
    g_appliedQ = q;
    g_appliedC = colour;
    g_appliedPx = px;
}

/* One frame of the flick effect: size from NextScale (when grow is on), look from the strobe clock
   (while `flash`). The first frame of a strobe is already a strobe colour (or the stripes), so the
   flick shows at once. Zebra stripes swap colours every strobe_ms and never show your own colour. */
static void ShowEffect(double scale, BOOL flash, double dtMs, POINT at)
{
    int colour = 0;
    if (flash && (g_cfg.zebra || g_cfg.ncolours)) {
        int step = (int)(g_strobeMs / g_cfg.strobeMs);
        colour = g_cfg.zebra ? LOOK_ZEBRA + step % 2 : (1 + step) % (g_cfg.ncolours + 1);
        g_strobeMs += dtMs;
    } else {
        flash = FALSE;
        g_strobeMs = 0;
    }
    ApplyLook(g_cfg.grow ? RoundScale(scale) : 1.0, colour, flash, at);
}

/* ---------------------------------------------------------------- the size rule */

/* Called every poll tick (~16 ms) while the cursor is visible and free to move.
 *   speed    how fast the pointer moved since the last tick, in screen pixels per second
 *   dtMs     milliseconds since the last tick
 *   current  the scale this returned last time (1.0 = normal size)
 * Returns the scale wanted now: 1.0 = your normal cursor, g_cfg.bigScale = full flick size.
 * The result is rounded to SCALE_STEP (0.5) steps before it is shown, so 3.0 -> 1.0 over
 * shrink_ms passes through 2.5, 2.0 and 1.5.
 * Settings from cursor-flick.ini: g_cfg.flickSpeed, g_cfg.bigScale, g_cfg.holdMs, g_cfg.shrinkMs. */
static double NextScale(double speed, double dtMs, double current)
{
    if (speed >= g_cfg.flickSpeed) {   /* flicking: full size now, and (re)start the hold */
        g_holdLeft = g_cfg.holdMs;
        return g_cfg.bigScale;
    }
    if (g_holdLeft > 0) {              /* slow or stopped: stay big until the hold runs out */
        g_holdLeft -= dtMs;
        return g_cfg.bigScale;
    }
    if (g_cfg.shrinkMs <= 0) return 1.0;
    double next = current - (g_cfg.bigScale - 1.0) * dtMs / g_cfg.shrinkMs;   /* even shrink over shrink_ms */
    return next > 1.0 ? next : 1.0;
}

/* ---------------------------------------------------------------- polling */

/* Raw mouse input to our hidden window, also while other programs are in front (INPUTSINK). It only
   wakes us from IDLE: on the first report it is switched off again, so a 1000 Hz mouse costs one
   message per burst of movement, not a thousand a second. */
static void RawInput(BOOL on)
{
    RAWINPUTDEVICE d = { 0x01, 0x02, on ? RIDEV_INPUTSINK : RIDEV_REMOVE, on ? g_wnd : NULL };
    if (!RegisterRawInputDevices(&d, 1, sizeof d)) Log("raw input %s failed: %lu", on ? "on" : "off", GetLastError());
}

static void SetMode(int m)
{
    if (m == g_mode) return;
    if (g_mode == MODE_IDLE) RawInput(FALSE);
    KillTimer(g_wnd, TIMER_POLL);
    g_mode = m;
    g_havePrev = FALSE;
    switch (m) {
    case MODE_IDLE:
        GetCursorPos(&g_idleP);
        RawInput(TRUE);
        SetTimer(g_wnd, TIMER_POLL, IDLE_POLL_MS, NULL);
        break;
    case MODE_ACTIVE: SetTimer(g_wnd, TIMER_POLL, POLL_MS, NULL); break;
    case MODE_GUARDED: SetTimer(g_wnd, TIMER_POLL, GUARD_POLL_MS, NULL); break;
    }
}

/* Measures each mouse movement (from start to a 100 ms stop). Its top speed is shown in Settings next
   to the flick speed slider; with log_flicks=1 every movement also gets a log line, so you can see why
   a flick did or did not count (off by default: the log would grow all day). */
static void TrackMove(POINT p, double speed, double dtMs)
{
    if (speed > 0 && !g_burst) {
        g_burst = TRUE;
        g_burstFrom = g_burstPrev;
        g_burstPeak = 0;
        g_burstMs = 0;
        g_burstHit = FALSE;
    }
    g_burstPrev = p;
    if (!g_burst) return;
    g_burstMs += dtMs;
    if (speed > g_burstPeak) g_burstPeak = speed;
    if (speed >= g_cfg.flickSpeed) g_burstHit = TRUE;
    if (g_stillMs < 100) return;
    g_burst = FALSE;
    /* Careful moves keep the readout, and so do moves that end in the Settings window: going back to
       the slider must not replace the flick you want to read. */
    RECT sw;
    BOOL toSettings = g_settingsWnd && GetWindowRect(g_settingsWnd, &sw) && PtInRect(&sw, p);
    if (g_burstPeak >= 1500 && !toSettings) { g_lastPeak = g_burstPeak; g_moveSeq++; }
    if (!g_cfg.logFlicks || g_burstPeak < 1000) return;   /* small careful moves: not interesting */
    MONITORINFO a = { sizeof a }, b = { sizeof b };
    GetMonitorInfoW(MonitorFromPoint(g_burstFrom, MONITOR_DEFAULTTONEAREST), &a);
    GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &b);
    double dx = p.x - g_burstFrom.x, dy = p.y - g_burstFrom.y;
    Log("move: %ld,%ld (monitor at %ld,%ld) -> %ld,%ld (monitor at %ld,%ld), %.0f px in %.0f ms, top speed %.0f px/s "
        "(flick_speed %.0f) -> %s", g_burstFrom.x, g_burstFrom.y, a.rcMonitor.left, a.rcMonitor.top, p.x, p.y,
        b.rcMonitor.left, b.rcMonitor.top, sqrt(dx * dx + dy * dy), g_burstMs - g_stillMs, g_burstPeak,
        g_cfg.flickSpeed, g_burstHit ? "FLICK" : "too slow");
}

static void Tick(void)
{
    if (g_demo || g_mode == MODE_OFF) return;
    POINT p;
    if (g_mode == MODE_IDLE) {   /* safety net: only wake if the pointer moved without mouse input */
        if (GetCursorPos(&p) && (p.x != g_idleP.x || p.y != g_idleP.y)) SetMode(MODE_ACTIVE);
        return;
    }
    int state = CursorState(&p);
    const char *why = state == CURSOR_LOCKED ? "cursor locked to a rectangle"
                    : ForegroundBlocks() ? (g_fgIgnored ? "app in ignore_apps in front" : "fullscreen window in front")
                    : NULL;
    if (why) {
        if (g_cfg.logFlicks && g_mode != MODE_GUARDED) {
            wchar_t cls[64] = L"";
            RECT r = { 0 };
            HWND f = GetForegroundWindow();
            if (f) { GetClassNameW(f, cls, 64); GetWindowRect(f, &r); }
            Log("guard on: %s (window in front: class %ls, %ld,%ld to %ld,%ld)", why, cls, r.left, r.top, r.right,
                r.bottom);
        }
        g_burst = FALSE;
        g_scale = 1.0;
        g_holdLeft = 0;
        g_strobeMs = 0;
        RestoreIfBig();
        SetMode(MODE_GUARDED);
        return;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_mode == MODE_GUARDED) {   /* the game/app let go of the cursor */
        if (g_cfg.logFlicks) Log("guard off");
        SetMode(MODE_ACTIVE);
    }
    if (!g_havePrev) { g_havePrev = TRUE; g_lastP = p; g_lastT = now; g_stillMs = 0; g_wasHidden = FALSE; return; }
    double dtMs = (double)(now.QuadPart - g_lastT.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
    if (dtMs < 1.0) return;
    double dx = p.x - g_lastP.x, dy = p.y - g_lastP.y;
    double speed = sqrt(dx * dx + dy * dy) * 1000.0 / dtMs;
    g_lastP = p;
    g_lastT = now;
    g_stillMs = (dx != 0 || dy != 0) ? 0 : g_stillMs + dtMs;
    if (state == CURSOR_HIDDEN) {
        /* Nothing to show, but no backing off either. A video player can hide the pointer for a tick
           or two just as a flick lands on the video, so the effect's clock keeps running (hold, then
           shrink) without swapping anything, and the effect is still there when it shows again.
           Once it is over and the pointer is still, sleep: raw input wakes us on the first movement,
           which is also when the video player shows the pointer again. */
        if (g_cfg.logFlicks && !g_wasHidden) Log("cursor hidden at %ld,%ld: no effect until it shows again", p.x, p.y);
        g_wasHidden = TRUE;
        g_burst = FALSE;
        g_scale = NextScale(0, dtMs, g_scale);
        if (g_scale <= 1.0 && g_holdLeft <= 0) { g_strobeMs = 0; RestoreIfBig(); }
        if (!g_custom && g_stillMs >= IDLE_AFTER_MS) SetMode(MODE_IDLE);
        return;
    }
    if (g_wasHidden) {
        /* It just reappeared. The jump from where it was while hidden does not count as speed: a game
           that hid it may have moved it anywhere. Measuring goes on from here. */
        g_wasHidden = FALSE;
        g_stillMs = 0;
        speed = 0;
        if (g_cfg.logFlicks) Log("cursor shows again at %ld,%ld", p.x, p.y);
    }
    /* Flashing lasts as long as the size rule's full size: the flick itself plus hold_ms. */
    BOOL flash = g_cfg.strobe && (speed >= g_cfg.flickSpeed || g_holdLeft > 0);
    g_scale = NextScale(speed, dtMs, g_scale);
    ShowEffect(g_scale, flash, dtMs, p);
    TrackMove(p, speed, dtMs);
    if (!g_custom && g_scale <= 1.0 && g_holdLeft <= 0 && g_stillMs >= IDLE_AFTER_MS) SetMode(MODE_IDLE);
}

/* Shows the full flick effect (size and/or strobe) for DEMO_MS, on its own timer. */
static void StartDemo(HWND w)
{
    g_demo = TRUE;
    g_demoLeft = DEMO_MS;
    g_demoT = NowMs();
    g_strobeMs = 0;
    SetTimer(w, TIMER_DEMO, POLL_MS, NULL);
}

static void DemoTick(HWND w)
{
    double now = NowMs(), dt = now - g_demoT;
    g_demoT = now;
    g_demoLeft -= dt;
    POINT p;
    GetCursorPos(&p);
    if (g_demoLeft > 0) { ShowEffect(g_cfg.bigScale, g_cfg.strobe, dt, p); return; }
    KillTimer(w, TIMER_DEMO);
    g_demo = FALSE;
    g_scale = 1.0;
    g_strobeMs = 0;
    RestoreIfBig();
    if (g_quitAfterDemo) DestroyWindow(w);
}

/* Settings or monitors changed: drop the loaded sizes and load them again. */
static void Reload(void)
{
    RestoreIfBig();
    g_scale = 1.0;
    g_holdLeft = 0;
    g_strobeMs = 0;
    ReadBaseSize();
    FlushSets();
    ClearStrobeFiles();   /* your cursors or the outline may have changed: made afresh by Preload */
    Preload();
}

/* ---------------------------------------------------------------- settings window */

static HICON AppIcon(BOOL small);
#include "settings_ui.c"

/* ---------------------------------------------------------------- tray + window */

/* The app icon at Windows' small (title bar, tray) or large (taskbar, Alt+Tab) size, from the exe's
   resources. Loaded once at the size this display wants: the .ico holds 16 to 256 px. */
static HICON AppIcon(BOOL small)
{
    static HICON ic[2];
    if (!ic[small]) {
        int px = GetSystemMetrics(small ? SM_CXSMICON : SM_CXICON);
        ic[small] = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, 0);
        if (!ic[small]) ic[small] = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    }
    return ic[small];
}

static void TrayAdd(HWND w)
{
    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = w;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = AppIcon(TRUE);
    wcscpy(g_nid.szTip, APP_NAME);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static void TrayMenu(HWND w)
{
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_enabled ? MF_CHECKED : 0), CMD_ENABLED, L"Enabled");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (g_cfg.grow ? MF_CHECKED : 0), CMD_GROW, L"Grow on flick");
    AppendMenuW(m, MF_STRING | (g_cfg.strobe ? MF_CHECKED : 0) | (g_cfg.ncolours ? 0 : MF_GRAYED), CMD_STROBE,
                g_cfg.zebra ? L"Strobe on flick (zebra stripes)" : L"Strobe on flick");
    AppendMenuW(m, MF_STRING, CMD_DEMO, L"Show the flick effect (2 s)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, CMD_SETTINGS, L"Settings...");
    AppendMenuW(m, MF_STRING, CMD_OPENINI, L"Open .ini file");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, CMD_QUIT, L"Quit");
    SetMenuDefaultItem(m, CMD_SETTINGS, FALSE);   /* bold: what a double-click on the icon does */
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(w);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, w, NULL);
    PostMessageW(w, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK WndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INPUT:
        if (g_mode == MODE_IDLE) SetMode(MODE_ACTIVE);
        break;   /* DefWindowProc frees the raw input data */
    case WM_TIMER:
        if (wp == TIMER_POLL) Tick();
        else if (wp == TIMER_DEMO) DemoTick(w);
        else if (wp == TIMER_RELOAD) {
            KillTimer(w, TIMER_RELOAD);
            Reload();
            SettingsRefresh();
        } else if (wp == TIMER_INI && IniChangedOutside()) {   /* edited in Notepad: apply it */
            Log("cursor-flick.ini changed: reloading it");
            LoadConfig();
            Reload();
            SettingsRefresh();
        }
        return 0;
    case WM_TRAY:
        if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) TrayMenu(w);
        else if (lp == WM_LBUTTONDBLCLK) SettingsOpen();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case CMD_ENABLED:
            g_enabled = !g_enabled;
            if (g_enabled) SetMode(MODE_ACTIVE);
            else { SetMode(MODE_OFF); g_scale = 1.0; g_holdLeft = 0; g_strobeMs = 0; RestoreIfBig(); }
            wcscpy(g_nid.szTip, g_enabled ? APP_NAME : APP_NAME L" (off)");
            if (g_nid.hWnd) Shell_NotifyIconW(NIM_MODIFY, &g_nid);
            SettingsRefresh();
            break;
        case CMD_GROW:
        case CMD_STROBE:
            if (LOWORD(wp) == CMD_GROW) SaveSwitch(L"grow", g_cfg.grow = !g_cfg.grow);
            else SaveSwitch(L"strobe", g_cfg.strobe = !g_cfg.strobe);
            Reload();   /* loads the sizes/colours the new combination needs */
            SettingsRefresh();
            break;
        case CMD_DEMO: if (!g_demo) StartDemo(w); break;
        case CMD_SETTINGS: SettingsOpen(); break;
        case CMD_OPENINI: ShellExecuteW(NULL, L"open", g_iniPath, NULL, NULL, SW_SHOWNORMAL); break;
        case CMD_QUIT: DestroyWindow(w); break;
        }
        return 0;
    case WM_SETTINGCHANGE:
        /* you picked another cursor size/colour in Settings; reload once things settle */
        if (wp == SPI_SETCURSORS) SetTimer(w, TIMER_RELOAD, 1000, NULL);
        return 0;
    case WM_DISPLAYCHANGE:
        /* games switching display modes send bursts of these: one reload, a second after the last */
        SetTimer(w, TIMER_RELOAD, 1000, NULL);
        return 0;
    case WM_ENDSESSION:
        if (wp) RestoreIfBig();
        return 0;
    case WM_DESTROY:
        if (U.wnd) { U.settingsOnly = FALSE; DestroyWindow(U.wnd); }
        SetMode(MODE_OFF);
        RestoreIfBig();
        if (g_nid.hWnd) Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    if (msg == g_msgTaskbarCreated && g_nid.hWnd) {   /* Explorer restarted: the tray icon is gone */
        Shell_NotifyIconW(NIM_ADD, &g_nid);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static LONG WINAPI CrashFilter(EXCEPTION_POINTERS *e)
{
    RestoreNormal();
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ---------------------------------------------------------------- self-test */

static BOOL CALLBACK LogMonitor(HMONITOR m, HDC dc, LPRECT r, LPARAM lp)
{
    UINT dpi = 96, y = 96;
    GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &dpi, &y);
    Log("monitor %ld,%ld %ldx%ld  dpi %u  normal cursor %d px", r->left, r->top, r->right - r->left,
        r->bottom - r->top, dpi, NormalPx(dpi));
    return TRUE;
}

static int SelfTest(void)
{
    LoadConfig();
    ReadBaseSize();
    Log("CursorBaseSize %d", g_baseSize);
    EnumDisplayMonitors(NULL, NULL, LogMonitor, 0);
    POINT p;
    CURSORINFO ci = { sizeof ci };
    GetCursorPos(&p);
    GetCursorInfo(&ci);
    Log("cursor at %ld,%ld showing=%d, current cursor image %d px", p.x, p.y, (int)(ci.flags & CURSOR_SHOWING),
        CursorPx(ci.hCursor));
    HWND f = GetForegroundWindow();
    Log("window in front: fullscreen=%d ignored=%d", f ? IsFullscreen(f) : -1, f ? AppIgnored(f) : -1);
    double t0 = NowMs();
    Preload();
    Log("preload took %.1f ms, %d sizes", NowMs() - t0, g_nsets);
    int px = (int)lround(NormalPx(DpiAt(p)) * RoundScale(g_cfg.bigScale));
    CursorSet *set = GetSet(px, 0);
    for (int i = 0; i < NROLES; i++) {
        HCURSOR c = set->cur[i] ? (HCURSOR)CopyImage(set->cur[i], IMAGE_CURSOR, 0, 0, 0) : NULL;
        Log("  %-11s master %d px, copy %d px", ROLES[i].name, CursorPx(set->cur[i]), CursorPx(c));
        if (c) DestroyCursor(c);
    }
    t0 = NowMs();
    ShowSet(set);
    Log("swap in %d px took %.2f ms", px, NowMs() - t0);
    HCURSOR arrow = (HCURSOR)LoadImageW(NULL, MAKEINTRESOURCEW(OCR_NORMAL), IMAGE_CURSOR, 0, 0, LR_SHARED);
    Log("system arrow now %d px, brightest colour %06lX", CursorPx(arrow), CursorPeak(arrow));
    for (int c = 1; c <= (g_cfg.zebra ? 2 : g_cfg.ncolours); c++) {
        CursorSet *tinted = GetSet(px, g_cfg.zebra ? LOOK_ZEBRA + c - 1 : c);
        t0 = NowMs();
        ShowSet(tinted);
        double ms = NowMs() - t0;
        arrow = (HCURSOR)LoadImageW(NULL, MAKEINTRESOURCEW(OCR_NORMAL), IMAGE_CURSOR, 0, 0, LR_SHARED);
        COLORREF want = g_cfg.zebra ? g_cfg.zebraColours[c - 1] : g_cfg.colours[c - 1];
        Log("%ls %d (wanted %06lX): swap took %.2f ms, system arrow %d px, brightest colour %06lX",
            g_cfg.zebra ? L"zebra phase" : L"strobe colour", c,
            (unsigned long)(GetRValue(want) << 16 | GetGValue(want) << 8 | GetBValue(want)), ms, CursorPx(arrow),
            CursorPeak(arrow));
        Sleep(150);
    }
    t0 = NowMs();
    ShowSet(GetSet((int)lround(NormalPx(DpiAt(p))), 0));
    Log("swap to normal-size copies took %.2f ms", NowMs() - t0);
    Sleep(300);
    t0 = NowMs();
    RestoreNormal();
    Log("restore took %.2f ms", NowMs() - t0);
    arrow = (HCURSOR)LoadImageW(NULL, MAKEINTRESOURCEW(OCR_NORMAL), IMAGE_CURSOR, 0, 0, LR_SHARED);
    Log("system arrow after restore %d px", CursorPx(arrow));
    FlushSets();
    return 0;
}

/* ---------------------------------------------------------------- main */

int WINAPI WinMain(HINSTANCE hi, HINSTANCE prev, LPSTR cmd, int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    QueryPerformanceFrequency(&g_freq);
    GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    wchar_t *slash = wcsrchr(g_dir, L'\\');
    if (slash) *slash = 0;
    swprintf(g_iniPath, MAX_PATH, L"%ls\\cursor-flick.ini", g_dir);
    swprintf(g_logPath, MAX_PATH, L"%ls\\cursor-flick.log", g_dir);

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    BOOL demo = FALSE, selftest = FALSE, reset = FALSE;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--base-color") && i + 1 < argc) {   /* FILL [OUTLINE] or reset; then quit */
            COLORREF c, o;
            if (!_wcsicmp(argv[i + 1], L"reset")) return ResetBaseColour() ? 0 : 1;
            int outline = i + 2 < argc && ParseHexColour(argv[i + 2], &o) ? (int)o : OUTLINE_AUTO;
            return ParseHexColour(argv[i + 1], &c) && ApplyBaseColour(c, outline) ? 0 : 1;
        }
        if (!wcscmp(argv[i], L"--recolor-file") && i + 4 < argc) {   /* SRC DST FILL OUTLINE|auto [FILL2 WIDTH]: test, quit */
            COLORREF c, o, c2;
            int outline = ParseHexColour(argv[i + 4], &o) ? (int)o : OUTLINE_AUTO;
            Shape sh;
            BOOL ok = ParseHexColour(argv[i + 3], &c);
            FillSpec fs = SolidFill(c);
            if (ok && i + 6 < argc && ParseHexColour(argv[i + 5], &c2)) {   /* zebra stripes */
                fs.b = c2;
                fs.width = _wtof(argv[i + 6]);
            }
            ok = ok && RecolourFile(argv[i + 1], argv[i + 2], &fs, outline, &sh);
            if (ok)
                Log("recolor-file %ls: outline is the %ls end, fill %02X%02X%02X, outline %02X%02X%02X%ls", argv[i + 1],
                    sh.brightOutline ? L"bright" : L"dark", GetRValue(sh.fill), GetGValue(sh.fill), GetBValue(sh.fill),
                    GetRValue(sh.outline), GetGValue(sh.outline), GetBValue(sh.outline), sh.flat ? L" (one colour)" : L"");
            return ok ? 0 : 1;
        }
        if (!wcscmp(argv[i], L"--selftest")) selftest = TRUE;
        else if (!wcscmp(argv[i], L"--reset")) reset = TRUE;
        else if (!wcscmp(argv[i], L"--demo")) demo = TRUE;
        else if (!wcscmp(argv[i], L"--settings")) {   /* just the Settings window (testing) */
            U.settingsOnly = TRUE;
            if (i + 1 < argc && _wtoi(argv[i + 1]) >= 48) U.forceDpi = (UINT)_wtoi(argv[++i]);
        }
    }

    /* Started again while running (from the Start menu, Explorer, ...): open the running one's
       Settings window instead, and leave its cursor and log alone. */
    if (!demo && !selftest && !reset && !U.settingsOnly) {
        CreateMutexW(NULL, TRUE, L"Local\\CursorFlick.SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND other = FindWindowW(L"CursorFlickWindow", NULL);
            if (other) {
                AllowSetForegroundWindow(ASFW_ANY);   /* so its window can come to the front */
                PostMessageW(other, WM_COMMAND, CMD_SETTINGS, 0);
            }
            return 0;
        }
    }

    FILE *f = _wfopen(g_logPath, L"w");
    if (f) fclose(f);
    RestoreNormal();   /* puts the cursor back if an earlier run was killed while it was big */
    SetUnhandledExceptionFilter(CrashFilter);
    if (selftest) return SelfTest();
    if (reset) return 0;   /* the normal cursors were just restored above */

    /* Windows 11 may slow the timers of a windowless background program ("efficiency mode"), which
       would make flicks register late. Polling only runs while the mouse moves, so opting out is cheap. */
    PROCESS_POWER_THROTTLING_STATE pt = { PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                          PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0 };
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof pt);

    Log("Cursor Flick %ls", APP_VERSION_W);
    BOOL firstRun = GetFileAttributesW(g_iniPath) == INVALID_FILE_ATTRIBUTES;
    LoadConfig();
    ReadBaseSize();
    Log("CursorBaseSize %d", g_baseSize);
    ClearStrobeFiles();   /* your pointer style may have changed while Cursor Flick was not running */
    Preload();

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.lpszClassName = L"CursorFlickWindow";
    RegisterClassW(&wc);
    /* A real (never shown) top-level window: message-only windows miss the settings/display broadcasts. */
    g_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, APP_NAME, WS_POPUP, 0, 0, 0, 0, NULL, NULL, hi, NULL);
    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    if (demo) {
        g_quitAfterDemo = TRUE;
        StartDemo(g_wnd);
    } else if (U.settingsOnly) {
        SettingsOpen();   /* no tray, no polling; closing the window quits */
        if (!U.wnd) return 1;
    } else {
        TrayAdd(g_wnd);
        SetMode(MODE_ACTIVE);
        SetTimer(g_wnd, TIMER_INI, 2000, NULL);
        /* first run: show Settings, as the tray icon often lands in the hidden icons */
        if (firstRun) { Log("first run: opening Settings"); SettingsOpen(); }
    }

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (SettingsPreTranslate(&m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
