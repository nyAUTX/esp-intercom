#!/usr/bin/env python3
"""Rasterise a simple SVG (circles + filled paths with M/L/H/V/C/Z commands)
into an LVGL 9 ARGB8888 image descriptor (C source). No third-party packages.

Usage:
    python svg_to_lvgl.py <input.svg> <size_px> <c_symbol> <output.c>

Example (S-Bahn logo for the departure board):
    python tools/svg_to_lvgl.py components/ui/assets/S-Bahn_Austria.svg 80 img_sbahn_80 components/ui/img_sbahn_80.c
"""
import math
import re
import sys
import xml.etree.ElementTree as ET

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


def coverage(polys, size, scale):
    """Per-pixel coverage (0..1) using non-zero winding with SSxSS samples."""
    cov = [0.0] * (size * size)
    edges = []
    for poly in polys:
        n = len(poly)
        for k in range(n):
            (x0, y0), (x1, y1) = poly[k], poly[(k + 1) % n]
            edges.append((x0 * scale, y0 * scale, x1 * scale, y1 * scale))
    sub = size * SS
    inv = 1.0 / (SS * SS)
    for sy in range(sub):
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
        row = (sy // SS) * size
        for j in range(len(xs) - 1):
            wind += xs[j][1]
            if wind == 0:
                continue
            a = max(0, int(math.ceil(xs[j][0] * SS - 0.5)))
            b = min(sub, int(math.ceil(xs[j + 1][0] * SS - 0.5)))
            for sx in range(a, b):
                cov[row + sx // SS] += inv
    return [min(1.0, c) for c in cov]


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    src, size, sym, out = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    root = ET.parse(src).getroot()
    vb = [float(v) for v in root.attrib["viewBox"].replace(",", " ").split()]
    scale = size / max(vb[2], vb[3])

    # Premultiplied RGBA accumulation, painted in document order ("over").
    acc = [[0.0, 0.0, 0.0, 0.0] for _ in range(size * size)]
    for el in root.iter():
        tag = el.tag.split("}")[-1]
        style = el.attrib.get("style", "")
        if tag == "circle":
            polys = circle_polygon(float(el.attrib["cx"]) - vb[0], float(el.attrib["cy"]) - vb[1],
                                   float(el.attrib["r"]))
        elif tag == "path":
            polys = [[(px - vb[0], py - vb[1]) for (px, py) in p] for p in path_to_polygons(el.attrib["d"])]
        else:
            continue
        rgb = parse_color(style, el.attrib)
        cov = coverage(polys, size, scale)
        for k, a in enumerate(cov):
            if a <= 0:
                continue
            px = acc[k]
            for ch in range(3):
                px[ch] = rgb[ch] / 255.0 * a + px[ch] * (1 - a)
            px[3] = a + px[3] * (1 - a)

    data = bytearray()
    for r, g, b, a in acc:
        if a > 0:
            r, g, b = r / a, g / a, b / a  # un-premultiply
        data += bytes((round(b * 255), round(g * 255), round(r * 255), round(a * 255)))  # LVGL ARGB8888 = BGRA

    lines = [", ".join("0x%02x" % v for v in data[i:i + 16]) for i in range(0, len(data), 16)]
    with open(out, "w", encoding="ascii", newline="\n") as f:
        f.write("// Generated by tools/svg_to_lvgl.py from %s - do not edit.\n" % src.replace("\\", "/").split("/")[-1])
        f.write('#include "lvgl.h"\n\n')
        f.write("static const uint8_t %s_map[] = {\n    %s\n};\n\n" % (sym, ",\n    ".join(lines)))
        f.write("const lv_image_dsc_t %s = {\n" % sym)
        f.write("    .header = {\n")
        f.write("        .magic = LV_IMAGE_HEADER_MAGIC,\n")
        f.write("        .cf = LV_COLOR_FORMAT_ARGB8888,\n")
        f.write("        .w = %d,\n        .h = %d,\n        .stride = %d,\n" % (size, size, size * 4))
        f.write("    },\n")
        f.write("    .data_size = sizeof(%s_map),\n" % sym)
        f.write("    .data = %s_map,\n};\n" % sym)
    print("wrote %s (%dx%d)" % (out, size, size))


if __name__ == "__main__":
    main()
