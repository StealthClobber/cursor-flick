/* base_colour.c: your everyday cursor colours (Settings > Cursor colour: fill and outline), and the
 * strobe colours' cursors.
 *
 * Unlike the flick effects, the everyday colours change Windows' own cursor scheme, the documented way
 * any cursor scheme works: recoloured copies of your cursor files are written to the "cursors" folder
 * beside this exe, HKCU\Control Panel\Cursors is pointed at them, and Windows is told to reload its
 * cursors (SPI_SETCURSORS). So the colours stay when Cursor Flick is closed, Windows still sizes the
 * cursor for each monitor, and every program (games included) simply sees your cursor scheme.
 *
 * Any of Windows' pointer styles works as the starting point: White, Black, Inverted, Custom, or a
 * scheme from the Mouse control panel. The copies are always made from your original files, never from
 * an earlier copy: the original path of each cursor is remembered in cursor-flick.ini, section
 * [original_cursors]. "Reset" puts them back. If you later pick a pointer style in Windows Settings,
 * Windows points at its own files again and that style becomes the new original.
 *
 * How a cursor is recoloured: every image in the file (each size, each frame of an animated .ani) is
 * decoded to 32-bit pixels, whatever it was stored as (32-bit, or the old 1-, 4-, 8- and 24-bit kinds:
 * Windows' Black and Inverted styles are 1-bit; "invert the screen" pixels count as white). The outline
 * is the end of the brightness range that borders the transparent area (dark for White and Custom,
 * white for Black); the fill is the other end. Each pixel is then blended between the outline colour
 * and the fill colour by where its brightness lies, so anti-aliased edges stay smooth. Transparency
 * and the hotspot are kept. The result is written as a new 32-bit file.
 */

#define ORIG_SECTION L"original_cursors"
#define CURSORS_KEY L"Control Panel\\Cursors"
#define OUTLINE_AUTO (-1)   /* keep the outline colour of your Windows style */
#define MAX_IMAGES 32       /* images in one .cur file */

static void BaseDir(wchar_t *out) { swprintf(out, MAX_PATH, L"%ls\\cursors", g_dir); }
static void StrobeDir(wchar_t *out) { swprintf(out, MAX_PATH, L"%ls\\cursors\\strobe", g_dir); }

static DWORD Rd32(const BYTE *p) { return (DWORD)p[0] | (DWORD)p[1] << 8 | (DWORD)p[2] << 16 | (DWORD)p[3] << 24; }
static WORD Rd16(const BYTE *p) { return (WORD)(p[0] | p[1] << 8); }
static int MaxCh(DWORD c) { int r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF; return r > g ? (r > b ? r : b) : (g > b ? g : b); }

/* ---------------------------------------------------------------- growing byte buffer */

typedef struct { BYTE *p; DWORD n, cap; BOOL bad; } Buf;

static void BufPut(Buf *b, const void *data, DWORD len)
{
    if (b->bad) return;
    if (b->n + len > b->cap) {
        DWORD cap = b->cap ? b->cap : 65536;
        while (cap < b->n + len) cap *= 2;
        BYTE *p = (BYTE *)realloc(b->p, cap);
        if (!p) { b->bad = TRUE; return; }
        b->p = p;
        b->cap = cap;
    }
    if (data) memcpy(b->p + b->n, data, len);
    else memset(b->p + b->n, 0, len);
    b->n += len;
}
static void BufPut16(Buf *b, WORD v) { BYTE x[2] = { (BYTE)v, (BYTE)(v >> 8) }; BufPut(b, x, 2); }
static void BufPut32(Buf *b, DWORD v) { BYTE x[4] = { (BYTE)v, (BYTE)(v >> 8), (BYTE)(v >> 16), (BYTE)(v >> 24) }; BufPut(b, x, 4); }
static void BufSet32(Buf *b, DWORD at, DWORD v)
{
    if (!b->bad && at + 4 <= b->n) { b->p[at] = (BYTE)v; b->p[at + 1] = (BYTE)(v >> 8); b->p[at + 2] = (BYTE)(v >> 16); b->p[at + 3] = (BYTE)(v >> 24); }
}

/* ---------------------------------------------------------------- decoding */

/* One image of a cursor: w * h pixels 0xAARRGGBB, bottom row first (as stored in cursor files). */
typedef struct { int w, h, hx, hy; DWORD *px; } CurImg;

