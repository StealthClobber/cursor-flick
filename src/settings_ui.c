/* settings_ui.c: the Settings window (double-click the tray icon, or right-click > Settings).
 *
 * Included by cursor_flick.c, so it works directly on g_cfg and the helpers there. Every control is
 * drawn here, GDI+ for the smooth shapes and GDI for the text. That way it follows Windows' dark or
 * light mode and your accent colour with documented calls only: the undocumented dark-mode switches
 * would need LoadLibrary/GetProcAddress, which this program avoids on purpose (see the anti-cheat note).
 *
 * Changes apply at once and are written to cursor-flick.ini key by key, so your comments there stay.
 * Sliders save when you let go (keyboard and mouse wheel: 0.4 s after the last step). Nothing of this
 * window stays loaded once it is closed: GDI+ starts when it opens and shuts down when it closes.
 *
 * Keyboard: Tab / Shift+Tab move between controls, Space or Enter switches a toggle or presses a
 * button, the arrow keys, Page Up/Down, Home and End move a slider, Esc closes the window.
 */

#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <windowsx.h>

#define UI_W 540                 /* client width in DIPs (pixels at 100% scaling) */
#define UI_TIMER_LIVE 11         /* refreshes the "last fast move" readout */
#define UI_TIMER_COMMIT 12       /* saves keyboard/wheel slider changes after a pause */
#define UI_EDIT_ID 100

enum { UI_ENABLED, UI_BASE, UI_BASEOUT, UI_BASERESET, UI_FLICK, UI_HOLD, UI_GROW, UI_SCALE, UI_SHRINK, UI_STROBE,
       UI_ZEBRA, UI_COLOURS, UI_ZWIDTH, UI_SOUT, UI_SOUTRESET, UI_STROBEMS, UI_FULLSCREEN, UI_IGNORE, UI_AUTOSTART, UI_PREVIEW, UI_OPENINI, UI_CLOSE, UI_N };
enum { K_TOGGLE, K_SLIDER, K_COLOURS, K_EDIT, K_BUTTON, K_BASE, K_SOUT };

typedef struct { int kind; const wchar_t *label, *sub; } UiDef;
static const UiDef UI_DEFS[UI_N] = {
    [UI_ENABLED] = { K_TOGGLE, L"Cursor Flick", NULL },
    [UI_BASE] = { K_BASE, L"Cursor colour", NULL },
    [UI_BASEOUT] = { K_BASE, L"Outline", NULL },
    [UI_BASERESET] = { K_BUTTON, L"Reset", NULL },
    [UI_FLICK] = { K_SLIDER, L"Flick speed", NULL },
    [UI_HOLD] = { K_SLIDER, L"Hold", NULL },
    [UI_GROW] = { K_TOGGLE, L"Grow", L"The cursor gets bigger while you flick" },
    [UI_SCALE] = { K_SLIDER, L"Size", NULL },
    [UI_SHRINK] = { K_SLIDER, L"Shrink time", NULL },
    [UI_STROBE] = { K_TOGGLE, L"Strobe", L"The cursor flashes between colours while you flick" },
    [UI_ZEBRA] = { K_TOGGLE, L"Zebra stripes", L"Diagonal stripes that swap colours, instead of colours" },
    [UI_COLOURS] = { K_COLOURS, L"Colours", NULL },
    [UI_ZWIDTH] = { K_SLIDER, L"Stripe width", NULL },
    [UI_SOUT] = { K_SOUT, L"Outline", NULL },
    [UI_SOUTRESET] = { K_BUTTON, L"Match cursor", NULL },
    [UI_STROBEMS] = { K_SLIDER, L"Flash speed", NULL },
    [UI_FULLSCREEN] = { K_TOGGLE, L"Pause for fullscreen apps",
                        L"Leave the cursor alone while a game or video is fullscreen" },
    [UI_IGNORE] = { K_EDIT, L"Ignored apps", NULL },
    [UI_AUTOSTART] = { K_TOGGLE, L"Start with Windows", L"Run Cursor Flick when you sign in" },
    [UI_PREVIEW] = { K_BUTTON, L"Preview flick", NULL },
    [UI_OPENINI] = { K_BUTTON, L"Open .ini file", NULL },
    [UI_CLOSE] = { K_BUTTON, L"Close", NULL },
};

/* The slider ranges are what makes sense to pick by hand; the .ini accepts the wider ranges in
   LoadConfig, and a value outside a slider's range still shows (the thumb sits at the end). */
typedef struct { int item; double *val; double lo, hi, step; const wchar_t *key; BOOL reload; } UiSlider;
static const UiSlider UI_SLIDERS[] = {
    { UI_FLICK, &g_cfg.flickSpeed, 1000, 30000, 250, L"flick_speed", FALSE },
    { UI_HOLD, &g_cfg.holdMs, 0, 3000, 50, L"hold_ms", FALSE },
    { UI_SCALE, &g_cfg.bigScale, 1.5, 6, 0.5, L"big_scale", TRUE },   /* new sizes to preload */
    { UI_SHRINK, &g_cfg.shrinkMs, 0, 1000, 10, L"shrink_ms", FALSE },
    { UI_STROBEMS, &g_cfg.strobeMs, 15, 500, 5, L"strobe_ms", FALSE },
    { UI_ZWIDTH, &g_cfg.zebraWidth, 1, 8, 0.5, L"zebra_width", TRUE },   /* new stripe files */
};
#define UI_NSLIDERS ((int)(sizeof UI_SLIDERS / sizeof UI_SLIDERS[0]))

typedef struct {
    DWORD bg, card, border, divider, input, inputBorder, text, sub, dim, track, accent, onAccent, knob,
          hover, thumb;
} UiTheme;

static struct {
    HWND wnd, edit;
    UINT dpi;               /* the window's DPI (or the one forced for a test) */
    UINT forceDpi;          /* --settings <dpi>: lay out as if at this DPI (layout test) */
    BOOL settingsOnly;      /* --settings: no tray, quit when this window closes */
    BOOL dark, showFocus, autostart;
    BOOL baseChanged;       /* your cursor scheme is our recoloured copy (Reset can undo it) */
    UiTheme c;
    HFONT fTitle, fBody, fSmall, fHead;
    HBRUSH inputBrush;
    wchar_t face[LF_FACESIZE];
    RECT row[UI_N], ctl[UI_N];
    BOOL divider[UI_N];
    RECT card[8];
    int ncards;
    RECT head[8];
    const wchar_t *headText[8];
    int nheads;
    RECT note, colourHint, ignoreHint, baseHint;
    RECT swatch[MAX_COLOURS + 2];   /* [0] your own colour, [1..n] strobe colours, [n + 1] add;
                                       zebra: [0], [1] the stripe colours */
    int nswatch;
    int clientW, clientH;   /* the whole content */
    int viewH, scrollY;     /* the visible part, when the screen is too short for all of it */
    int hot, hotSwatch, pressed, drag, focus;
    unsigned dirty;         /* bit per item: slider moved by keyboard/wheel, not saved yet */
    unsigned long ownColour, outlineColour;   /* your cursor's fill and outline, 0xRRGGBB */
    unsigned shownSeq;
    ULONG_PTR gdip;
} U = { .hot = -1, .hotSwatch = -1, .pressed = -1, .drag = -1, .focus = -1 };

#define S(v) MulDiv((v), (int)U.dpi, 96)

static void UiCommitEdit(void);

/* ---------------------------------------------------------------- start with Windows */

static const wchar_t RUN_KEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static BOOL AutostartOn(void)
{
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"CursorFlick", RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}

/* The same value autostart.ps1 writes: this exe's path in quotes. */
static void SetAutostart(BOOL on)
{
    if (on) {
        wchar_t exe[MAX_PATH], v[MAX_PATH + 2];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        swprintf(v, MAX_PATH + 2, L"\"%ls\"", exe);
        RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, L"CursorFlick", REG_SZ, v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, L"CursorFlick");
    }
}

/* ---------------------------------------------------------------- look */

static COLORREF CR(DWORD rgb) { return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }
static DWORD RgbOf(COLORREF c) { return (DWORD)GetRValue(c) << 16 | (DWORD)GetGValue(c) << 8 | GetBValue(c); }

