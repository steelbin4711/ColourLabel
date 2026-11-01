#!/usr/bin/env python3
"""Generates the folder icons (multi-size .ico) and the package logos.

Usage:  python tools/make_icons.py        (needs Pillow)
Output: icons/<id>.ico   and   assets/*.png
"""
import io
import os
import struct

from PIL import Image, ImageChops, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SS = 1024                      # supersampled canvas
SIZES = [256, 128, 64, 48, 32, 24, 16]

# id -> base colour (the "front" of the folder)
COLORS = {
    "red":    "#E5484D",
    "orange": "#F76B15",
    "yellow": "#F5B800",
    "green":  "#30A46C",
    "teal":   "#12A594",
    "blue":   "#2F80ED",
    "purple": "#8E4EC6",
    "pink":   "#D6409F",
    "brown":  "#A07A5C",
    "gray":   "#7F8A96",
    "default": "#FFC83D",      # looks like the stock folder (used for "Reset")
}


def hex2rgb(h):
    h = h.lstrip("#")
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


def mix(c, t, amt):
    return tuple(int(round(c[i] + (t[i] - c[i]) * amt)) for i in range(3))


def vgradient(w, h, top, bottom):
    g = Image.new("RGB", (1, h))
    px = g.load()
    for y in range(h):
        a = y / max(1, h - 1)
        px[0, y] = mix(top, bottom, a)
    return g.resize((w, h))


def rr_mask(box, radius):
    m = Image.new("L", (SS, SS), 0)
    ImageDraw.Draw(m).rounded_rectangle(box, radius=radius, fill=255)
    return m


def folder_image(front, gradient_colors=None):
    """Return an RGBA SSxSS image of a Windows-11-ish folder."""
    s = SS / 256.0
    sc = lambda *v: tuple(int(round(x * s)) for x in v)

    base = hex2rgb(front)
    back_top, back_bot = mix(base, (0, 0, 0), 0.22), mix(base, (0, 0, 0), 0.30)
    front_top, front_bot = mix(base, (255, 255, 255), 0.22), base

    img = Image.new("RGBA", (SS, SS), (0, 0, 0, 0))

    # soft shadow
    sh = Image.new("L", (SS, SS), 0)
    ImageDraw.Draw(sh).rounded_rectangle(sc(18, 90, 238, 222), radius=int(18 * s), fill=70)
    from PIL import ImageFilter
    sh = sh.filter(ImageFilter.GaussianBlur(int(7 * s)))
    shadow = Image.new("RGBA", (SS, SS), (0, 0, 0, 0))
    shadow.putalpha(sh)
    img = Image.alpha_composite(img, shadow.transform(img.size, Image.AFFINE, (1, 0, 0, 0, 1, -int(3 * s))))

    # back panel with tab
    back_mask = ImageChops.lighter(
        rr_mask(sc(14, 56, 242, 206), int(18 * s)),
        rr_mask(sc(14, 30, 118, 90), int(16 * s)),
    )
    back = vgradient(SS, SS, back_top, back_bot).convert("RGBA")
    back.putalpha(back_mask)
    img = Image.alpha_composite(img, back)

    # white paper hint
    paper = rr_mask(sc(30, 66, 226, 130), int(8 * s))
    p = Image.new("RGBA", (SS, SS), (255, 255, 255, 235))
    p.putalpha(paper.point(lambda v: int(v * 0.92)))
    img = Image.alpha_composite(img, p)

    # front panel
    if gradient_colors:
        fr = Image.new("RGB", (SS, SS))
        stops = [hex2rgb(c) for c in gradient_colors]
        n = len(stops) - 1
        px = fr.load()
        for x in range(SS):
            a = x / (SS - 1) * n
            i = min(int(a), n - 1)
            col = mix(stops[i], stops[i + 1], a - i)
            for y in range(SS):
                px[x, y] = col
        front_img = fr.convert("RGBA")
    else:
        front_img = vgradient(SS, SS, front_top, front_bot).convert("RGBA")
    fm = rr_mask(sc(14, 84, 242, 220), int(18 * s))
    front_img.putalpha(fm)
    img = Image.alpha_composite(img, front_img)

    # thin top highlight on the front panel
    hl = Image.new("L", (SS, SS), 0)
    d = ImageDraw.Draw(hl)
    d.rounded_rectangle(sc(14, 84, 242, 220), radius=int(18 * s), outline=255, width=max(2, int(2.2 * s)))
    hl = ImageChops.multiply(hl, Image.linear_gradient("L").resize((SS, SS)).transpose(Image.FLIP_TOP_BOTTOM))
    hl = ImageChops.multiply(hl, fm)
    white = Image.new("RGBA", (SS, SS), (255, 255, 255, 0))
    white.putalpha(hl.point(lambda v: int(v * 0.55)))
    img = Image.alpha_composite(img, white)
    return img


def bmp_entry(im):
    """32-bit BGRA DIB (+ empty AND mask) as stored in classic .ico entries."""
    w, h = im.size
    px = im.convert("RGBA").load()
    rows = bytearray()
    for y in range(h - 1, -1, -1):             # bottom-up
        for x in range(w):
            r, g, b, a = px[x, y]
            rows += bytes((b, g, r, a))
    mask_row = ((w + 31) // 32) * 4
    mask = bytes(mask_row * h)
    hdr = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, len(rows) + len(mask), 0, 0, 0, 0)
    return hdr + bytes(rows) + mask


def write_ico(path, big):
    entries = []
    for size in SIZES:
        im = big.resize((size, size), Image.LANCZOS)
        if size >= 256:                         # PNG only for 256 px (as Windows' own icons)
            buf = io.BytesIO()
            im.save(buf, format="PNG", optimize=True)
            entries.append((size, buf.getvalue()))
        else:                                   # classic BMP/DIB for everything smaller
            entries.append((size, bmp_entry(im)))
    header = struct.pack("<HHH", 0, 1, len(entries))
    offset = 6 + 16 * len(entries)
    directory, blobs = b"", b""
    for size, data in entries:
        directory += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset + len(blobs))
        blobs += data
    with open(path, "wb") as f:
        f.write(header + directory + blobs)


def main():
    icons = os.path.join(ROOT, "icons")
    assets = os.path.join(ROOT, "assets")
    os.makedirs(icons, exist_ok=True)
    os.makedirs(assets, exist_ok=True)

    for name, col in COLORS.items():
        write_ico(os.path.join(icons, name + ".ico"), folder_image(col))

    # menu root icon: rainbow-ish front
    write_ico(os.path.join(icons, "root.ico"),
              folder_image("#8E4EC6", ["#E5484D", "#F5B800", "#30A46C", "#2F80ED", "#8E4EC6"]))

    logo = folder_image(COLORS["blue"])
    for fn, sz in (("StoreLogo.png", 50), ("Square44x44Logo.png", 44), ("Square150x150Logo.png", 150)):
        logo.resize((sz, sz), Image.LANCZOS).save(os.path.join(assets, fn))
    print("done:", sorted(os.listdir(icons)), sorted(os.listdir(assets)))


if __name__ == "__main__":
    main()
