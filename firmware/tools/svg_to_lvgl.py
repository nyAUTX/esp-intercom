#!/usr/bin/env python3
"""Rasterise a simple SVG (circles, polygons and filled paths with M/L/H/V/C/Z commands)
into an LVGL 9 ARGB8888 image descriptor (C source). No third-party packages.

Usage:
    python svg_to_lvgl.py <input.svg> <size_px> <c_symbol> <output.c> [options]

    size_px      square output of this size, or the height with --height
    --height     size_px is the height; the width follows the aspect ratio
    --only HEX   draw only shapes with this fill colour (e.g. FFFFFF: the white lettering)
    --crop       crop to the drawn shapes instead of the SVG's viewBox
    --png FILE   also write a PNG preview

Examples:
    python tools/svg_to_lvgl.py components/ui/assets/S-Bahn_Austria.svg 80 img_sbahn_80 components/ui/img_sbahn_80.c
    python tools/svg_to_lvgl.py components/ui/assets/wien_u1.svg 40 img_u1_text components/ui/img_u1_text.c \\
        --height --only FFFFFF --crop
"""
import argparse
import math
import re
import struct
import xml.etree.ElementTree as ET
import zlib

SS = 8          # supersampling per axis (8x8 = 64 samples per pixel)
BEZIER_STEPS = 24


def parse_color(style, attrib):
    m = re.search(r"fill:\s*#([0-9a-fA-F]{6})", style or "")
    hexv = m.group(1) if m else (attrib.get("fill", "#000000").lstrip("#"))
    return tuple(int(hexv[i:i + 2], 16) for i in (0, 2, 4))


def tokenize(d):
    return re.findall(r"[MmLlHhVvCcZz]|-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", d)


def path_to_polygons(d):
    toks = tokenize(d)
    polys, cur = [], []
    x = y = 0.0
    start = (0.0, 0.0)
    cmd = None
    i = 0

    def num():
        nonlocal i
        v = float(toks[i])
        i += 1
        return v

    while i < len(toks):
        t = toks[i]
        if re.match(r"[A-Za-z]", t):
            cmd = t
            i += 1
            if cmd in "Zz":
                if cur:
                    polys.append(cur)
                cur = []
                x, y = start
                continue
        rel = cmd.islower()
        c = cmd.upper()
        if c == "M":
            nx, ny = num(), num()
            x, y = (x + nx, y + ny) if rel else (nx, ny)
            if cur:
                polys.append(cur)
            cur = [(x, y)]
            start = (x, y)
            cmd = "l" if rel else "L"  # subsequent pairs are line-tos
        elif c == "L":
            nx, ny = num(), num()
            x, y = (x + nx, y + ny) if rel else (nx, ny)
            cur.append((x, y))
        elif c == "H":
            nx = num()
            x = x + nx if rel else nx
            cur.append((x, y))
        elif c == "V":
            ny = num()
            y = y + ny if rel else ny
            cur.append((x, y))
        elif c == "C":
            p = [num() for _ in range(6)]
            if rel:
                p = [p[0] + x, p[1] + y, p[2] + x, p[3] + y, p[4] + x, p[5] + y]
            x0, y0 = x, y
            for s in range(1, BEZIER_STEPS + 1):
                tt = s / BEZIER_STEPS
                mt = 1 - tt
                bx = mt ** 3 * x0 + 3 * mt * mt * tt * p[0] + 3 * mt * tt * tt * p[2] + tt ** 3 * p[4]
                by = mt ** 3 * y0 + 3 * mt * mt * tt * p[1] + 3 * mt * tt * tt * p[3] + tt ** 3 * p[5]
                cur.append((bx, by))
            x, y = p[4], p[5]
        else:
            raise ValueError("unsupported path command: " + cmd)
    if cur:
        polys.append(cur)
    return polys


def circle_polygon(cx, cy, r, n=360):
    return [[(cx + r * math.cos(2 * math.pi * k / n), cy + r * math.sin(2 * math.pi * k / n)) for k in range(n)]]