/* Decodes one image of a .cur file (a BITMAPINFOHEADER, its colours and the AND mask). PNG images are
   not decoded (Windows' own cursors have none). */
static BOOL DecodeImage(const BYTE *b, DWORD size, CurImg *img)
{
    if (size < 40 || !memcmp(b, "\x89PNG", 4)) return FALSE;
    DWORD hs = Rd32(b), comp = Rd32(b + 16), used = Rd32(b + 32);
    LONG w = (LONG)Rd32(b + 4), h2 = (LONG)Rd32(b + 8);
    int bpp = Rd16(b + 14);
    LONG h = labs(h2) / 2;
    if (hs < 40 || hs > size || comp != BI_RGB || w <= 0 || w > 1024 || h <= 0 || h > 1024) return FALSE;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32) return FALSE;
    DWORD ncol = bpp <= 8 ? (used ? used : 1u << bpp) : 0;
    DWORD xs = (DWORD)((w * bpp + 31) / 32) * 4, as = (DWORD)((w + 31) / 32) * 4;
    DWORD xo = hs + ncol * 4, ao = xo + xs * (DWORD)h;
    if (ncol > 256 || ao > size) return FALSE;
    BOOL mask = ao + as * (DWORD)h <= size;
    const BYTE *pal = b + hs;

    BOOL hasAlpha = FALSE;
    if (bpp == 32)
        for (LONG y = 0; y < h && !hasAlpha; y++)
            for (LONG x = 0; x < w; x++) if (b[xo + y * xs + x * 4 + 3]) { hasAlpha = TRUE; break; }

    img->w = w;
    img->h = h;
    img->px = (DWORD *)malloc((size_t)w * h * 4);
    if (!img->px) return FALSE;
    for (LONG y = 0; y < h; y++) {
        const BYTE *row = b + xo + y * xs;
        LONG out = h2 > 0 ? y : h - 1 - y;   /* keep bottom row first */
        for (LONG x = 0; x < w; x++) {
            DWORD c;
            if (bpp == 32) c = Rd32(row + x * 4);
            else if (bpp == 24) c = 0xFF000000u | row[x * 3] | (DWORD)row[x * 3 + 1] << 8 | (DWORD)row[x * 3 + 2] << 16;
            else {
                int idx = bpp == 8 ? row[x] : bpp == 4 ? (row[x / 2] >> (x & 1 ? 0 : 4)) & 0xF : (row[x / 8] >> (7 - x % 8)) & 1;
                const BYTE *e = pal + 4 * ((DWORD)idx < ncol ? idx : 0);
                c = 0xFF000000u | e[0] | (DWORD)e[1] << 8 | (DWORD)e[2] << 16;
            }
            if (!(bpp == 32 && hasAlpha)) {   /* no alpha channel: the AND mask says what is transparent */
                BOOL andBit = mask && (b[ao + y * as + x / 8] >> (7 - x % 8)) & 1;
                if (andBit) c = (c & 0xFFFFFF) ? 0xFFFFFFFFu   /* "invert the screen" pixel: counts as white */
                                               : 0;            /* transparent */
                else c |= 0xFF000000u;
            }
            img->px[out * w + x] = c;
        }
    }
    return TRUE;
}

/* ---------------------------------------------------------------- fill and outline */

/* How one cursor file is made: which end of its brightness range is the outline. */
typedef struct {
    int lo, hi;              /* brightness range of its solid pixels */
    BOOL brightOutline;      /* the outline is the bright end (Windows' Black style) */
    BOOL flat;               /* no outline (one colour, maybe shaded, like the busy spinner) */
    int ylo, yhi;            /* flat: its luminance range; the shading is kept (see PaintImage) */
    BOOL shadeFlip;          /* flat: most of it is the light end */
    COLORREF fill, outline;  /* the colours it has now */
} Shape;

static int Luma(DWORD c) { return (int)((((c >> 16) & 0xFF) * 54 + ((c >> 8) & 0xFF) * 183 + (c & 0xFF) * 19) >> 8); }