/* a, moved pct percent of the way to b */
static DWORD Mix(DWORD a, DWORD b, int pct)
{
    DWORD out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        int x = (int)((a >> sh) & 0xFF), y = (int)((b >> sh) & 0xFF);
        out |= (DWORD)(x + (y - x) * pct / 100) << sh;
    }
    return out;
}

/* Windows' app mode (dark or light) and accent colour, the shade Windows' own controls use. */
static void UiLoadTheme(void)
{
    DWORD light = 1, n = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &n);
    U.dark = light == 0;
    DWORD accent = U.dark ? 0x4CC2FF : 0x005FB8;
    BYTE pal[32];
    n = sizeof pal;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                     L"AccentPalette", RRF_RT_REG_BINARY, NULL, pal, &n) == ERROR_SUCCESS && n >= 32) {
        int i = U.dark ? 1 : 4;   /* the palette runs light 3, light 2, light 1, base, dark 1, ... */
        accent = (DWORD)pal[i * 4] << 16 | (DWORD)pal[i * 4 + 1] << 8 | pal[i * 4 + 2];
    }
    if (U.dark)
        U.c = (UiTheme){ .bg = 0x202020, .card = 0x2B2B2B, .border = 0x1D1D1D, .divider = 0x1D1D1D,
                         .input = 0x1F1F1F, .inputBorder = 0x3A3A3A, .text = 0xFFFFFF, .sub = 0xC5C5C5,
                         .dim = 0x6E6E6E, .track = 0x9A9A9A, .knob = 0xCECECE, .hover = 0x323232,
                         .thumb = 0x454545 };
    else
        U.c = (UiTheme){ .bg = 0xF3F3F3, .card = 0xFBFBFB, .border = 0xE5E5E5, .divider = 0xEAEAEA,
                         .input = 0xFFFFFF, .inputBorder = 0xD1D1D1, .text = 0x1A1A1A, .sub = 0x5D5D5D,
                         .dim = 0xA3A3A3, .track = 0x8A8A8A, .knob = 0x5D5D5D, .hover = 0xF5F5F5,
                         .thumb = 0xFFFFFF };
    U.c.accent = accent;
    int lum = (int)(((accent >> 16) & 0xFF) * 299 + ((accent >> 8) & 0xFF) * 587 + (accent & 0xFF) * 114) / 1000;
    U.c.onAccent = lum > 150 ? 0x000000 : 0xFFFFFF;
    if (U.inputBrush) DeleteObject(U.inputBrush);
    U.inputBrush = CreateSolidBrush(CR(U.c.input));
    if (U.wnd) {
        BOOL dark = U.dark;   /* the title bar follows too (DWMWA_USE_IMMERSIVE_DARK_MODE) */
        DwmSetWindowAttribute(U.wnd, 20, &dark, sizeof dark);
        SetWindowTheme(U.wnd, dark ? L"DarkMode_Explorer" : L"Explorer", NULL);   /* the scroll bar, if shown */
    }
}

static HFONT UiFont(int tenthPt, int weight)
{
    return CreateFontW(-MulDiv(tenthPt, (int)U.dpi, 720), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, U.face);
}

static void UiFonts(void)
{
    if (!U.face[0]) {   /* Windows 11's UI font, or Windows 10's */
        wcscpy(U.face, L"Segoe UI Variable Text");
        HDC dc = GetDC(NULL);
        HFONT f = UiFont(100, FW_NORMAL);
        HGDIOBJ o = SelectObject(dc, f);
        wchar_t got[LF_FACESIZE] = L"";
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, o);
        DeleteObject(f);
        ReleaseDC(NULL, dc);
        if (_wcsicmp(got, U.face)) wcscpy(U.face, L"Segoe UI");
    }
    HFONT *all[] = { &U.fTitle, &U.fBody, &U.fSmall, &U.fHead };
    for (int i = 0; i < 4; i++) if (*all[i]) DeleteObject(*all[i]);
    U.fTitle = UiFont(150, FW_SEMIBOLD);
    U.fBody = UiFont(105, FW_NORMAL);
    U.fSmall = UiFont(90, FW_NORMAL);
    U.fHead = UiFont(105, FW_SEMIBOLD);
    if (U.edit) SendMessageW(U.edit, WM_SETFONT, (WPARAM)U.fBody, TRUE);
}

/* The colour of your own arrow (its brightest pixel), shown as the first strobe colour. */
static unsigned long Rrggbb(COLORREF c) { return (unsigned long)GetRValue(c) << 16 | GetGValue(c) << 8 | GetBValue(c); }

/* The colours you picked, else those of your Windows pointer style (read from its arrow file). */
static void UiOwnColour(void)
{
    COLORREF f, o;
    BaseColours(&f, &o);
    U.ownColour = Rrggbb(f);
    U.outlineColour = Rrggbb(o);
}

/* ---------------------------------------------------------------- layout */

static int L_y, L_x0, L_x1, L_pad, L_cardTop;

static void LHead(const wchar_t *t)
{
    SetRect(&U.head[U.nheads], L_x0 + S(4), L_y, L_x1, L_y + S(28));
    U.headText[U.nheads++] = t;
    L_y += S(28);
}

static void LCard(void) { L_cardTop = L_y; }

static void LCardEnd(void)
{
    SetRect(&U.card[U.ncards++], L_x0, L_cardTop, L_x1, L_y);
    L_y += S(8);
}

static void LRow(int item, int h)
{
    SetRect(&U.row[item], L_x0, L_y, L_x1, L_y + S(h));
    U.divider[item] = L_y > L_cardTop;
    U.ctl[item] = U.row[item];
    L_y += S(h);
}

static void LToggle(int item, int h)
{
    LRow(item, h);
    RECT r = U.row[item];
    int cy = (r.top + r.bottom) / 2;
    SetRect(&U.ctl[item], r.right - L_pad - S(40), cy - S(10), r.right - L_pad, cy + S(10));
}

/* the slider's track runs between the label column and the value column; centre = track's y in row */
static void LSlider(int item, int h, int centre)
{
    LRow(item, h);
    RECT r = U.row[item];
    int cy = r.top + S(centre);
    SetRect(&U.ctl[item], r.left + L_pad + S(150), cy - S(11), r.right - L_pad - S(100), cy + S(11));
}

