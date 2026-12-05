#!/usr/bin/env python3
"""Make the 32x32, 16-colour DS icon (icon.bmp).
  python3 tools/make_icon.py              -> draws the built-in original icon
  python3 tools/make_icon.py my_image.png -> converts YOUR image to a DS icon
"""
import sys, struct
from PIL import Image, ImageDraw

def default_icon():
    im = Image.new("RGB", (32, 32), (255, 0, 255))      # magenta = transparent
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([1, 1, 30, 30], 4, fill=(60, 40, 110))
    d.polygon([(4, 9), (15, 11), (15, 26), (4, 24)], fill=(250, 245, 235), outline=(30, 20, 60))
    d.polygon([(28, 9), (17, 11), (17, 26), (28, 24)], fill=(235, 228, 215), outline=(30, 20, 60))
    d.line([(16, 11), (16, 26)], fill=(30, 20, 60))
    for y in (14, 17, 20):
        d.line([(6, y), (13, y + 1)], fill=(170, 160, 190))
        d.line([(19, y + 1), (26, y)], fill=(170, 160, 190))
    d.polygon([(16, 12), (12, 5), (9, 7), (9, 10), (16, 17), (23, 10), (23, 7), (20, 5)],
              fill=(240, 80, 120), outline=(120, 20, 60))
    return im

def save_bmp4(im, path):
    im = im.convert("RGB").resize((32, 32), Image.LANCZOS)
    q = im.quantize(colors=16, method=Image.Quantize.MEDIANCUT)
    pal = q.getpalette()[:48] + [0] * (48 - len(q.getpalette()[:48]))
    px = list(q.getdata())
    rows = bytearray()
    for y in range(31, -1, -1):                       # BMP is bottom-up
        r = px[y * 32:(y + 1) * 32]
        for x in range(0, 32, 2):
            rows.append((r[x] << 4) | r[x + 1])
    palb = b"".join(bytes((pal[i*3+2], pal[i*3+1], pal[i*3], 0)) for i in range(16))
    off = 14 + 40 + 64
    hdr = b"BM" + struct.pack("<IHHI", off + len(rows), 0, 0, off)
    dib = struct.pack("<IiiHHIIiiII", 40, 32, 32, 1, 4, 0, len(rows), 2835, 2835, 16, 0)
    open(path, "wb").write(hdr + dib + palb + rows)

src = sys.argv[1] if len(sys.argv) > 1 else None
save_bmp4(Image.open(src) if src else default_icon(), "icon.bmp")
print("wrote icon.bmp")