/* Learns the shape from the file's biggest image: the outline is what touches the transparent area. */
static void LearnShape(const CurImg *im, Shape *s)
{
    int w = im->w, h = im->h, lo = 255, hi = 0;
    double edge = 0, inner = 0;
    int ne = 0, ni = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            DWORD c = im->px[y * w + x];
            if ((c >> 24) < 192) continue;
            int v = MaxCh(c);
            if (v < lo) lo = v;
            if (v > hi) hi = v;
            BOOL atEdge = x == 0 || y == 0 || x == w - 1 || y == h - 1 || (im->px[y * w + x - 1] >> 24) < 64 ||
                          (im->px[y * w + x + 1] >> 24) < 64 || (im->px[(y - 1) * w + x] >> 24) < 64 ||
                          (im->px[(y + 1) * w + x] >> 24) < 64;
            if (atEdge) { edge += v; ne++; }
            else { inner += v; ni++; }
        }
    s->lo = lo;
    s->hi = hi;
    s->flat = hi - lo < 24;
    s->brightOutline = ne && ni && edge / ne > inner / ni;

    /* No outline: its shading (the spinner's moving highlight is a lighter blue of the same strength)
       is measured by luminance instead, so an animation stays visible. */
    s->ylo = 255;
    s->yhi = 0;
    int light = 0, solid = 0;
    if (s->flat) {
        for (int i = 0; i < w * h; i++)
            if ((im->px[i] >> 24) >= 192) {
                int y = Luma(im->px[i]);
                if (y < s->ylo) s->ylo = y;
                if (y > s->yhi) s->yhi = y;
            }
        for (int i = 0; i < w * h; i++)
            if ((im->px[i] >> 24) >= 192) { solid++; light += Luma(im->px[i]) * 2 > s->ylo + s->yhi; }
    }
    s->shadeFlip = light * 2 > solid;

    /* the colours it has now: averages of the clearly-fill and clearly-outline pixels */
    double sum[2][3] = { { 0 } };
    int cnt[2] = { 0 };
    for (int i = 0; i < w * h; i++) {
        DWORD c = im->px[i];
        if ((c >> 24) < 192 || s->flat) continue;
        double f = (double)(MaxCh(c) - lo) / (hi - lo);
        if (s->brightOutline) f = 1 - f;
        int k = f > 0.98 ? 0 : f < 0.02 ? 1 : -1;   /* the ends themselves: no drift from blending */
        if (k < 0) continue;
        sum[k][0] += (c >> 16) & 0xFF; sum[k][1] += (c >> 8) & 0xFF; sum[k][2] += c & 0xFF;
        cnt[k]++;
    }
    s->fill = cnt[0] ? RGB(lround(sum[0][0] / cnt[0]), lround(sum[0][1] / cnt[0]), lround(sum[0][2] / cnt[0])) : RGB(255, 255, 255);
    s->outline = cnt[1] ? RGB(lround(sum[1][0] / cnt[1]), lround(sum[1][1] / cnt[1]), lround(sum[1][2] / cnt[1])) : RGB(0, 0, 0);
}

static void PaintImage(CurImg *im, const Shape *s, const FillSpec *fs, COLORREF outline)
{
    int or_ = GetRValue(outline), og = GetGValue(outline), ob = GetBValue(outline);
    for (int i = 0; i < im->w * im->h; i++) {
        DWORD c = im->px[i], a = c >> 24;
        if (!a) { im->px[i] = 0; continue; }
        COLORREF fill = StripeAt(fs, i % im->w, im->h - 1 - i / im->w, im->w);   /* px: bottom row first */
        int fr = GetRValue(fill), fg = GetGValue(fill), fb = GetBValue(fill);
        double f = 1;   /* how much fill colour (the rest is outline colour) */
        if (!s->flat) {
            f = (double)(MaxCh(c) - s->lo) / (s->hi - s->lo);
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            if (s->brightOutline) f = 1 - f;
        } else if (s->yhi - s->ylo >= 12) {   /* shaded: the main part is fill, the rest shifts halfway to the outline colour */
            double t = (double)(Luma(c) - s->ylo) / (s->yhi - s->ylo);
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            if (s->shadeFlip) t = 1 - t;
            f = 1 - 0.5 * t;
        }
        DWORD r = (DWORD)lround(or_ + (fr - or_) * f), g = (DWORD)lround(og + (fg - og) * f), b = (DWORD)lround(ob + (fb - ob) * f);
        im->px[i] = a << 24 | r << 16 | g << 8 | b;
    }
}

/* ---------------------------------------------------------------- encoding */