static void UiPlaceEdit(void)
{
    if (!U.edit) return;
    HDC dc = GetDC(U.edit);
    HGDIOBJ o = SelectObject(dc, U.fBody);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, o);
    ReleaseDC(U.edit, dc);
    RECT b = U.ctl[UI_IGNORE];
    int h = tm.tmHeight + S(2);
    SetWindowPos(U.edit, NULL, b.left + S(10), (b.top + b.bottom - h) / 2 - U.scrollY, b.right - b.left - S(20), h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ---------------------------------------------------------------- scrolling (only when it does not fit) */

static void UiUpdateScroll(void)
{
    if (!U.wnd) return;
    int maxY = U.clientH - U.viewH;
    if (U.scrollY > maxY) U.scrollY = maxY;
    if (U.scrollY < 0) U.scrollY = 0;
    SCROLLINFO si = { sizeof si, SIF_RANGE | SIF_PAGE | SIF_POS, 0, U.clientH - 1, (UINT)U.viewH, U.scrollY, 0 };
    SetScrollInfo(U.wnd, SB_VERT, &si, TRUE);   /* hides the bar when everything fits */
    UiPlaceEdit();
    InvalidateRect(U.wnd, NULL, FALSE);
}

static void UiScrollTo(int y)
{
    U.scrollY = y;
    UiUpdateScroll();
}

/* Tab moved the focus: make sure it can be seen. */
static void UiScrollIntoView(RECT r)
{
    if (r.top - S(12) < U.scrollY) UiScrollTo(r.top - S(12));
    else if (r.bottom + S(12) > U.scrollY + U.viewH) UiScrollTo(r.bottom + S(12) - U.viewH);
}

/* Window size for the content at this DPI on monitor mon: as tall as needed, or the monitor's work
   area plus a scroll bar when that is too short. */
static SIZE UiWindowSize(HMONITOR mon, UINT dpi, DWORD style)
{
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(mon, &mi);
    RECT r = { 0, 0, U.clientW, U.clientH };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    SIZE s = { r.right - r.left, r.bottom - r.top };
    int avail = mi.rcWork.bottom - mi.rcWork.top;
    if (s.cy > avail) {
        s.cy = avail;
        s.cx += GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
    }
    return s;
}

static void UiLayout(void)
{
    U.clientW = S(UI_W);
    L_x0 = S(20);
    L_x1 = U.clientW - S(20);
    L_pad = S(18);
    L_y = S(16);
    U.ncards = U.nheads = 0;

    LCard(); LToggle(UI_ENABLED, 66); LRow(UI_BASE, 68); LCardEnd();
    RECT bc = U.row[UI_BASE];
    int bcy = bc.top + S(25);
    SetRect(&U.ctl[UI_BASE], bc.left + L_pad + S(150), bcy - S(14), bc.left + L_pad + S(150) + S(28), bcy + S(14));
    SetRect(&U.ctl[UI_BASEOUT], U.ctl[UI_BASE].left + S(96), bcy - S(14), U.ctl[UI_BASE].left + S(96) + S(28), bcy + S(14));
    SetRect(&U.ctl[UI_BASERESET], bc.right - L_pad - S(96), bcy - S(15), bc.right - L_pad, bcy + S(15));
    SetRect(&U.baseHint, bc.left + L_pad, bc.top + S(44), bc.right - L_pad, bc.top + S(62));

    LHead(L"Flick");
    LCard(); LSlider(UI_FLICK, 62, 23); LSlider(UI_HOLD, 44, 22); LCardEnd();
    RECT f = U.row[UI_FLICK];
    SetRect(&U.note, f.left + L_pad, f.top + S(38), f.right - L_pad, f.top + S(56));

    LHead(L"Grow");
    LCard(); LToggle(UI_GROW, 58); LSlider(UI_SCALE, 44, 22); LSlider(UI_SHRINK, 44, 22); LCardEnd();

    LHead(L"Strobe");
    LCard(); LToggle(UI_STROBE, 58); LToggle(UI_ZEBRA, 58); LRow(UI_COLOURS, 68); LSlider(UI_ZWIDTH, 44, 22);
    LRow(UI_SOUT, 46); LSlider(UI_STROBEMS, 44, 22); LCardEnd();
    RECT so = U.row[UI_SOUT];
    int scy = (so.top + so.bottom) / 2;
    SetRect(&U.ctl[UI_SOUT], so.left + L_pad + S(150), scy - S(13), so.left + L_pad + S(150) + S(26), scy + S(13));
    SetRect(&U.ctl[UI_SOUTRESET], so.right - L_pad - S(120), scy - S(15), so.right - L_pad, scy + S(15));
    RECT c = U.row[UI_COLOURS];
    int d = S(26), x = c.left + L_pad + S(150), cy = c.top + S(25);
    U.nswatch = 0;
    if (g_cfg.zebra)   /* the two stripe colours, with room for the swap arrow between them */
        for (int i = 0; i < 2; i++, x += d + S(30)) SetRect(&U.swatch[U.nswatch++], x, cy - d / 2, x + d, cy + d / 2);
    else for (int i = 0; i <= g_cfg.ncolours + 1; i++) {
        if (i == g_cfg.ncolours + 1 && g_cfg.ncolours >= MAX_COLOURS) break;   /* full: no add button */
        SetRect(&U.swatch[U.nswatch++], x, cy - d / 2, x + d, cy + d / 2);
        x += d + (i == 0 ? S(30) : S(10));   /* room for the arrow after your own colour */
    }
    SetRect(&U.colourHint, c.left + L_pad, c.top + S(46), c.right - L_pad, c.top + S(64));

    LHead(L"General");
    LCard(); LToggle(UI_FULLSCREEN, 58); LRow(UI_IGNORE, 96); LToggle(UI_AUTOSTART, 58); LCardEnd();
    RECT g = U.row[UI_IGNORE];
    SetRect(&U.ctl[UI_IGNORE], g.left + L_pad, g.top + S(34), g.right - L_pad, g.top + S(66));
    SetRect(&U.ignoreHint, g.left + L_pad, g.top + S(70), g.right - L_pad, g.top + S(90));

    int y = L_y + S(4), h = S(32);
    SetRect(&U.ctl[UI_PREVIEW], L_x0, y, L_x0 + S(136), y + h);
    SetRect(&U.ctl[UI_CLOSE], L_x1 - S(96), y, L_x1, y + h);
    SetRect(&U.ctl[UI_OPENINI], L_x1 - S(96) - S(8) - S(128), y, L_x1 - S(104), y + h);
    U.clientH = y + h + S(20);
    UiPlaceEdit();
}

/* ---------------------------------------------------------------- state helpers */

static const UiSlider *UiSliderOf(int item)
{
    for (int i = 0; i < UI_NSLIDERS; i++)
        if (UI_SLIDERS[i].item == item) return &UI_SLIDERS[i];
    return NULL;
}

static BOOL UiDimmed(int item)
{
    if (item == UI_SCALE || item == UI_SHRINK) return !g_cfg.grow;
    if (item == UI_COLOURS || item == UI_STROBEMS || item == UI_SOUT || item == UI_ZEBRA) return !g_cfg.strobe;
    if (item == UI_ZWIDTH) return !g_cfg.strobe || !g_cfg.zebra;
    if (item == UI_SOUTRESET) return !g_cfg.strobe || g_cfg.strobeOutline < 0;
    if (item == UI_BASERESET) return !U.baseChanged;
    return FALSE;
}

static BOOL UiToggleOn(int item)
{
    switch (item) {
    case UI_ENABLED: return g_enabled;
    case UI_GROW: return g_cfg.grow;
    case UI_STROBE: return g_cfg.strobe;
    case UI_ZEBRA: return g_cfg.zebra;
    case UI_FULLSCREEN: return g_cfg.skipFullscreen;
    case UI_AUTOSTART: return U.autostart;
    }
    return FALSE;
}

static void UiThousands(double v, wchar_t *out, int n)
{
    long x = lround(v);
    if (x >= 1000000) swprintf(out, n, L"%ld,%03ld,%03ld", x / 1000000, x / 1000 % 1000, x % 1000);
    else if (x >= 1000) swprintf(out, n, L"%ld,%03ld", x / 1000, x % 1000);
    else swprintf(out, n, L"%ld", x);
}

static void UiValueText(int item, double v, wchar_t *b, int n)
{
    wchar_t t[32];
    switch (item) {
    case UI_FLICK: UiThousands(v, t, 32); swprintf(b, n, L"%ls px/s", t); break;
    case UI_SCALE: swprintf(b, n, L"%.1f\x00D7", v); break;
    case UI_SHRINK: if (v <= 0) wcscpy(b, L"Instant"); else swprintf(b, n, L"%.0f ms", v); break;
    case UI_ZWIDTH: swprintf(b, n, L"%g px", v); break;
    default: swprintf(b, n, L"%.0f ms", v); break;
    }
}

/* x position of value v on a slider's track */
static float UiSliderX(int item, double v)
{
    const UiSlider *s = UiSliderOf(item);
    RECT t = U.ctl[item];
    double f = (v - s->lo) / (s->hi - s->lo);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return (float)(t.left + f * (t.right - t.left));
}

/* ---------------------------------------------------------------- drawing */

static GpPath *UiRoundPath(float x, float y, float w, float h, float r)
{
    GpPath *p = NULL;
    GdipCreatePath(FillModeAlternate, &p);
    float d = r * 2;
    if (d > w) d = w;
    if (d > h) d = h;
    GdipAddPathArc(p, x, y, d, d, 180, 90);
    GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(p);
    return p;
}

static void UiFillRoundF(GpGraphics *g, float x, float y, float w, float h, float r, DWORD argb)
{
    GpSolidFill *b = NULL;
    GdipCreateSolidFill(argb, &b);
    GpPath *p = UiRoundPath(x, y, w, h, r);
    GdipFillPath(g, (GpBrush *)b, p);
    GdipDeletePath(p);
    GdipDeleteBrush((GpBrush *)b);
}

static void UiFillRound(GpGraphics *g, RECT r, int rad, DWORD rgb)
{
    UiFillRoundF(g, (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), (float)rad,
                 0xFF000000 | rgb);
}

static void UiStrokeRound(GpGraphics *g, RECT r, int rad, DWORD rgb, float w)
{
    GpPen *pen = NULL;
    GdipCreatePen1(0xFF000000 | rgb, w, UnitPixel, &pen);
    float h = w / 2;
    GpPath *p = UiRoundPath(r.left + h, r.top + h, r.right - r.left - w, r.bottom - r.top - w, (float)rad);
    GdipDrawPath(g, pen, p);
    GdipDeletePath(p);
    GdipDeletePen(pen);
}

static void UiDisc(GpGraphics *g, float cx, float cy, float rad, DWORD argb)
{
    GpSolidFill *b = NULL;
    GdipCreateSolidFill(argb, &b);
    GdipFillEllipse(g, (GpBrush *)b, cx - rad, cy - rad, rad * 2, rad * 2);
    GdipDeleteBrush((GpBrush *)b);
}

static void UiRing(GpGraphics *g, float cx, float cy, float rad, DWORD argb, float w)
{
    GpPen *pen = NULL;
    GdipCreatePen1(argb, w, UnitPixel, &pen);
    GdipDrawEllipse(g, pen, cx - rad, cy - rad, rad * 2, rad * 2);
    GdipDeletePen(pen);
}

static void UiText(HDC dc, HFONT f, DWORD rgb, RECT r, const wchar_t *s, UINT fmt)
{
    SelectObject(dc, f);
    SetTextColor(dc, CR(rgb));
    DrawTextW(dc, s, -1, &r, fmt | DT_NOPREFIX);
}

static RECT UiFocusRect(int i)
{
    RECT r = UI_DEFS[i].kind == K_TOGGLE ? U.row[i] : U.ctl[i];
    if (UI_DEFS[i].kind == K_TOGGLE) InflateRect(&r, -S(4), -S(4));
    else if (UI_DEFS[i].kind == K_SLIDER) InflateRect(&r, S(14), S(4));
    else InflateRect(&r, S(3), S(3));
    return r;
}

static void UiPaint(HDC dc, RECT client)
{
    HBRUSH bg = CreateSolidBrush(CR(U.c.bg));
    FillRect(dc, &client, bg);
    DeleteObject(bg);

    GpGraphics *g = NULL;
    GdipCreateFromHDC(dc, &g);
    GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
    GdipSetPixelOffsetMode(g, PixelOffsetModeHalf);

    for (int i = 0; i < U.ncards; i++) {
        UiFillRound(g, U.card[i], S(8), U.c.card);
        UiStrokeRound(g, U.card[i], S(8), U.c.border, 1);
    }
    for (int i = 0; i < UI_N; i++) {
        int k = UI_DEFS[i].kind;
        if (k == K_BUTTON) continue;
        if (U.divider[i]) {
            RECT r = U.row[i];
            UiFillRoundF(g, (float)r.left + 1, (float)r.top, (float)(r.right - r.left - 2), 1, 0, 0xFF000000 | U.c.divider);
        }
        if (k == K_TOGGLE && U.hot == i) {   /* the whole row is the button */
            RECT r = U.row[i];
            InflateRect(&r, -S(4), -S(4));
            UiFillRound(g, r, S(6), U.c.hover);
        }
    }

    /* toggles */
    for (int i = 0; i < UI_N; i++) {
        if (UI_DEFS[i].kind != K_TOGGLE) continue;
        RECT t = U.ctl[i];
        float h = (float)(t.bottom - t.top), cy = t.top + h / 2;
        BOOL hot = U.hot == i;
        if (UiToggleOn(i)) {
            UiFillRound(g, t, (int)(h / 2), hot ? Mix(U.c.accent, U.c.text, 10) : U.c.accent);
            UiDisc(g, t.right - h / 2, cy, (float)S(hot ? 7 : 6), 0xFF000000 | U.c.onAccent);
        } else {
            UiStrokeRound(g, t, (int)(h / 2), U.c.knob, (float)S(1));
            UiDisc(g, t.left + h / 2, cy, (float)S(hot ? 6 : 5), 0xFF000000 | U.c.knob);
        }
    }

    /* sliders */
    for (int s = 0; s < UI_NSLIDERS; s++) {
        int i = UI_SLIDERS[s].item;
        RECT t = U.ctl[i];
        BOOL dim = UiDimmed(i);
        float cy = (t.top + t.bottom) / 2.0f, x = UiSliderX(i, *UI_SLIDERS[s].val), th = (float)S(4);
        DWORD rail = dim ? Mix(U.c.card, U.c.dim, 50) : U.c.track, fill = dim ? U.c.dim : U.c.accent;
        UiFillRoundF(g, (float)t.left, cy - th / 2, (float)(t.right - t.left), th, th / 2, 0xFF000000 | rail);
        UiFillRoundF(g, (float)t.left, cy - th / 2, x - t.left, th, th / 2, 0xFF000000 | fill);
        if (i == UI_FLICK && g_lastPeak > 0) {   /* where your last fast move lands on the scale */
            float m = UiSliderX(i, g_lastPeak);
            UiFillRoundF(g, m - S(1), cy - S(9), (float)S(2), (float)S(18), (float)S(1), 0xFF000000 | U.c.sub);
        }
        BOOL hot = U.hot == i || U.drag == i;
        UiDisc(g, x, cy, (float)S(10), 0xFF000000 | U.c.thumb);
        UiRing(g, x, cy, (float)S(10) - 0.5f, 0xFF000000 | U.c.border, 1);
        UiDisc(g, x, cy, (float)S(U.drag == i ? 5 : hot ? 7 : 6), 0xFF000000 | fill);
    }

    /* strobe colours */
    BOOL cdim = UiDimmed(UI_COLOURS);
    DWORD alpha = cdim ? 0x60000000 : 0xFF000000;
    for (int s = 0; s < U.nswatch; s++) {
        RECT r = U.swatch[s];
        float rad = (r.right - r.left) / 2.0f, cx = r.left + rad, cy = r.top + rad;
        BOOL add = !g_cfg.zebra && s == g_cfg.ncolours + 1, hot = U.hotSwatch == s && U.hot == UI_COLOURS;
        if (add) {
            UiRing(g, cx, cy, rad - 1, alpha | (hot ? U.c.text : U.c.sub), (float)S(1));
            UiFillRoundF(g, cx - S(6), cy - S(1), (float)S(12), (float)S(2), 1, alpha | U.c.sub);
            UiFillRoundF(g, cx - S(1), cy - S(6), (float)S(2), (float)S(12), 1, alpha | U.c.sub);
            continue;
        }
        DWORD rgb = g_cfg.zebra ? RgbOf(g_cfg.zebraColours[s]) : s == 0 ? U.ownColour : RgbOf(g_cfg.colours[s - 1]);
        DWORD ring = (s == 0 && !g_cfg.zebra) || g_cfg.strobeOutline < 0 ? U.outlineColour
                                                                         : RgbOf((COLORREF)g_cfg.strobeOutline);
        UiDisc(g, cx, cy, rad, alpha | ring);              /* the outline as a ring around the fill */
        UiDisc(g, cx, cy, rad - S(4), alpha | rgb);
        if (hot) UiRing(g, cx, cy, rad + S(2), 0xFF000000 | U.c.text, (float)S(2));
        else UiRing(g, cx, cy, rad - 0.5f, alpha | U.c.inputBorder, 1);
    }

    /* the strobe outline */
    {
        RECT r = U.ctl[UI_SOUT];
        float rad = (r.right - r.left) / 2.0f, cx = r.left + rad, cy = r.top + rad;
        DWORD a2 = UiDimmed(UI_SOUT) ? 0x60000000 : 0xFF000000;
        UiDisc(g, cx, cy, rad, a2 | (g_cfg.strobeOutline < 0 ? U.outlineColour : RgbOf((COLORREF)g_cfg.strobeOutline)));
        if (U.hot == UI_SOUT) UiRing(g, cx, cy, rad + S(2), 0xFF000000 | U.c.text, (float)S(2));
        else UiRing(g, cx, cy, rad - 0.5f, a2 | U.c.inputBorder, 1);
    }

    /* ignored apps box */
    RECT box = U.ctl[UI_IGNORE];
    BOOL editFocus = U.edit && GetFocus() == U.edit;
    UiFillRound(g, box, S(4), U.c.input);
    UiStrokeRound(g, box, S(4), U.hot == UI_IGNORE && !editFocus ? U.c.sub : U.c.inputBorder, 1);
    if (editFocus)
        UiFillRoundF(g, (float)box.left + S(1), (float)box.bottom - S(2), (float)(box.right - box.left - S(2)),
                     (float)S(2), (float)S(1), 0xFF000000 | U.c.accent);

    /* your everyday cursor colours: fill and outline */
    for (int i = UI_BASE; i <= UI_BASEOUT; i++) {
        RECT r = U.ctl[i];
        float rad = (r.right - r.left) / 2.0f, cx = r.left + rad, cy = r.top + rad;
        UiDisc(g, cx, cy, rad, 0xFF000000 | (i == UI_BASE ? U.ownColour : U.outlineColour));
        if (U.hot == i) UiRing(g, cx, cy, rad + S(2), 0xFF000000 | U.c.text, (float)S(2));
        else UiRing(g, cx, cy, rad - 0.5f, 0xFF000000 | U.c.inputBorder, 1);
    }

    /* buttons */
    for (int i = 0; i < UI_N; i++) {
        if (UI_DEFS[i].kind != K_BUTTON) continue;
        BOOL primary = i == UI_PREVIEW, hot = U.hot == i, down = U.pressed == i && hot;
        DWORD fill = primary ? (down ? Mix(U.c.accent, U.c.bg, 25) : hot ? Mix(U.c.accent, U.c.text, 10) : U.c.accent)
                             : (down ? U.c.bg : hot ? U.c.hover : U.c.card);
        UiFillRound(g, U.ctl[i], S(4), fill);
        if (!primary) UiStrokeRound(g, U.ctl[i], S(4), U.c.inputBorder, 1);
    }

    if (U.showFocus && U.focus >= 0 && U.focus != UI_IGNORE && GetFocus() == U.wnd)
        UiStrokeRound(g, UiFocusRect(U.focus), S(6), U.c.text, (float)S(2));
    GdipDeleteGraphics(g);

    /* text */
    SetBkMode(dc, TRANSPARENT);
    const UINT one = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
    for (int i = 0; i < U.nheads; i++) UiText(dc, U.fHead, U.c.text, U.head[i], U.headText[i], one);
    wchar_t b[160], v[48];
    for (int i = 0; i < UI_N; i++) {
        const UiDef *d = &UI_DEFS[i];
        RECT r = U.row[i];
        DWORD col = UiDimmed(i) ? U.c.dim : U.c.text;
        if (d->kind == K_TOGGLE) {
            BOOL title = i == UI_ENABLED;
            RECT a = { r.left + L_pad, r.top + S(title ? 12 : 11), U.ctl[i].left - S(12), r.top + S(title ? 40 : 33) };
            RECT s2 = { a.left, a.bottom, a.right, a.bottom + S(20) };
            UiText(dc, title ? U.fTitle : U.fBody, col, a, d->label, one);
            const wchar_t *sub = title ? (g_enabled ? L"On: flicks make your cursor easy to spot"
                                                    : L"Off: your cursor is left alone") : d->sub;
            if (sub) UiText(dc, U.fSmall, U.c.sub, s2, sub, one);
        } else if (d->kind == K_SLIDER) {
            RECT t = U.ctl[i];
            RECT a = { r.left + L_pad, t.top - S(2), t.left - S(12), t.bottom + S(2) };
            UiText(dc, U.fBody, col, a, d->label, one);
            UiValueText(i, *UiSliderOf(i)->val, v, 48);
            RECT vr = { t.right + S(14), a.top, r.right - L_pad, a.bottom };
            UiText(dc, U.fBody, UiDimmed(i) ? U.c.dim : U.c.sub, vr, v, one | DT_RIGHT);
        } else if (d->kind == K_COLOURS) {
            RECT a = { r.left + L_pad, U.swatch[0].top, U.swatch[0].left - S(12), U.swatch[0].bottom };
            UiText(dc, U.fBody, col, a, g_cfg.zebra ? L"Stripes" : d->label, one);
            if (U.nswatch > 1) {
                RECT arrow = { U.swatch[0].right, U.swatch[0].top, U.swatch[1].left, U.swatch[0].bottom };
                UiText(dc, U.fBody, col, arrow, g_cfg.zebra ? L"\x2194" : L"\x2192", one | DT_CENTER);
            }
            UiText(dc, U.fSmall, UiDimmed(i) ? U.c.dim : U.c.sub, U.colourHint,
                   g_cfg.zebra ? L"They swap colours at the flash speed. Click to change."
                               : L"Your colour first, then these. Click to change, right-click to remove.", one);
        } else if (d->kind == K_SOUT) {
            RECT a = { r.left + L_pad, U.ctl[i].top, U.ctl[i].left - S(12), U.ctl[i].bottom };
            UiText(dc, U.fBody, col, a, d->label, one);
            RECT cap = { U.ctl[i].right + S(10), U.ctl[i].top, U.ctl[UI_SOUTRESET].left - S(8), U.ctl[i].bottom };
            UiText(dc, U.fSmall, UiDimmed(i) ? U.c.dim : U.c.sub, cap,
                   g_cfg.strobeOutline < 0 ? L"Same as your cursor" : L"While it flashes", one);
        } else if (d->kind == K_EDIT) {
            RECT a = { r.left + L_pad, r.top + S(10), r.right - L_pad, r.top + S(32) };
            UiText(dc, U.fBody, col, a, d->label, one);
            UiText(dc, U.fSmall, U.c.sub, U.ignoreHint,
                   L"Exe names, comma-separated. Nothing changes while one of them is in front.", one);
        } else if (d->kind == K_BUTTON) {
            UiText(dc, U.fBody, i == UI_PREVIEW ? U.c.onAccent : UiDimmed(i) ? U.c.dim : U.c.text, U.ctl[i], d->label,
                   one | DT_CENTER);
        } else if (d->kind == K_BASE) {
            RECT cap = { U.ctl[i].right + S(8), U.ctl[i].top, U.ctl[i].right + S(64), U.ctl[i].bottom };
            UiText(dc, U.fSmall, U.c.sub, cap, i == UI_BASE ? L"Fill" : L"Outline", one);
            if (i == UI_BASE) {
                RECT a = { U.row[i].left + L_pad, U.ctl[i].top, U.ctl[i].left - S(12), U.ctl[i].bottom };
                UiText(dc, U.fBody, col, a, d->label, one);
                UiText(dc, U.fSmall, U.c.sub, U.baseHint,
                       U.baseChanged ? L"Set in Windows itself, so it stays when Cursor Flick is closed."
                                     : L"Click a circle to pick a colour. It stays even when Cursor Flick is closed.",
                       one);
            }
        }
    }
    if (g_lastPeak > 0) {
        UiThousands(g_lastPeak, v, 48);
        swprintf(b, 160, L"Last fast move: %ls px/s, %ls (the mark on the slider)", v,
                 g_lastPeak >= g_cfg.flickSpeed ? L"counts as a flick" : L"below the flick speed");
    } else {
        wcscpy(b, L"Flick the mouse to see its speed here, then set the slider just below it");
    }
    UiText(dc, U.fSmall, U.c.sub, U.note, b, one);
}

/* ---------------------------------------------------------------- actions */

static void UiInvalidate(void) { if (U.wnd) InvalidateRect(U.wnd, NULL, FALSE); }

static void UiSetSlider(int item, double v)
{
    const UiSlider *s = UiSliderOf(item);
    v = s->lo + floor((v - s->lo) / s->step + 0.5) * s->step;
    if (v < s->lo) v = s->lo;
    if (v > s->hi) v = s->hi;
    if (v == *s->val) return;
    *s->val = v;   /* live at once; saved on release */
    U.dirty |= 1u << item;
    UiInvalidate();
}

static void UiCommit(void)
{
    if (!U.dirty) return;
    BOOL reload = FALSE;
    for (int i = 0; i < UI_NSLIDERS; i++)
        if (U.dirty & (1u << UI_SLIDERS[i].item)) {
            IniWriteNum(UI_SLIDERS[i].key, *UI_SLIDERS[i].val);
            reload |= UI_SLIDERS[i].reload;
        }
    U.dirty = 0;
    if (U.wnd) KillTimer(U.wnd, UI_TIMER_COMMIT);
    if (reload) Reload();
}

static void UiDragTo(int x)
{
    const UiSlider *s = UiSliderOf(U.drag);
    RECT t = U.ctl[U.drag];
    UiSetSlider(U.drag, s->lo + (double)(x - t.left) / (t.right - t.left) * (s->hi - s->lo));
}

static void UiSaveColours(void)
{
    wchar_t buf[MAX_COLOURS * 8 + 8] = L"";
    for (int i = 0; i < g_cfg.ncolours; i++) {
        wchar_t one[16];
        swprintf(one, 16, L"%ls%06lX", i ? L", " : L"", (unsigned long)RgbOf(g_cfg.colours[i]));
        wcscat(buf, one);
    }
    IniWrite(L"strobe_colors", buf);
}

/* i < ncolours: change that colour; i == ncolours: add one */
/* Colour dialogs open centred on the Settings window (on its own they open in a corner of it, or of
   another monitor), with the title saying what is being picked. */
static const wchar_t *g_pickTitle;
static UINT_PTR CALLBACK UiPickHook(HWND d, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)wp; (void)lp;
    if (msg == WM_INITDIALOG) {
        RECT o, r;
        GetWindowRect(U.wnd, &o);
        GetWindowRect(d, &r);
        int w = r.right - r.left, h = r.bottom - r.top;
        int x = (o.left + o.right - w) / 2, y = (o.top + o.bottom - h) / 2;
        MONITORINFO mi = { sizeof mi };
        if (GetMonitorInfoW(MonitorFromWindow(U.wnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            RECT wa = mi.rcWork;
            if (x + w > wa.right) x = wa.right - w;
            if (y + h > wa.bottom) y = wa.bottom - h;
            if (x < wa.left) x = wa.left;
            if (y < wa.top) y = wa.top;
        }
        SetWindowPos(d, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (g_pickTitle) SetWindowTextW(d, g_pickTitle);
    }
    return 0;   /* let the dialog handle every message */
}

static void UiPickColour(int i)
{
    static COLORREF custom[16];
    UiCommit();
    for (int k = 0; k < g_cfg.ncolours && k < 16; k++) custom[k] = g_cfg.colours[k];
    CHOOSECOLORW cc = { sizeof cc };
    cc.hwndOwner = U.wnd;
    cc.lpCustColors = custom;
    cc.rgbResult = i < g_cfg.ncolours ? g_cfg.colours[i] : RGB(0xFF, 0x00, 0xFF);
    cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR | CC_ENABLEHOOK;
    cc.lpfnHook = UiPickHook;
    g_pickTitle = L"Strobe colour";
    if (!ChooseColorW(&cc)) return;
    if (i < g_cfg.ncolours) g_cfg.colours[i] = cc.rgbResult;
    else if (g_cfg.ncolours < MAX_COLOURS) g_cfg.colours[g_cfg.ncolours++] = cc.rgbResult;
    UiSaveColours();
    Reload();
    UiLayout();
    UiInvalidate();
}

static void SettingsRefresh(void);

/* Your everyday cursor colours (outline FALSE: the fill): recolours your cursor scheme in Windows
   (base_colour.c). Picking one keeps the other as it is. */
static void UiPickBase(BOOL outline)
{
    static COLORREF custom[16];
    UiCommit();
    unsigned long now = outline ? U.outlineColour : U.ownColour;
    CHOOSECOLORW cc = { sizeof cc };
    cc.hwndOwner = U.wnd;
    cc.lpCustColors = custom;
    cc.rgbResult = RGB((now >> 16) & 0xFF, (now >> 8) & 0xFF, now & 0xFF);
    cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR | CC_ENABLEHOOK;
    cc.lpfnHook = UiPickHook;
    g_pickTitle = outline ? L"Cursor outline colour" : L"Cursor fill colour";
    if (!ChooseColorW(&cc)) return;
    HCURSOR old = SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_WAIT));
    COLORREF fill = RGB((U.ownColour >> 16) & 0xFF, (U.ownColour >> 8) & 0xFF, U.ownColour & 0xFF);
    int keep = ChosenOutline();   /* the outline you picked earlier, or your Windows style's */
    BOOL ok = outline ? ApplyBaseColour(fill, (int)cc.rgbResult) : ApplyBaseColour(cc.rgbResult, keep);
    SetCursor(old);
    if (!ok)
        MessageBoxW(U.wnd, L"Your cursor files could not be recoloured (see cursor-flick.log). Pick a pointer style "
                    L"in Windows Settings > Accessibility > Mouse pointer and touch, then try again.",
                    APP_NAME, MB_OK | MB_ICONWARNING);
    Reload();
    SettingsRefresh();
}

/* Stripe colour k (0 or 1) of the zebra stripes. */
static void UiPickZebra(int k)
{
    static COLORREF custom[16];
    UiCommit();
    custom[0] = g_cfg.zebraColours[0];
    custom[1] = g_cfg.zebraColours[1];
    CHOOSECOLORW cc = { sizeof cc };
    cc.hwndOwner = U.wnd;
    cc.lpCustColors = custom;
    cc.rgbResult = g_cfg.zebraColours[k];
    cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR | CC_ENABLEHOOK;
    cc.lpfnHook = UiPickHook;
    g_pickTitle = L"Stripe colour";
    if (!ChooseColorW(&cc)) return;
    g_cfg.zebraColours[k] = cc.rgbResult;
    wchar_t buf[24];
    swprintf(buf, 24, L"%06lX, %06lX", (unsigned long)RgbOf(g_cfg.zebraColours[0]),
             (unsigned long)RgbOf(g_cfg.zebraColours[1]));
    IniWrite(L"zebra_colors", buf);
    Reload();
    UiInvalidate();
}

/* The outline colour while it flashes (one for all strobe colours). */
static void UiPickStrobeOutline(void)
{
    static COLORREF custom[16];
    UiCommit();
    unsigned long now = g_cfg.strobeOutline < 0 ? U.outlineColour : RgbOf((COLORREF)g_cfg.strobeOutline);
    CHOOSECOLORW cc = { sizeof cc };
    cc.hwndOwner = U.wnd;
    cc.lpCustColors = custom;
    cc.rgbResult = RGB((now >> 16) & 0xFF, (now >> 8) & 0xFF, now & 0xFF);
    cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR | CC_ENABLEHOOK;
    cc.lpfnHook = UiPickHook;
    g_pickTitle = L"Strobe outline colour";
    if (!ChooseColorW(&cc)) return;
    wchar_t hex[8];
    swprintf(hex, 8, L"%06lX", (unsigned long)RgbOf(cc.rgbResult));
    g_cfg.strobeOutline = (int)cc.rgbResult;
    IniWrite(L"strobe_outline", hex);
    Reload();
    UiInvalidate();
}

static void UiResetBase(void)
{
    if (!ResetBaseColour())
        MessageBoxW(U.wnd, L"The original cursor paths were not found in cursor-flick.ini. Pick a pointer style "
                    L"in Windows Settings > Accessibility > Mouse pointer and touch to get Windows' cursors back.",
                    APP_NAME, MB_OK | MB_ICONWARNING);
    Reload();
    SettingsRefresh();
}

static void UiRemoveColour(int i)
{
    if (g_cfg.ncolours <= 1 || i >= g_cfg.ncolours) return;   /* the strobe needs one colour */
    for (int k = i; k < g_cfg.ncolours - 1; k++) g_cfg.colours[k] = g_cfg.colours[k + 1];
    g_cfg.ncolours--;
    UiSaveColours();
    Reload();
    UiLayout();
    UiInvalidate();
}

static void UiToggle(int i)
{
    switch (i) {
    case UI_ENABLED: SendMessageW(g_wnd, WM_COMMAND, CMD_ENABLED, 0); break;
    case UI_GROW: SendMessageW(g_wnd, WM_COMMAND, CMD_GROW, 0); break;
    case UI_STROBE: if (g_cfg.ncolours) SendMessageW(g_wnd, WM_COMMAND, CMD_STROBE, 0); break;
    case UI_ZEBRA:   /* the Colours row shows the stripe colours instead */
        SaveSwitch(L"zebra", g_cfg.zebra = !g_cfg.zebra);
        Reload();
        UiLayout();
        break;
    case UI_FULLSCREEN:
        g_cfg.skipFullscreen = !g_cfg.skipFullscreen;
        SaveSwitch(L"skip_fullscreen", g_cfg.skipFullscreen);
        g_fgWnd = NULL;
        break;
    case UI_AUTOSTART:
        SetAutostart(!U.autostart);
        U.autostart = AutostartOn();
        break;
    }
    UiInvalidate();
}

static void UiButton(int i)
{
    switch (i) {
    case UI_BASERESET: UiResetBase(); break;
    case UI_SOUTRESET:   /* back to your cursor's outline */
        g_cfg.strobeOutline = -1;
        IniWrite(L"strobe_outline", L"");
        Reload();
        UiInvalidate();
        break;
    case UI_PREVIEW: SendMessageW(g_wnd, WM_COMMAND, CMD_DEMO, 0); break;
    case UI_OPENINI:
        UiCommit();
        UiCommitEdit();
        ShellExecuteW(NULL, L"open", g_iniPath, NULL, NULL, SW_SHOWNORMAL);
        break;
    case UI_CLOSE: PostMessageW(U.wnd, WM_CLOSE, 0, 0); break;
    }
}

static void UiCommitEdit(void)
{
    if (!U.edit) return;
    wchar_t buf[1024];
    GetWindowTextW(U.edit, buf, 1024);
    if (!wcscmp(buf, g_cfg.ignoreApps)) return;
    wcscpy(g_cfg.ignoreApps, buf);
    IniWrite(L"ignore_apps", buf);
    g_fgWnd = NULL;   /* re-check the window in front against the new list */
}

static BOOL UiFocusable(int i) { return i != UI_COLOURS && !UiDimmed(i); }

static void UiMoveFocus(int dir)
{
    int i = U.focus < 0 ? (dir > 0 ? -1 : UI_N) : U.focus;
    for (int n = 0; n < UI_N; n++) {
        i = ((i + dir) % UI_N + UI_N) % UI_N;
        if (UiFocusable(i)) break;
    }
    U.focus = i;
    U.showFocus = TRUE;
    SetFocus(i == UI_IGNORE ? U.edit : U.wnd);
    UiScrollIntoView(UiFocusRect(i));
    UiInvalidate();
}

static int UiHit(POINT pt, int *sw)
{
    *sw = -1;
    for (int i = 0; i < UI_N; i++) {
        if (UiDimmed(i)) continue;
        RECT r = U.ctl[i];
        switch (UI_DEFS[i].kind) {
        case K_TOGGLE: r = U.row[i]; break;
        case K_SLIDER: InflateRect(&r, S(12), S(6)); break;
        case K_BASE: case K_SOUT: InflateRect(&r, S(4), S(4)); break;
        case K_COLOURS:
            for (int s = 0; s < U.nswatch; s++)   /* 0 = your colour: opens the cursor colour picker */
                if (PtInRect(&U.swatch[s], pt)) { *sw = s; return i; }
            continue;
        }
        if (PtInRect(&r, pt)) return i;
    }
    return -1;
}

/* ---------------------------------------------------------------- window */

static LRESULT CALLBACK UiProc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        U.wnd = g_settingsWnd = w;
        UiLoadTheme();   /* again, now that the title bar exists */
        SendMessageW(w, WM_SETICON, ICON_BIG, (LPARAM)AppIcon(FALSE));     /* taskbar, Alt+Tab */
        SendMessageW(w, WM_SETICON, ICON_SMALL, (LPARAM)AppIcon(TRUE));    /* title bar */
        U.edit = CreateWindowExW(0, L"EDIT", g_cfg.ignoreApps, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10,
                                 w, (HMENU)(INT_PTR)UI_EDIT_ID, GetModuleHandleW(NULL), NULL);
        SendMessageW(U.edit, WM_SETFONT, (WPARAM)U.fBody, FALSE);
        SendMessageW(U.edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"e.g. helldivers2.exe, photoshop.exe");
        SendMessageW(U.edit, EM_SETLIMITTEXT, 1023, 0);
        UiPlaceEdit();
        U.shownSeq = g_moveSeq;
        SetTimer(w, UI_TIMER_LIVE, 150, NULL);
        return 0;
    }
    case WM_PAINT: {   /* the whole content is drawn off-screen, the visible slice copied in */
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT view, all;
        GetClientRect(w, &view);
        SetRect(&all, 0, 0, view.right, max(U.clientH, U.scrollY + view.bottom));
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, all.right, all.bottom);
        HGDIOBJ old = SelectObject(mem, bm);
        UiPaint(mem, all);
        BitBlt(dc, 0, 0, view.right, view.bottom, mem, 0, U.scrollY, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bm);
        DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
        if ((HWND)lp == U.edit) {
            SetTextColor((HDC)wp, CR(U.c.text));
            SetBkColor((HDC)wp, CR(U.c.input));
            return (LRESULT)U.inputBrush;
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == UI_EDIT_ID) {
            if (HIWORD(wp) == EN_KILLFOCUS) { UiCommitEdit(); UiInvalidate(); }
            else if (HIWORD(wp) == EN_SETFOCUS) { U.focus = UI_IGNORE; UiInvalidate(); }
        }
        return 0;
    case WM_TIMER:
        if (wp == UI_TIMER_LIVE && U.shownSeq != g_moveSeq) { U.shownSeq = g_moveSeq; UiInvalidate(); }
        else if (wp == UI_TIMER_COMMIT) UiCommit();
        return 0;
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) + U.scrollY };
        if (U.drag >= 0) { UiDragTo(pt.x); return 0; }
        int sw, h = UiHit(pt, &sw);
        if (h != U.hot || sw != U.hotSwatch) { U.hot = h; U.hotSwatch = sw; UiInvalidate(); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, w, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (U.hot >= 0 && U.drag < 0 && U.pressed < 0) { U.hot = U.hotSwatch = -1; UiInvalidate(); }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) + U.scrollY };
        int sw, h = UiHit(pt, &sw);
        U.showFocus = FALSE;
        if (h != UI_IGNORE) SetFocus(w);   /* leaving the text box saves it */
        if (h < 0) { UiInvalidate(); return 0; }
        if (UiFocusable(h)) U.focus = h;
        switch (UI_DEFS[h].kind) {
        case K_TOGGLE: UiToggle(h); break;
        case K_SLIDER: U.drag = h; SetCapture(w); UiDragTo(pt.x); break;
        case K_BUTTON: U.pressed = h; SetCapture(w); break;
        case K_EDIT: SetFocus(U.edit); break;
        case K_BASE: UiPickBase(h == UI_BASEOUT); break;
        case K_SOUT: UiPickStrobeOutline(); break;
        case K_COLOURS:
            if (g_cfg.zebra) { if (sw == 0 || sw == 1) UiPickZebra(sw); }
            else if (sw == 0) UiPickBase(FALSE);
            else if (sw >= 1 && sw <= g_cfg.ncolours) UiPickColour(sw - 1);
            else if (sw == g_cfg.ncolours + 1) UiPickColour(g_cfg.ncolours);
            break;
        }
        UiInvalidate();
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) + U.scrollY };
        if (U.drag >= 0) {
            U.drag = -1;
            ReleaseCapture();
            UiCommit();
        } else if (U.pressed >= 0) {
            int b = U.pressed, sw;
            U.pressed = -1;
            ReleaseCapture();
            if (UiHit(pt, &sw) == b) UiButton(b);
        }
        UiInvalidate();
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (U.drag >= 0) { U.drag = -1; UiCommit(); }
        U.pressed = -1;
        UiInvalidate();
        return 0;
    case WM_RBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) + U.scrollY };
        int sw, h = UiHit(pt, &sw);
        if (h == UI_COLOURS && !g_cfg.zebra && sw >= 1 && sw <= g_cfg.ncolours) UiRemoveColour(sw - 1);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(w, &pt);
        pt.y += U.scrollY;
        int sw, h = UiHit(pt, &sw), notches = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        if (h >= 0 && UI_DEFS[h].kind == K_SLIDER) {   /* over a slider: move it */
            const UiSlider *s = UiSliderOf(h);
            UiSetSlider(h, *s->val + s->step * notches);
            SetTimer(w, UI_TIMER_COMMIT, 400, NULL);
        } else if (U.clientH > U.viewH) {               /* elsewhere: scroll, if there is anything to */
            UiScrollTo(U.scrollY - notches * S(60));
        }
        return 0;
    }
    case WM_VSCROLL: {
        SCROLLINFO si = { sizeof si, SIF_TRACKPOS };
        GetScrollInfo(w, SB_VERT, &si);
        int y = U.scrollY;
        switch (LOWORD(wp)) {
        case SB_LINEUP: y -= S(40); break;
        case SB_LINEDOWN: y += S(40); break;
        case SB_PAGEUP: y -= U.viewH; break;
        case SB_PAGEDOWN: y += U.viewH; break;
        case SB_TOP: y = 0; break;
        case SB_BOTTOM: y = U.clientH; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: y = si.nTrackPos; break;
        }
        UiScrollTo(y);
        return 0;
    }
    case WM_SIZE:
        U.viewH = HIWORD(lp);
        UiUpdateScroll();
        return 0;
    case WM_KEYDOWN: {
        int f = U.focus;
        switch (wp) {
        case VK_TAB: UiMoveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return 0;
        case VK_ESCAPE: PostMessageW(w, WM_CLOSE, 0, 0); return 0;
        case VK_SPACE:
        case VK_RETURN:
            if (f >= 0 && UI_DEFS[f].kind == K_TOGGLE) UiToggle(f);
            else if (f >= 0 && UI_DEFS[f].kind == K_BUTTON) UiButton(f);
            else if (f == UI_BASE || f == UI_BASEOUT) UiPickBase(f == UI_BASEOUT);
            else if (f == UI_SOUT) UiPickStrobeOutline();
            return 0;
        case VK_LEFT: case VK_DOWN: case VK_RIGHT: case VK_UP:
        case VK_PRIOR: case VK_NEXT: case VK_HOME: case VK_END:
            if (f >= 0 && UI_DEFS[f].kind == K_SLIDER && !UiDimmed(f)) {
                const UiSlider *s = UiSliderOf(f);
                double v = *s->val;
                if (wp == VK_HOME) v = s->lo;
                else if (wp == VK_END) v = s->hi;
                else v += s->step * (wp == VK_RIGHT || wp == VK_UP ? 1 : wp == VK_PRIOR ? 10 : wp == VK_NEXT ? -10 : -1);
                U.showFocus = TRUE;
                UiSetSlider(f, v);
                SetTimer(w, UI_TIMER_COMMIT, 400, NULL);
            }
            return 0;
        }
        break;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        UiInvalidate();
        return 0;
    case WM_SETTINGCHANGE:
        if (lp && !wcscmp((const wchar_t *)lp, L"ImmersiveColorSet")) {   /* dark/light mode or accent changed */
            UiLoadTheme();
            UiInvalidate();
        }
        return 0;
    case WM_DPICHANGED: {
        U.dpi = U.forceDpi ? U.forceDpi : HIWORD(wp);
        UiFonts();
        UiLayout();
        RECT *sug = (RECT *)lp;
        SIZE s = UiWindowSize(MonitorFromRect(sug, MONITOR_DEFAULTTONEAREST), HIWORD(wp),
                              (DWORD)GetWindowLongW(w, GWL_STYLE));
        SetWindowPos(w, NULL, sug->left, sug->top, s.cx, s.cy, SWP_NOZORDER | SWP_NOACTIVATE);
        UiUpdateScroll();
        return 0;
    }
    case WM_CLOSE:
        UiCommit();
        UiCommitEdit();
        DestroyWindow(w);
        return 0;
    case WM_DESTROY: {   /* also reached without WM_CLOSE (tray Quit): save what is pending first */
        UiCommit();
        UiCommitEdit();   /* the text box still exists: children are destroyed after this */
        g_settingsWnd = NULL;
        KillTimer(w, UI_TIMER_LIVE);
        KillTimer(w, UI_TIMER_COMMIT);
        HFONT *all[] = { &U.fTitle, &U.fBody, &U.fSmall, &U.fHead };
        for (int i = 0; i < 4; i++) if (*all[i]) { DeleteObject(*all[i]); *all[i] = NULL; }
        if (U.inputBrush) { DeleteObject(U.inputBrush); U.inputBrush = NULL; }
        U.wnd = U.edit = NULL;
        if (U.gdip) { GdiplusShutdown(U.gdip); U.gdip = 0; }
        if (U.settingsOnly) DestroyWindow(g_wnd);
        return 0;
    }
    }
    return DefWindowProcW(w, msg, wp, lp);
}

