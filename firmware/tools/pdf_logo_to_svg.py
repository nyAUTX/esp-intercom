#!/usr/bin/env python3
"""Turn the vector paths of a one-page logo PDF into a plain SVG (filled paths only).

Handles what logo exports from Illustrator contain: "q a b c d e f cm ... Q" translations,
path operators m/l/c/h, fill f/f*, and a CMYK fill colour (k). No third-party packages.

Usage:
    python tools/pdf_logo_to_svg.py <input.pdf> <output.svg>

Example (ÖBB logo for the detail view):
    python tools/pdf_logo_to_svg.py OeBB_cmyk_2019.pdf components/ui/assets/oebb_logo.svg
"""
import re
import sys
import zlib


def page_content(pdf):
    """Decompressed content stream of the first page and its MediaBox (w, h)."""
    box = re.search(rb"/MediaBox\s*\[\s*([\d.\-]+)\s+([\d.\-]+)\s+([\d.\-]+)\s+([\d.\-]+)\s*\]", pdf)
    x0, y0, x1, y1 = (float(v) for v in box.groups())
    ref = re.search(rb"/Contents\s+(\d+)\s+0\s+R", pdf).group(1)
    obj = pdf.index(ref + b" 0 obj")
    length = int(re.search(rb"/Length\s+(\d+)", pdf[obj:obj + 200]).group(1))
    start = pdf.index(b"stream", obj) + len(b"stream")
    while pdf[start:start + 1] in (b"\r", b"\n"):
        start += 1
    return zlib.decompress(pdf[start:start + length]).decode("latin-1"), x1 - x0, y1 - y0


def cmyk_to_hex(c, m, y, k):
    return "#%02X%02X%02X" % tuple(round(255 * (1 - v) * (1 - k)) for v in (c, m, y))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    content, w, h = page_content(open(sys.argv[1], "rb").read())
    toks = content.split()
    stack, nums, d, paths = [], [], [], []
    tx = ty = 0.0
    color = "#000000"

    def pt(x, y):  # PDF (y up, translated) -> SVG (y down)
        return "%.3f,%.3f" % (tx + x, h - (ty + y))

    for t in toks:
        if re.fullmatch(r"-?(\d+\.?\d*|\.\d+)", t):
            nums.append(float(t))
            continue
        if t == "q":
            stack.append((tx, ty))
        elif t == "Q":
            tx, ty = stack.pop() if stack else (0.0, 0.0)
        elif t == "cm":
            a, b, c, dd, e, f = nums[-6:]
            if (a, b, c, dd) != (1, 0, 0, 1):
                sys.exit("only translations are supported (cm %s)" % nums[-6:])
            tx, ty = tx + e, ty + f
        elif t == "k":
            color = cmyk_to_hex(*nums[-4:])
        elif t == "m":
            d.append("M" + pt(*nums[-2:]))
        elif t == "l":
            d.append("L" + pt(*nums[-2:]))
        elif t == "c":
            n = nums[-6:]
            d.append("C" + " ".join(pt(n[i], n[i + 1]) for i in (0, 2, 4)))
        elif t == "h":
            d.append("Z")
        elif t in ("f", "f*", "F"):
            if d:
                paths.append((" ".join(d), color, "evenodd" if t == "f*" else "nonzero"))
            d = []
        elif t in ("n", "re", "W"):
            d = [] if t == "n" else d  # clipping path: ignored
        nums = []

    with open(sys.argv[2], "w", encoding="utf-8", newline="\n") as f:
        f.write('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 %.3f %.3f">\n' % (w, h))
        for dd, col, rule in paths:
            f.write('  <path fill="%s" fill-rule="%s" d="%s"/>\n' % (col, rule, dd))
        f.write("</svg>\n")
    print("wrote %s: %d paths, %.1f x %.1f" % (sys.argv[2], len(paths), w, h))


if __name__ == "__main__":
    main()