/* A .cur file: its images as 32-bit, the AND mask marking the fully transparent pixels. */
static void EncodeCur(Buf *out, CurImg *im, int n)
{
    DWORD start = out->n;
    BufPut16(out, 0);
    BufPut16(out, 2);   /* cursor */
    BufPut16(out, (WORD)n);
    DWORD dir = out->n;
    BufPut(out, NULL, 16 * n);
    for (int k = 0; k < n; k++) {
        int w = im[k].w, h = im[k].h;
        DWORD as = (DWORD)((w + 31) / 32) * 4, off = out->n - start;
        BufPut32(out, 40);
        BufPut32(out, (DWORD)w);
        BufPut32(out, (DWORD)(h * 2));
        BufPut16(out, 1);
        BufPut16(out, 32);
        BufPut32(out, BI_RGB);
        BufPut32(out, (DWORD)(w * h * 4) + as * h);
        BufPut(out, NULL, 16);
        for (int i = 0; i < w * h; i++) BufPut32(out, im[k].px[i]);
        for (int y = 0; y < h; y++) {
            BYTE row[128] = { 0 };   /* w <= 1024 */
            for (int x = 0; x < w; x++)
                if (!(im[k].px[y * w + x] >> 24)) row[x / 8] |= (BYTE)(0x80 >> (x % 8));
            BufPut(out, row, as);
        }
        if (out->bad) return;
        BYTE *e = out->p + dir + 16 * k;
        e[0] = (BYTE)(w >= 256 ? 0 : w);
        e[1] = (BYTE)(h >= 256 ? 0 : h);
        e[2] = e[3] = 0;
        e[4] = (BYTE)im[k].hx; e[5] = (BYTE)(im[k].hx >> 8);
        e[6] = (BYTE)im[k].hy; e[7] = (BYTE)(im[k].hy >> 8);
        DWORD bytes = out->n - start - off;
        memcpy(e + 8, &bytes, 4);
        memcpy(e + 12, &off, 4);
    }
}

/* Recolours a .cur file in memory into out (NULL: only learn the shape). outline OUTLINE_AUTO keeps the
   file's own outline colour. shapeOut (may be NULL) receives what was learnt. */
static BOOL RecolourCur(const BYTE *d, DWORD n, Buf *out, const FillSpec *fill, int outline, Shape *shapeOut)
{
    if (n < 6 || (Rd16(d + 2) != 1 && Rd16(d + 2) != 2)) return FALSE;
    int count = Rd16(d + 4), got = 0, big = -1;
    if (count < 1 || 6 + 16u * count > n) return FALSE;
    CurImg im[MAX_IMAGES];
    for (int k = 0; k < count && got < MAX_IMAGES; k++) {
        const BYTE *e = d + 6 + 16 * k;
        DWORD size = Rd32(e + 8), off = Rd32(e + 12);
        if (off >= n || size > n - off) continue;
        if (!DecodeImage(d + off, size, &im[got])) continue;
        im[got].hx = Rd16(e + 4);
        im[got].hy = Rd16(e + 6);
        if (big < 0 || im[got].w * im[got].h > im[big].w * im[big].h) big = got;
        got++;
    }
    if (!got) return FALSE;
    Shape s;
    LearnShape(&im[big], &s);
    if (shapeOut) *shapeOut = s;
    if (out) {
        for (int k = 0; k < got; k++) PaintImage(&im[k], &s, fill, outline == OUTLINE_AUTO ? s.outline : (COLORREF)outline);
        EncodeCur(out, im, got);
    }
    for (int k = 0; k < got; k++) free(im[k].px);
    return !out || !out->bad;
}

/* The chunks of an animated cursor (RIFF "ACON"), copied with every "icon" chunk (a whole .cur file)
   recoloured. Returns how many frames were recoloured. */
static int RecolourRiff(const BYTE *d, DWORD n, Buf *out, const FillSpec *fill, int outline, Shape *shapeOut)
{
    int done = 0;
    DWORD pos = 0;
    while (pos + 8 <= n) {
        const BYTE *c = d + pos;
        DWORD size = Rd32(c + 4);
        if (size > n - pos - 8) break;
        DWORD at = out->n;
        BufPut(out, c, 4);
        BufPut32(out, 0);
        if (!memcmp(c, "LIST", 4) && size >= 4) {
            BufPut(out, c + 8, 4);
            done += RecolourRiff(c + 12, size - 4, out, fill, outline, shapeOut);
        } else if (!memcmp(c, "icon", 4) && RecolourCur(c + 8, size, out, fill, outline, done ? NULL : shapeOut)) {
            done++;
        } else {
            BufPut(out, c + 8, size);
        }
        BufSet32(out, at + 4, out->n - at - 8);
        if ((out->n - at) & 1) BufPut(out, NULL, 1);
        pos += 8 + size + (size & 1);
    }
    return done;
}

