#!/usr/bin/env python3
"""Maakt/leest een GameCube-banner (BNR1, 6496 bytes) voor Swiss: apps/<naam>/default.dol + opening.bnr.
  mkbanner.py make opening.bnr [preview.png]   -> gcsh-banner
  mkbanner.py dump in.bnr out.png              -> banner naar PNG (96x32)"""
import struct, sys, os
from PIL import Image, ImageDraw, ImageFont
W, H = 96, 32
def enc(img):
    out = bytearray()
    for ty in range(0, H, 4):
        for tx in range(0, W, 4):
            for y in range(4):
                for x in range(4):
                    r, g, b, a = img.getpixel((tx + x, ty + y))
                    out += struct.pack(">H", 0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3) if a >= 224 else (a >> 5) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4))
    return bytes(out)
def dec(data):
    img = Image.new("RGBA", (W, H)); o = 0
    for ty in range(0, H, 4):
        for tx in range(0, W, 4):
            for y in range(4):
                for x in range(4):
                    v = struct.unpack_from(">H", data, o)[0]; o += 2
                    if v & 0x8000: px = (((v >> 10) & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31, (v & 31) * 255 // 31, 255)
                    else: px = (((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 // 7)
                    img.putpixel((tx + x, ty + y), px)
    return img
def fixed(s, n): return s.encode("latin-1", "replace")[:n - 1].ljust(n, b"\0")
def font(size, bold):
    for p in ("/usr/share/fonts/google-noto/NotoSans-%s.ttf" % ("Bold" if bold else "Regular"), "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans%s.ttf" % ("-Bold" if bold else ""),
              "/usr/share/fonts/liberation-sans/LiberationSans-%s.ttf" % ("Bold" if bold else "Regular")):
        if os.path.exists(p): return ImageFont.truetype(p, size)
    return ImageFont.load_default()
def art():
    S = 4; im = Image.new("RGBA", (W * S, H * S)); d = ImageDraw.Draw(im)
    for y in range(H * S):   # indigo verloop zoals het gcsh-icoon
        t = y / (H * S); d.line([(0, y), (W * S, y)], fill=(int(75 - 33 * t), int(63 - 29 * t), int(158 - 62 * t), 255))
    fb = font(14 * S, True); fs = font(8 * S, False)
    d.rounded_rectangle([3 * S, 6 * S, 27 * S, 26 * S], radius=3 * S, fill=(26, 20, 64, 255), outline=(106, 90, 205, 255), width=S)
    d.line([(8 * S, 12 * S), (14 * S, 16 * S), (8 * S, 20 * S)], fill=(232, 228, 255, 255), width=2 * S, joint="curve")   # >
    d.rectangle([16 * S, 20 * S, 22 * S, 21 * S], fill=(232, 228, 255, 255))                                               # _
    d.text((32 * S, 1 * S), "gcsh", font=fb, fill=(232, 228, 255, 255))
    d.text((32 * S, 19 * S), "SSH server", font=fs, fill=(255, 209, 102, 255))
    return im.resize((W, H), Image.LANCZOS)
if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["make"]:
        im = art()
        b = b"BNR1" + b"\0" * 28 + enc(im) + fixed("gcsh", 32) + fixed("rvansoest", 32) + fixed("gcsh", 64) + fixed("rvansoest", 64) + fixed("SSH server for the GameCube: shell, scp/sftp, screenshots, run DOLs over the network", 128)
        assert len(b) == 6496; open(a[1], "wb").write(b)
        if len(a) > 2: im.resize((W * 6, H * 6), Image.NEAREST).save(a[2])
    elif a[:1] == ["dump"]:
        dec(open(a[1], "rb").read()[32:32 + 6144]).resize((W * 6, H * 6), Image.NEAREST).save(a[2])
    else: sys.exit(__doc__)