def coverage(polys, w, h, scale, ox, oy, evenodd):
    """Per-pixel coverage (0..1) with SSxSS samples; non-zero winding unless evenodd."""
    cov = [0.0] * (w * h)
    edges = []
    for poly in polys:
        n = len(poly)
        for k in range(n):
            (x0, y0), (x1, y1) = poly[k], poly[(k + 1) % n]
            edges.append(((x0 - ox) * scale, (y0 - oy) * scale, (x1 - ox) * scale, (y1 - oy) * scale))
    subw, subh = w * SS, h * SS
    inv = 1.0 / (SS * SS)
    for sy in range(subh):
        yc = (sy + 0.5) / SS
        xs = []
        for (x0, y0, x1, y1) in edges:
            if (y0 <= yc < y1) or (y1 <= yc < y0):
                xi = x0 + (yc - y0) * (x1 - x0) / (y1 - y0)
                xs.append((xi, 1 if y1 > y0 else -1))
        if not xs:
            continue
        xs.sort()
        wind = 0
        row = (sy // SS) * w
        for j in range(len(xs) - 1):
            wind = wind + 1 if evenodd else wind + xs[j][1]
            if (wind % 2 == 0) if evenodd else (wind == 0):
                continue
            a = max(0, int(math.ceil(xs[j][0] * SS - 0.5)))
            b = min(subw, int(math.ceil(xs[j + 1][0] * SS - 0.5)))
            for sx in range(a, b):
                cov[row + sx // SS] += inv
    return [min(1.0, c) for c in cov]


def shapes(root, vb, only):
    """(polygons in viewBox coordinates, rgb, evenodd) for every drawn element."""
    out = []
    for el in root.iter():
        tag = el.tag.split("}")[-1]
        style = el.attrib.get("style", "")
        if tag == "circle":
            polys = circle_polygon(float(el.attrib["cx"]), float(el.attrib["cy"]), float(el.attrib["r"]))
        elif tag == "path":
            polys = path_to_polygons(el.attrib["d"])
        elif tag == "polygon":
            v = [float(n) for n in re.findall(r"-?(?:\d+\.?\d*|\.\d+)", el.attrib["points"])]
            polys = [list(zip(v[0::2], v[1::2]))]
        else:
            continue
        rgb = parse_color(style, el.attrib)
        if only and rgb != only:
            continue
        evenodd = "evenodd" in (el.attrib.get("fill-rule", "") + style)
        out.append((polys, rgb, evenodd))
    return out


def write_png(path, w, h, rgba):
    raw = b"".join(b"\x00" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("size", type=int)
    ap.add_argument("sym")
    ap.add_argument("out")
    ap.add_argument("--height", action="store_true")
    ap.add_argument("--only")
    ap.add_argument("--crop", action="store_true")
    ap.add_argument("--png")
    args = ap.parse_args()

    root = ET.parse(args.src).getroot()
    vb = [float(v) for v in root.attrib["viewBox"].replace(",", " ").split()]
    only = tuple(int(args.only[i:i + 2], 16) for i in (0, 2, 4)) if args.only else None
    items = shapes(root, vb, only)
    if not items:
        raise SystemExit("nothing to draw")

    # Area to render: the viewBox, or the bounding box of what is drawn.
    if args.crop:
        pts = [p for polys, _, _ in items for poly in polys for p in poly]
        x0, y0 = min(p[0] for p in pts), min(p[1] for p in pts)
        bw, bh = max(p[0] for p in pts) - x0, max(p[1] for p in pts) - y0
    else:
        x0, y0, bw, bh = vb
    if args.height:
        h = args.size
        scale = h / bh
        w = max(1, round(bw * scale))
    else:
        w = h = args.size
        scale = args.size / max(bw, bh)

    # Premultiplied RGBA accumulation, painted in document order ("over").
    acc = [[0.0, 0.0, 0.0, 0.0] for _ in range(w * h)]
    for polys, rgb, evenodd in items:
        cov = coverage(polys, w, h, scale, x0, y0, evenodd)
        for k, a in enumerate(cov):
            if a <= 0:
                continue
            px = acc[k]
            for ch in range(3):
                px[ch] = rgb[ch] / 255.0 * a + px[ch] * (1 - a)
            px[3] = a + px[3] * (1 - a)

    data, rgba = bytearray(), bytearray()
    for r, g, b, a in acc:
        if a > 0:
            r, g, b = r / a, g / a, b / a  # un-premultiply
        px = (round(r * 255), round(g * 255), round(b * 255), round(a * 255))
        data += bytes((px[2], px[1], px[0], px[3]))  # LVGL ARGB8888 = BGRA
        rgba += bytes(px)
    if args.png:
        write_png(args.png, w, h, rgba)

    lines = [", ".join("0x%02x" % v for v in data[i:i + 16]) for i in range(0, len(data), 16)]
    with open(args.out, "w", encoding="ascii", newline="\n") as f:
        f.write("// Generated by tools/svg_to_lvgl.py from %s - do not edit.\n" %
                args.src.replace("\\", "/").split("/")[-1])
        f.write('#include "lvgl.h"\n\n')
        f.write("static const uint8_t %s_map[] = {\n    %s\n};\n\n" % (args.sym, ",\n    ".join(lines)))
        f.write("const lv_image_dsc_t %s = {\n" % args.sym)
        f.write("    .header = {\n")
        f.write("        .magic = LV_IMAGE_HEADER_MAGIC,\n")
        f.write("        .cf = LV_COLOR_FORMAT_ARGB8888,\n")
        f.write("        .w = %d,\n        .h = %d,\n        .stride = %d,\n" % (w, h, w * 4))
        f.write("    },\n")
        f.write("    .data_size = sizeof(%s_map),\n" % args.sym)
        f.write("    .data = %s_map,\n};\n" % args.sym)
    print("wrote %s (%dx%d)" % (args.out, w, h))


if __name__ == "__main__":
    main()