static BYTE *ReadWhole(const wchar_t *path, DWORD *n)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    DWORD size = GetFileSize(f, NULL), got = 0;
    BYTE *d = (size != INVALID_FILE_SIZE && size > 0 && size < (16u << 20)) ? (BYTE *)malloc(size) : NULL;
    if (d && (!ReadFile(f, d, size, &got, NULL) || got != size)) { free(d); d = NULL; }
    CloseHandle(f);
    *n = size;
    return d;
}

static BOOL IsAni(const BYTE *d, DWORD n) { return n >= 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "ACON", 4); }

/* Recolours cursor file src (path with %variables% allowed) and writes it to dst. With dst NULL it only
   learns the shape. */
static BOOL RecolourFile(const wchar_t *src, const wchar_t *dst, const FillSpec *fill, int outline, Shape *shape)
{
    wchar_t path[MAX_PATH];
    DWORD n = 0;
    if (!ExpandEnvironmentStringsW(src, path, MAX_PATH)) return FALSE;
    BYTE *d = ReadWhole(path, &n);
    if (!d) return FALSE;
    Buf out = { 0 };
    BOOL ok;
    if (IsAni(d, n)) {
        DWORD len = Rd32(d + 4) - 4 < n - 12 ? Rd32(d + 4) - 4 : n - 12;
        BufPut(&out, "RIFF\0\0\0\0ACON", 12);
        ok = RecolourRiff(d + 12, len, &out, fill, outline, shape) > 0 && !out.bad;
        BufSet32(&out, 4, out.n - 8);
    } else {
        ok = RecolourCur(d, n, dst ? &out : NULL, fill, outline, shape);
    }
    free(d);
    if (ok && dst) {
        HANDLE o = CreateFileW(dst, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD put = 0;
        ok = o != INVALID_HANDLE_VALUE && WriteFile(o, out.p, out.n, &put, NULL) && put == out.n;
        if (o != INVALID_HANDLE_VALUE) CloseHandle(o);
        if (!ok) DeleteFileW(dst);
    }
    free(out.p);
    return ok;
}

/* ---------------------------------------------------------------- your scheme */

/* The registry path of cursor role i as stored (unexpanded), "" if empty or missing. */
static void RegCursorPath(int i, wchar_t *raw, DWORD cch)
{
    DWORD bytes = cch * sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, CURSORS_KEY, ROLES[i].reg, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                     NULL, raw, &bytes) != ERROR_SUCCESS)
        raw[0] = 0;
}

static BOOL IsOurCopy(const wchar_t *raw)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    BaseDir(dir);
    if (!raw[0] || !ExpandEnvironmentStringsW(raw, path, MAX_PATH)) return FALSE;
    size_t n = wcslen(dir);
    return !_wcsnicmp(path, dir, n) && path[n] == L'\\';
}

/* Is any of your cursors one of our recoloured copies right now? */
static BOOL BaseColourChanged(void)
{
    wchar_t raw[MAX_PATH];
    for (int i = 0; i < NROLES; i++) {
        RegCursorPath(i, raw, MAX_PATH);
        if (IsOurCopy(raw)) return TRUE;
    }
    return FALSE;
}

/* Your original file for role i ("" = Windows' built-in cursor): what Windows uses now, or, where that
   is our copy, the path remembered in the .ini. FALSE if it is unknown. Never one of our copies. */
static BOOL RoleOriginal(int i, wchar_t *raw)
{
    RegCursorPath(i, raw, MAX_PATH);
    if (!IsOurCopy(raw)) return TRUE;
    GetPrivateProfileStringW(ORIG_SECTION, ROLES[i].reg, L"", raw, MAX_PATH, g_iniPath);
    return raw[0] && !IsOurCopy(raw);
}

static BOOL IniColour(const wchar_t *key, COLORREF *out)
{
    wchar_t b[16];
    GetPrivateProfileStringW(L"cursor-flick", key, L"", b, 16, g_iniPath);
    wchar_t *s = b[0] == L'#' ? b + 1 : b, *end;
    unsigned long v = wcstoul(s, &end, 16);
    if (end - s != 6) return FALSE;
    *out = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return TRUE;
}

