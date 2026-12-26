#!/usr/bin/env python3
"""Builds firmware/inc/ble_splash_data.h (720x256 landscape boot splash:
4-color SVG logo on the left, white split-style title, white footer).
Requires Pillow and rsvg-convert (librsvg2-bin) when --logo is given.
"""
import argparse, os, subprocess, tempfile
from PIL import Image, ImageChops, ImageDraw, ImageFont

W_PANEL, H_PANEL = 720, 256
TITLE = "GECKO SLIDE"
FOOT_TEXT = "steanlab"
INTER_BLACK = "/usr/share/fonts/opentype/inter/Inter-Black.otf"
SUB_FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed-Bold.ttf"
HERE = os.path.dirname(os.path.abspath(__file__))

# Panel 2-bit palette codes: 0 black, 1 white, 2 yellow, 3 red
PAL = [(0, 0, 0), (255, 255, 255), (245, 196, 0), (214, 40, 40)]


def render_foot(text, path, max_w, size0):
    size = size0
    while size > 6:
        S = 4
        fb = ImageFont.truetype(path, size * S)
        adv = [fb.getlength(c) for c in text]
        asc, desc = fb.getmetrics()
        big = Image.new("L", (int(sum(adv)) + 16 * S, asc + desc + 8 * S), 0)
        d = ImageDraw.Draw(big)
        x = 4.0 * S
        for c, a in zip(text, adv):
            d.text((x, 4 * S), c, font=fb, fill=255)
            x += a
        small = big.resize((big.width // S, big.height // S), Image.LANCZOS).point(lambda v: 255 if v >= 128 else 0)
        im = small.crop(small.getbbox())
        if im.width <= max_w:
            return im
        size -= 1
    raise SystemExit("cannot fit footer")


def split_title(max_w):
    S = 3
    size = 78
    sp = -1
    space = -4
    fb = ImageFont.truetype(INTER_BLACK, size * S)
    adv = [fb.getlength(c) for c in TITLE]
    w = int(sum(adv) / S + sp * (len(TITLE) - 1) + 40) + 20
    asc, desc = fb.getmetrics()
    big = Image.new("L", (w * S, asc + desc + 20 * S), 0)
    d = ImageDraw.Draw(big)
    x = 10.0 * S
    for c, ad in zip(TITLE, adv):
        d.text((x, 10 * S), c, font=fb, fill=255)
        x += ad + sp * S - (space * S if c == " " else 0)
    im = big.resize((big.width // S, big.height // S), Image.LANCZOS).point(lambda v: 255 if v >= 128 else 0)
    im = im.crop(im.getbbox())
    sh = 6
    if im.width + sh > max_w:
        nw = max_w - sh
        im = im.resize((nw, int(im.height * nw / im.width)), Image.LANCZOS).point(lambda v: 255 if v >= 128 else 0)
    cut = im.height // 2
    out = Image.new("L", (im.width + sh, im.height), 0)
    out.paste(im.crop((0, 0, im.width, cut)), (0, 0))
    out.paste(im.crop((0, cut, im.width, im.height)), (sh, cut))
    return out.crop(out.getbbox())


def render_svg_logo(svg_path, target_h):
    with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tf:
        tmp_png = tf.name
    try:
        # Render large first, auto-crop outer padding, then scale cleanly to target_h
        subprocess.run(["rsvg-convert", "-h", "256", "-o", tmp_png, svg_path], check=True)
        rgba = Image.open(tmp_png).convert("RGBA")
        bg = Image.new("RGBA", rgba.size, (0, 0, 0, 255))
        rgb = Image.alpha_composite(bg, rgba).convert("RGB")
    finally:
        if os.path.exists(tmp_png):
            os.remove(tmp_png)

    corner = Image.new("RGB", rgb.size, rgb.getpixel((0, 0)))
    diff = ImageChops.difference(rgb, corner).convert("L").point(lambda v: 255 if v > 20 else 0)
    bb = diff.getbbox()
    if bb:
        rgb = rgb.crop(bb)
    nw = max(1, round(rgb.width * target_h / rgb.height))
    rgb = rgb.resize((nw, target_h), Image.LANCZOS)

    w, h = rgb.size
    idx = Image.new("L", (w, h), 0)
    src = rgb.load()
    dst = idx.load()
    for y in range(h):
        for x in range(w):
            r, g, b = src[x, y]
            # Neutral / anti-aliased gray pixels stay strictly black or white (no red/yellow fringes)
            if max(r, g, b) - min(r, g, b) < 40:
                dst[x, y] = 0 if (r + g + b) < 384 else 1
            else:
                best = 0
                bd = 10**9
                for k, (pr, pg, pb) in enumerate(PAL):
                    d = (r - pr) ** 2 + (g - pg) ** 2 + (b - pb) ** 2
                    if d < bd:
                        bd = d
                        best = k
                dst[x, y] = best
    return idx


def pack1(im):
    w, h = im.size
    hb = (h + 7) // 8
    px = im.load()
    out = []
    for u in range(w):
        for b in range(hb):
            v = 0
            for k in range(8):
                y = b * 8 + k
                if y < h and px[u, y]:
                    v |= 1 << k
            out.append(v)
    return w, h, hb, out


def pack2(im):
    w, h = im.size
    hb = (h + 3) // 4
    px = im.load()
    out = []
    for u in range(w):
        for b in range(hb):
            v = 0
            for k in range(4):
                y = b * 4 + k
                if y < h:
                    v |= (px[u, y] & 3) << (k * 2)
            out.append(v)
    return w, h, hb, out


def emit_array(f, name, data):
    f.write("static const uint8_t %s[%d] = {\n" % (name, len(data)))
    for i in range(0, len(data), 24):
        f.write("  " + ",".join("0x%02X" % b for b in data[i:i + 24]) + ",\n")
    f.write("};\n")


ap = argparse.ArgumentParser()
ap.add_argument("--logo", default=os.path.join(HERE, "splash_logo.svg"))
ap.add_argument("--logo-h", type=int, default=106)
ap.add_argument("--preview", default=None)
ap.add_argument("--out", default=os.path.join(HERE, "..", "firmware", "inc", "ble_splash_data.h"))
a = ap.parse_args()

MARGIN = 32
GAP = 26
has_logo = bool(a.logo and os.path.exists(a.logo))
logo = render_svg_logo(a.logo, a.logo_h) if has_logo else None

max_title_w = W_PANEL - 2 * MARGIN - (logo.width + GAP if logo is not None else 0)
title = split_title(max_title_w)

cy = H_PANEL // 2 - 12
if logo is not None:
    total_w = logo.width + GAP + title.width
    lx = (W_PANEL - total_w) // 2
    ly = cy - logo.height // 2
    tx = lx + logo.width + GAP
else:
    lx = ly = 0
    tx = (W_PANEL - title.width) // 2

ty = cy - title.height // 2

foot = render_foot(FOOT_TEXT, SUB_FONT, W_PANEL - 2 * MARGIN, 22)
fx = lx if logo is not None else tx
fy = H_PANEL - 20 - foot.height

if a.preview:
    rgb = Image.new("RGB", (W_PANEL, H_PANEL), PAL[0])
    rp = rgb.load()
    if logo is not None:
        lp = logo.load()
        for u in range(logo.width):
            for v in range(logo.height):
                rp[lx + u, ly + v] = PAL[lp[u, v]]
    tp = title.load()
    for u in range(title.width):
        for v in range(title.height):
            if tp[u, v]:
                rp[tx + u, ty + v] = PAL[1]
    fp = foot.load()
    for u in range(foot.width):
        for v in range(foot.height):
            if fp[u, v]:
                rp[fx + u, fy + v] = PAL[1]
    rgb.save(a.preview)

tw, th, thb, tdata = pack1(title)
fw_, fh, fhb, fdata = pack1(foot)

with open(a.out, "w") as f:
    f.write("/* GENERATED by tools/make_splash.py - do not edit. */\n")
    f.write("#ifndef BLE_SPLASH_DATA_H\n#define BLE_SPLASH_DATA_H\n#include <stdint.h>\n\n")
    if logo is not None:
        lw, lh, lhb, ldata = pack2(logo)
        for k, v in (("X", lx), ("Y", ly), ("W", lw), ("H", lh), ("HB", lhb)):
            f.write("#define SPL_LOGO_%s %d\n" % (k, v))
    for nm, (x, y, w, h, hb) in (("TITLE", (tx, ty, tw, th, thb)), ("FOOT", (fx, fy, fw_, fh, fhb))):
        f.write("#define SPL_%s_X %d\n#define SPL_%s_Y %d\n#define SPL_%s_W %d\n#define SPL_%s_H %d\n#define SPL_%s_HB %d\n" % (nm, x, nm, y, nm, w, nm, h, nm, hb))
    f.write("\n")
    if logo is not None:
        emit_array(f, "spl_logo", ldata)
    emit_array(f, "spl_title", tdata)
    emit_array(f, "spl_foot", fdata)
    f.write("\n#endif\n")

print("wrote", a.out, "title:", (tx, ty, tw, th), "logo:", (lx, ly, logo.size if logo else None), "foot:", (fx, fy, fw_, fh))
