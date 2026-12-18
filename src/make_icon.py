"""Draws Cursor Flick's app icon (src/cursor-flick.ico): a white arrow with a dark outline, flicking
left, with three orange speed lines behind it. Each size is drawn on its own (16x supersampled), with
the outline and lines kept at least about a pixel wide, so the small sizes stay crisp; at 16 and 20 px
(tray, title bar) the speed lines are one pixel wide and sit exactly on pixel rows. Every size is fitted
to its square and centred.

    python src/make_icon.py [preview.png]
"""
import io
import os
import struct
import sys

from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
FILL, OUTLINE, STREAK = (255, 255, 255, 255), (24, 24, 24, 255), (255, 141, 54, 255)

# Design units: the usual pointer shape, tip at (0, 0), 40 wide and 65 tall.
ARROW = [(0, 0), (0, 56), (13, 44), (23, 65), (33, 60.5), (23, 40), (40, 40)]
STREAKS = [             # (y, x from, x to): speed lines behind it, clear of its slanted edge
    (15, 31, 52),
    (28, 44, 68),
    (41, 55, 66),
]


def draw(size, lines=None, streak_px=None, snap=False):
    """One size of the icon: the drawing is fitted to the square and centred in it. snap: each speed
    line lands on whole pixel rows (crisp at small sizes)."""
    ss = 16                                       # supersampling
    big = size * ss
    outline = max(1.15, size * 0.055) * ss        # widths in supersampled pixels, at least ~1 px
    streak = (streak_px or max(1.6, size * 0.075)) * ss
    lines = STREAKS if lines is None else lines
    margin = max(0.5, size * 0.04) * ss

    # bounding box of the core shapes (design units), then the scale that fits it with its edges
    xs = [x for x, _ in ARROW] + [x for _, a, b in lines for x in (a, b)]
    ys = [y for _, y in ARROW] + [y for y, _, _ in lines]
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    edge = max(outline, streak / 2)
    k = min((big - 2 * margin - 2 * edge) / (x1 - x0), (big - 2 * margin - 2 * edge) / (y1 - y0))
    ox = (big - (x1 - x0) * k) / 2 - x0 * k
    oy = (big - (y1 - y0) * k) / 2 - y0 * k

    def at(x, y):
        return (ox + x * k, oy + y * k)

    img = Image.new('RGBA', (big, big), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    for y, a, b in lines:
        (xa, ya), (xb, _) = at(a, y), at(b, y)
        if snap:   # exactly whole pixel rows (no soft edge above or below), square ends
            rows = max(1, round(streak / ss))
            top = int(round(ya / ss - rows / 2)) * ss
            d.rectangle([xa, top, xb, top + rows * ss - 1], fill=STREAK)
            continue
        d.line([(xa, ya), (xb, ya)], fill=STREAK, width=int(round(streak)))
        for x in (xa, xb):
            d.ellipse([x - streak / 2, ya - streak / 2, x + streak / 2, ya + streak / 2], fill=STREAK)

    pts = [at(x, y) for x, y in ARROW]
    # the outline: the arrow grown by `outline` (fat edges, round corners), the fill on top
    d.polygon(pts, fill=OUTLINE)
    d.line(pts + [pts[0]], fill=OUTLINE, width=int(round(outline * 2)), joint='curve')
    for x, y in pts:
        d.ellipse([x - outline, y - outline, x + outline, y + outline], fill=OUTLINE)
    inner = Image.new('L', (big, big), 0)
    di = ImageDraw.Draw(inner)
    di.polygon(pts, fill=255)
    di.line(pts + [pts[0]], fill=0, width=int(round(outline * 0.9)), joint='curve')
    img.paste(Image.new('RGBA', (big, big), FILL), (0, 0), inner)
    # small sizes: a plain average of each pixel's 16 x 16 samples (exact coverage, no ringing);
    # bigger ones keep Lanczos' slightly crisper edges
    return img.resize((size, size), Image.BOX if snap else Image.LANCZOS)


def bmp_entry(img):
    """32-bit BMP image for an .ico (bottom row first, height doubled, AND mask after)."""
    w, h = img.size
    px = img.load()
    out = io.BytesIO()
    out.write(struct.pack('<IiiHHIIiiII', 40, w, h * 2, 1, 32, 0, 0, 0, 0, 0, 0))
    for y in range(h - 1, -1, -1):
        for x in range(w):
            r, g, b, a = px[x, y]
            out.write(bytes((b, g, r, a)))
    stride = (w + 31) // 32 * 4
    for y in range(h - 1, -1, -1):
        row = bytearray(stride)
        for x in range(w):
            if px[x, y][3] == 0:
                row[x // 8] |= 0x80 >> (x % 8)
        out.write(row)
    return out.getvalue()


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    imgs = [draw(s, streak_px=1.0, snap=True) if s < 24 else draw(s) for s in SIZES]
    datas = []
    for img in imgs:
        if img.size[0] >= 48:   # PNG inside the .ico (Windows reads it since Vista): much smaller
            b = io.BytesIO()
            img.save(b, 'PNG')
            datas.append(b.getvalue())
        else:
            datas.append(bmp_entry(img))
    head = struct.pack('<HHH', 0, 1, len(imgs))
    off = 6 + 16 * len(imgs)
    dirs = b''
    for img, data in zip(imgs, datas):
        w = img.size[0]
        dirs += struct.pack('<BBBBHHII', w % 256, w % 256, 0, 0, 1, 32, len(data), off)
        off += len(data)
    with open(os.path.join(here, 'cursor-flick.ico'), 'wb') as f:
        f.write(head + dirs + b''.join(datas))

    if len(sys.argv) > 1:   # preview: every size at 4x (nearest) on light and dark
        z = 4
        wtot = sum(s * z + 16 for s in SIZES[:7]) + 16
        prev = Image.new('RGB', (wtot, 2 * (64 * z + 16) + 16), (0, 0, 0))
        for row, bg in enumerate([(243, 243, 243), (32, 32, 32)]):
            y0 = 8 + row * (64 * z + 16)
            ImageDraw.Draw(prev).rectangle([0, y0 - 8, wtot, y0 + 64 * z + 8], fill=bg)
            x = 16
            for img in imgs[:7]:
                big = img.resize((img.size[0] * z, img.size[1] * z), Image.NEAREST)
                prev.paste(big, (x, y0), big)
                x += img.size[0] * z + 16
        # 1:1, as the taskbar shows them (24 and 32) on a dark bar, with the square marked
        bar = Image.new('RGB', (200, 48), (32, 32, 32))
        x = 8
        for img in imgs:
            if img.size[0] in (16, 20, 24, 32, 40):
                ImageDraw.Draw(bar).rectangle([x - 1, 7, x + img.size[0], 8 + img.size[0]], outline=(70, 70, 70))
                bar.paste(img, (x, 8), img)
                x += img.size[0] + 10
        bar = bar.resize((800, 192), Image.NEAREST)
        out = Image.new('RGB', (max(prev.size[0], 800), prev.size[1] + 192), (0, 0, 0))
        out.paste(prev, (0, 0))
        out.paste(bar, (0, prev.size[1]))
        out.save(sys.argv[1])


if __name__ == '__main__':
    main()