/* The outline colour our cursors use: the one you picked, or OUTLINE_AUTO (your Windows style's). */
static int ChosenOutline(void)
{
    COLORREF c;
    return BaseColourChanged() && IniColour(L"cursor_outline", &c) ? (int)c : OUTLINE_AUTO;
}

/* The colours your cursor has now (for Settings): the ones you picked, else your Windows style's. */
static void BaseColours(COLORREF *fill, COLORREF *outline)
{
    wchar_t orig[MAX_PATH];
    Shape s = { .fill = RGB(255, 255, 255), .outline = RGB(0, 0, 0) };
    FillSpec none = SolidFill(0);   /* only learns the shape */
    if (!RoleOriginal(0, orig) || !orig[0] || !RecolourFile(orig, NULL, &none, OUTLINE_AUTO, &s)) {
        s.fill = RGB(255, 255, 255);
        s.outline = RGB(0, 0, 0);
    }
    BOOL ours = BaseColourChanged();
    if (!(ours && IniColour(L"cursor_color", fill))) *fill = s.fill;
    if (!(ours && IniColour(L"cursor_outline", outline))) *outline = s.outline;
}

static void HexOf(COLORREF c, wchar_t *out) { swprintf(out, 8, L"%02X%02X%02X", GetRValue(c), GetGValue(c), GetBValue(c)); }