/* Opens the window on the monitor the pointer is on, or brings it to the front if it is open. */
static void SettingsOpen(void)
{
    if (U.wnd) {
        if (IsIconic(U.wnd)) ShowWindow(U.wnd, SW_RESTORE);
        SetForegroundWindow(U.wnd);
        return;
    }
    static BOOL registered;
    HINSTANCE hi = GetModuleHandleW(NULL);
    if (!registered) {
        WNDCLASSW wc = { 0 };
        wc.lpfnWndProc = UiProc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.lpszClassName = L"CursorFlickSettings";
        RegisterClassW(&wc);
        registered = TRUE;
    }
    GdiplusStartupInput in = { 1, NULL, FALSE, FALSE };
    if (!U.gdip && GdiplusStartup(&U.gdip, &in, NULL) != Ok) { U.gdip = 0; return; }

    POINT p;
    GetCursorPos(&p);
    HMONITOR mon = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    UINT dpi = 96, y = 96;
    if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi, &y))) dpi = 96;
    U.dpi = U.forceDpi ? U.forceDpi : dpi;
    U.hot = U.hotSwatch = U.pressed = U.drag = U.focus = -1;
    U.dirty = 0;
    U.showFocus = FALSE;
    U.autostart = AutostartOn();
    U.baseChanged = BaseColourChanged();
    UiOwnColour();
    UiLoadTheme();
    UiFonts();
    UiLayout();

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN | WS_VSCROLL;
    SIZE s = UiWindowSize(mon, dpi, style);
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(mon, &mi);
    int x = (mi.rcWork.left + mi.rcWork.right - s.cx) / 2, top = (mi.rcWork.top + mi.rcWork.bottom - s.cy) / 2;
    U.scrollY = 0;
    U.viewH = U.clientH;
    /* No owner: it gets its own taskbar button, like any settings window. */
    CreateWindowExW(0, L"CursorFlickSettings", APP_NAME L" settings", style, x, top, s.cx, s.cy, NULL, NULL, hi, NULL);
    if (!U.wnd) return;
    RECT c;
    GetClientRect(U.wnd, &c);
    U.viewH = c.bottom;
    UiUpdateScroll();
    ShowWindow(U.wnd, SW_SHOW);
    SetForegroundWindow(U.wnd);
}

/* Something changed outside the window (tray menu, .ini edited, cursor scheme): show it. */
static void SettingsRefresh(void)
{
    if (!U.wnd) return;
    UiOwnColour();
    U.autostart = AutostartOn();
    U.baseChanged = BaseColourChanged();
    if (GetFocus() != U.edit) SetWindowTextW(U.edit, g_cfg.ignoreApps);
    UiLayout();
    UiUpdateScroll();
}

/* Keys the text box would otherwise swallow (there is no dialog manager here). */
static BOOL SettingsPreTranslate(MSG *m)
{
    if (!U.wnd || m->hwnd != U.edit || m->message != WM_KEYDOWN) return FALSE;
    switch (m->wParam) {
    case VK_TAB: U.focus = UI_IGNORE; UiMoveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return TRUE;
    case VK_RETURN: UiCommitEdit(); SetFocus(U.wnd); return TRUE;
    case VK_ESCAPE: PostMessageW(U.wnd, WM_CLOSE, 0, 0); return TRUE;
    }
    return FALSE;
}