/* Deletes the cursor files in folder dir, except those whose name contains keep ("" = delete all). */
static void DeleteFilesIn(const wchar_t *dir, const wchar_t *keep)
{
    wchar_t pat[MAX_PATH], path[MAX_PATH];
    swprintf(pat, MAX_PATH, L"%ls\\*.*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const wchar_t *ext = wcsrchr(fd.cFileName, L'.');
        if (!ext || (_wcsicmp(ext, L".cur") && _wcsicmp(ext, L".ani"))) continue;
        if (keep[0] && wcsstr(fd.cFileName, keep)) continue;
        swprintf(path, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
        DeleteFileW(path);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void SetRegCursorPath(int i, const wchar_t *raw)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, CURSORS_KEY, ROLES[i].reg, REG_EXPAND_SZ, raw,
                    (DWORD)((wcslen(raw) + 1) * sizeof(wchar_t)));
}

/* Reloads the cursors from the registry and tells every program (fWinIni: save + broadcast), as the
   Windows mouse pointer settings do. */
static void ApplySchemeChange(void)
{
    SystemParametersInfoW(SPI_SETCURSORS, 0, NULL, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
}

/* Makes your everyday cursor fill colour `fill` with outline `outline` (OUTLINE_AUTO: your Windows
   style's own outline colour). FALSE (and nothing changed) if none of your cursors could be recoloured. */
static BOOL ApplyBaseColour(COLORREF fill, int outline)
{
    wchar_t dir[MAX_PATH], orig[NROLES][MAX_PATH], dst[NROLES][MAX_PATH], tag[24], fh[8], oh[8];
    FillSpec fs = SolidFill(fill);
    BaseDir(dir);
    CreateDirectoryW(dir, NULL);
    HexOf(fill, fh);
    if (outline == OUTLINE_AUTO) wcscpy(oh, L"auto");
    else HexOf((COLORREF)outline, oh);
    swprintf(tag, 24, L"_%ls_%ls.", fh, oh);

    int changed = 0;
    BOOL known[NROLES], done[NROLES];
    for (int i = 0; i < NROLES; i++) {
        known[i] = RoleOriginal(i, orig[i]);
        done[i] = FALSE;
        if (!known[i] || !orig[i][0]) continue;   /* unknown, or Windows' built-in cursor */
        wchar_t path[MAX_PATH];
        const wchar_t *ext = ExpandEnvironmentStringsW(orig[i], path, MAX_PATH) ? wcsrchr(path, L'.') : NULL;
        swprintf(dst[i], MAX_PATH, L"%ls\\%ls%ls%ls", dir, ROLES[i].reg, tag, ext && !_wcsicmp(ext, L".ani") ? L"ani" : L"cur");
        if ((done[i] = RecolourFile(orig[i], dst[i], &fs, outline, NULL))) changed++;
        else Log("base colour: could not recolour %ls", orig[i]);
    }
    if (!changed) { Log("base colour: none of your cursor files could be recoloured"); return FALSE; }

    /* the originals first (an earlier, stale list is replaced), then point Windows at the copies */
    WritePrivateProfileStringW(ORIG_SECTION, NULL, NULL, g_iniPath);
    for (int i = 0; i < NROLES; i++)
        if (known[i]) WritePrivateProfileStringW(ORIG_SECTION, ROLES[i].reg, orig[i], g_iniPath);
    IniWrite(L"cursor_color", fh);
    IniWrite(L"cursor_outline", outline == OUTLINE_AUTO ? L"" : oh);
    for (int i = 0; i < NROLES; i++) {
        wchar_t now[MAX_PATH];
        RegCursorPath(i, now, MAX_PATH);
        if (done[i]) SetRegCursorPath(i, dst[i]);
        else if (known[i] && IsOurCopy(now)) SetRegCursorPath(i, orig[i]);   /* not an old copy */
    }
    ApplySchemeChange();
    DeleteFilesIn(dir, tag);
    Log("base colour %ls, outline %ls: %d of %d cursors recoloured", fh, oh, changed, NROLES);
    return TRUE;
}

/* Puts your original cursors back. */
static BOOL ResetBaseColour(void)
{
    BOOL ok = TRUE;
    for (int i = 0; i < NROLES; i++) {
        wchar_t now[MAX_PATH], orig[MAX_PATH];
        RegCursorPath(i, now, MAX_PATH);
        if (!IsOurCopy(now)) continue;
        if (RoleOriginal(i, orig)) SetRegCursorPath(i, orig);
        else { ok = FALSE; Log("base colour: the original of %ls is not in the .ini, cannot reset it", ROLES[i].reg); }
    }
    if (!ok) return FALSE;
    ApplySchemeChange();
    wchar_t dir[MAX_PATH];
    BaseDir(dir);
    DeleteFilesIn(dir, L"");
    WritePrivateProfileStringW(ORIG_SECTION, NULL, NULL, g_iniPath);   /* forget them: Windows has them again */
    WritePrivateProfileStringW(L"cursor-flick", L"cursor_color", NULL, g_iniPath);
    WritePrivateProfileStringW(L"cursor-flick", L"cursor_outline", NULL, g_iniPath);
    IniStampNow();
    Log("base colour: your original cursors are back");
    return TRUE;
}

/* ---------------------------------------------------------------- strobe colours */

/* The strobe cursors are made the same way, from your original files: the fill flashes, the outline
   stays. They are files (cursors\strobe) so Windows can load each at any size; Reload() starts afresh. */
static void ClearStrobeFiles(void)
{
    wchar_t dir[MAX_PATH];
    StrobeDir(dir);
    DeleteFilesIn(dir, L"");
}

/* Makes (once) role i with fill `fill` (a strobe colour, or zebra stripes) and outline `outline` and
   gives its path. FALSE: role i has no file to start from (Windows' built-in cursor), the caller falls
   back to tinting the loaded cursor. */
static BOOL StrobeFile(int i, const FillSpec *fill, int outline, wchar_t *path)
{
    wchar_t orig[MAX_PATH], dir[MAX_PATH], full[MAX_PATH], fh[40], oh[8];
    if (!RoleOriginal(i, orig) || !orig[0] || !ExpandEnvironmentStringsW(orig, full, MAX_PATH)) return FALSE;
    const wchar_t *ext = wcsrchr(full, L'.');
    BaseDir(dir);
    CreateDirectoryW(dir, NULL);
    StrobeDir(dir);
    CreateDirectoryW(dir, NULL);
    HexOf(fill->a, fh);
    if (fill->width > 0) {   /* stripes: both colours and the width in the name */
        wchar_t bh[8];
        HexOf(fill->b, bh);
        swprintf(fh + 6, 34, L"-%ls-%g", bh, fill->width);
    }
    if (outline == OUTLINE_AUTO) wcscpy(oh, L"auto");
    else HexOf((COLORREF)outline, oh);
    swprintf(path, MAX_PATH, L"%ls\\%ls_%ls_%ls.%ls", dir, ROLES[i].reg, fh, oh, ext && !_wcsicmp(ext, L".ani") ? L"ani" : L"cur");
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return TRUE;
    return RecolourFile(orig, path, fill, outline, NULL);
}

/* "FF8800" or "#FF8800" -> COLORREF */
static BOOL ParseHexColour(const wchar_t *s, COLORREF *out)
{
    if (*s == L'#') s++;
    wchar_t *end;
    unsigned long v = wcstoul(s, &end, 16);
    if (end - s != 6 || *end) return FALSE;
    *out = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return TRUE;
}
