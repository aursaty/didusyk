#!/usr/bin/env python3
"""Rasterize the tea-type icons and the power-off scene into main/art.h.

The art uses the folk two-layer look of the TeaDB web icons, reduced to one
bit: the front shape is solid black, the darker offset copy behind it (the
shadow) becomes a 50 % checker dither, and darker marks drawn on top of the
front (details) become white.

Icons come from tools/art/tea_icons.json, an export of TEA_ICONS and
GABA_ICON in teadb/frontend/src/utils/teaIcons.ts. Re-export it when the web
icons change:

    cd teadb/frontend
    ./node_modules/.bin/esbuild src/utils/teaIcons.ts --format=esm --outfile=/tmp/teaIcons.mjs
    node -e "import('/tmp/teaIcons.mjs').then(m => require('fs').writeFileSync(
        '<reader>/tools/art/tea_icons.json',
        JSON.stringify({...m.TEA_ICONS, gaba: m.GABA_ICON}, null, 1)))"

Usage: python tools/generate_art.py [--preview out.png]
Needs Pillow and resvg-py (pip install resvg-py).
"""

import io
import json
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

import resvg_py
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
ART = ROOT / "tools" / "art"
OUTPUT = ROOT / "main" / "art.h"

ICON_SIZES = [40, 64, 128]
ICON_ORDER = ["white", "green", "yellow", "oolong", "red", "black", "sheng", "shu", "puerh",
              "dark", "herbal", "other", "gaba"]

SHADOW, FRONT, DETAIL, LIGHT = 1, 2, 3, 4


def luminance(color):
    color = color.lstrip("#")
    if len(color) == 3:
        color = "".join(c * 2 for c in color)
    r, g, b = (int(color[i:i + 2], 16) for i in (0, 2, 4))
    return 0.299 * r + 0.587 * g + 0.114 * b


def element_color(markup):
    found = re.findall(r'(?:fill|stroke)="(#[0-9A-Fa-f]{3,6})"', markup)
    return found[0] if found else None


def mask(markup, view_box, width, height, root_fill):
    """Coverage of `markup` (all paint forced black) as a 1-bit list of rows."""
    markup = re.sub(r'(fill|stroke)="#[0-9A-Fa-f]{3,6}"', r'\1="#000"', markup)
    svg = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
           f'viewBox="{view_box}" fill="{root_fill}">{markup}</svg>')
    png = resvg_py.svg_to_bytes(svg_string=svg, width=width, height=height)
    alpha = Image.open(io.BytesIO(bytes(png))).convert("RGBA").getchannel("A")
    return [[alpha.getpixel((x, y)) >= 128 for x in range(width)] for y in range(height)]


def compose(layers, view_box, width, height, root_fill="#000"):
    """Paints (kind, markup) layers in order; returns a 1-bit image (True = black).
    Web icons expect the root fill="none" of TeaTypeIcon.vue; the scene paints
    with the SVG default black."""
    state = [[0] * width for _ in range(height)]
    for kind, markup in layers:
        cover = mask(markup, view_box, width, height, root_fill)
        for y in range(height):
            for x in range(width):
                if cover[y][x]:
                    state[y][x] = kind
    image = []
    for y in range(height):
        row = []
        for x in range(width):
            s = state[y][x]
            row.append(s == FRONT or (s == SHADOW and (x + y) % 2 == 0) or
                       (s == LIGHT and x % 2 == 0 and y % 2 == 0))
        image.append(row)
    return image


def icon_layers(icon):
    """Splits a web icon into layers by colour: dark before the first light
    element is shadow, light is front, dark after it is detail."""
    ET.register_namespace("", "http://www.w3.org/2000/svg")
    root = ET.fromstring(f'<g xmlns="http://www.w3.org/2000/svg">{icon["body"]}</g>')
    parts = [ET.tostring(child, encoding="unicode") for child in root]
    parts = [re.sub(r'\s*xmlns(:\w+)?="[^"]*"', "", p) for p in parts]
    colors = [element_color(p) for p in parts]
    levels = [luminance(c) for c in colors if c]
    threshold = (max(levels) + min(levels)) / 2
    layers = []
    seen_front = False
    for markup, color in zip(parts, colors):
        light = color is not None and luminance(color) > threshold
        if light:
            seen_front = True
            layers.append((FRONT, markup))
        else:
            layers.append((DETAIL if seen_front else SHADOW, markup))
    return layers


def scene_layers(objects, dx=4, dy=4):
    """Objects are (fronts, details); each front gets an offset shadow copy."""
    layers = []
    for fronts, details in objects:
        for front in fronts:
            layers.append((SHADOW, f'<g transform="translate({dx} {dy})">{front}</g>'))
        for front in fronts:
            layers.append((FRONT, front))
        for detail in details:
            layers.append((DETAIL, detail))
    return layers


# Power-off scene, 400x240: a slim Zojirushi-style thermos (light: white body,
# outline, dither shading), a stack of books with a cup on top, and a gongfu
# set (gaiwan, fairness pitcher, two cups) on a slatted tea tray.
def stroke(markup, width=2.5):
    return markup.replace("/>", f' fill="none" stroke="#000" stroke-width="{width}"/>')


def steam(x, y, h=1.0, width=2.2):
    s = 10 * h
    return (f'<path d="M{x} {y}c-5-{s * 0.7:.1f} 5-{s:.1f} 0-{s * 1.7:.1f}s5-{s:.1f} 0-{s * 1.7:.1f}" '
            f'fill="none" stroke="#000" stroke-width="{width}" stroke-linecap="round"/>')


def poweroff_layers():
    def shadow(markup):
        return (SHADOW, f'<g transform="translate(4 4)">{markup}</g>')

    def obj(fronts, details=()):
        return [shadow(f) for f in fronts] + [(FRONT, f) for f in fronts] +             [(DETAIL, d) for d in details]

    layers = []
    # Backdrop: a round moon window behind the tea table.
    layers += [(FRONT, stroke('<circle cx="304" cy="78" r="50"/>', 2)),
               (LIGHT, '<path d="M304 28a50 50 0 0 1 0 100a41 50 0 0 0 0-100z"/>')]

    # Floor line that everything stands on, with a soft band under it.
    layers += [(FRONT, '<rect x="4" y="214" width="392" height="2.5"/>'),
               (LIGHT, '<rect x="4" y="217" width="392" height="6"/>')]

    # Thermos (Zojirushi-like): light capsule body, domed cap, one seam.
    body = '<rect x="20" y="74" width="40" height="140" rx="12"/>'
    cap = '<path d="M23 76V52Q23 38 40 38Q57 38 57 52V76Z"/>'
    layers += [shadow(body + cap), (DETAIL, body), (DETAIL, cap),
               (LIGHT, '<path d="M48 80h7v124q0 4-4 6h-3z"/>'),
               (LIGHT, '<path d="M48 44q6 3 6 10v20h-6z"/>'),
               (FRONT, stroke(body)), (FRONT, stroke(cap)),
               (FRONT, '<rect x="20" y="78" width="40" height="2.5"/>'),
               (FRONT, '<rect x="28" y="92" width="2.5" height="96" rx="1.2"/>')]

    def bands(x, y, w, h):  # spine bands near both ends
        return [f'<rect x="{x + 5}" y="{y}" width="2.5" height="{h}"/>',
                f'<rect x="{x + 10}" y="{y}" width="1.5" height="{h}"/>',
                f'<rect x="{x + w - 11.5}" y="{y}" width="1.5" height="{h}"/>',
                f'<rect x="{x + w - 7.5}" y="{y}" width="2.5" height="{h}"/>']

    # Two books, the upper one set back, and a cup on top.
    layers += obj(['<rect x="74" y="191" width="122" height="23" rx="3"/>'],
                  bands(74, 191, 122, 23) + ['<rect x="117" y="197" width="36" height="11" rx="2"/>'])
    layers += obj(['<rect x="81" y="171" width="104" height="19" rx="3"/>'],
                  bands(81, 171, 104, 19) +
                  ['<rect x="106" y="177" width="54" height="2.5"/>',
                   '<rect x="113" y="182" width="40" height="2.5"/>'])
    # Reading glasses resting on the books: two lenses, a bridge, temples.
    lenses = '<circle cx="118" cy="160" r="9"/><circle cx="146" cy="160" r="9"/>'
    layers += [shadow(lenses), (DETAIL, lenses),
               (LIGHT, '<path d="M121 153a8 8 0 0 1 4 9h-4z"/><path d="M149 153a8 8 0 0 1 4 9h-4z"/>'),
               (FRONT, stroke(lenses, 2.5)),
               (FRONT, '<path d="M126 158Q132 153 138 158" fill="none" stroke="#000" stroke-width="2.5"/>'),
               (FRONT, '<path d="M109 158L100 168M155 158L166 168" fill="none" stroke="#000" '
                       'stroke-width="2.5" stroke-linecap="round"/>')]

    # Craft tea table: thick wooden top with grain, short stout tapered legs.
    top = '<rect x="206" y="179" width="190" height="16" rx="5"/>'
    legs = [f'<path d="M{x} 194H{x + 15.5}L{x + 12.5} 214H{x + 3}Z"/>' for x in (215, 293, 371)]
    layers += obj([top] + legs,
                  ['<path d="M214 186C240 183 262 190 290 186S346 182 388 187" fill="none" '
                   'stroke="#000" stroke-width="1.5"/>',
                   '<path d="M220 191C250 189 280 193 316 190S360 188 384 191" fill="none" '
                   'stroke="#000" stroke-width="1.2"/>',
                   '<rect x="210" y="181" width="182" height="1.5"/>'] +
                  [f'<rect x="{x + 7}" y="199" width="1.5" height="10"/>' for x in (215, 293, 371)])
    # Gaiwan: saucer, bowl, lid and knob
    layers += obj(['<ellipse cx="236" cy="175" rx="23" ry="4.5"/>',
                   '<path d="M216 147Q219 172 231 172H241Q253 172 256 147Z"/>',
                   '<ellipse cx="236" cy="144" rx="22" ry="5"/>',
                   '<rect x="231" y="133" width="10" height="8" rx="3"/>'],
                  ['<rect x="218" y="153" width="36" height="3"/>',
                   '<ellipse cx="236" cy="175" rx="15" ry="1.4"/>'])
    # Fairness pitcher with a spout
    layers += obj(['<path d="M268 139H300Q304 160 297 177H271Q263 160 268 139Z"/>',
                   '<path d="M298 139L309 134L300 148Z"/>'],
                  ['<rect x="270" y="144" width="29" height="3"/>',
                   '<rect x="274" y="153" width="4" height="17" rx="2"/>'])
    # Three pialas together
    for cx in (329, 352, 375):
        layers += obj([f'<path d="M{cx - 11} 159Q{cx - 10} 175 {cx} 175Q{cx + 10} 175 {cx + 11} 159Z"/>',
                       f'<rect x="{cx - 5}" y="173" width="10" height="6" rx="1"/>'],
                      [f'<ellipse cx="{cx}" cy="162" rx="8" ry="1.5"/>'])
    layers += [(FRONT, steam(230, 125, 1.1, 2.5)), (FRONT, steam(243, 123, 1.1, 2.5)),
               (FRONT, steam(329, 151, 0.8)), (FRONT, steam(352, 150, 0.8)),
               (FRONT, steam(375, 151, 0.8))]
    return layers


# Home-screen app icons, drawn on a 72x72 grid in the same style.
def app_icon_layers(name):
    if name == "reader":  # open book with lines of text
        objects = [(
            ['<path d="M6 18Q20 11 35 17V60Q20 54 6 60Z"/>',
             '<path d="M37 17Q52 11 66 18V60Q52 54 37 60Z"/>'],
            [f'<rect x="11" y="{y}" width="19" height="2.5" transform="skewY(-8) translate(0 {4 + (y - 24) * 0.0})"/>'
             for y in (28, 35, 42, 49)] +
            [f'<rect x="42" y="{y}" width="19" height="2.5" transform="skewY(8) translate(0 -4)"/>'
             for y in (24, 31, 38, 45)],
        )]
        return scene_layers(objects, 2, 2)
    if name == "tea":  # gaiwan on its saucer, with steam
        objects = [(
            ['<ellipse cx="36" cy="62" rx="27" ry="5"/>',
             '<path d="M13 34Q16 59 30 59H42Q56 59 59 34Z"/>',
             '<ellipse cx="36" cy="32" rx="26" ry="6"/>',
             '<rect x="30" y="19" width="12" height="10" rx="3"/>'],
            ['<rect x="15" y="40" width="42" height="3"/>',
             '<ellipse cx="36" cy="62" rx="17" ry="1.5"/>'],
        )]
        steam = ['<path d="M28 14c-4-5 4-7 0-12" fill="none" stroke="#000" stroke-width="2.5" stroke-linecap="round"/>',
                 '<path d="M44 14c-4-5 4-7 0-12" fill="none" stroke="#000" stroke-width="2.5" stroke-linecap="round"/>']
        return scene_layers(objects, 2, 2) + [(FRONT, x) for x in steam]
    if name == "kalaha":  # board with two stores and two rows of pits, a few stones
        pits = [(x, y) for y in (29, 45) for x in (22.5, 31.5, 40.5, 49.5)]
        objects = [(
            ['<rect x="3" y="17" width="66" height="40" rx="14"/>'],
            ['<ellipse cx="11" cy="37" rx="4.5" ry="13"/>', '<ellipse cx="61" cy="37" rx="4.5" ry="13"/>'] +
            [f'<circle cx="{x}" cy="{y}" r="3.4"/>' for x, y in pits],
        )]
        stones = ['<circle cx="11" cy="33" r="1.6"/>', '<circle cx="11" cy="39" r="1.6"/>',
                  '<circle cx="61" cy="36" r="1.6"/>'] +                  [f'<circle cx="{x}" cy="{y}" r="1.6"/>' for x, y in pits[1:7:2]]
        return scene_layers(objects, 2, 2) + [(FRONT, x) for x in stones]
    if name == "routes":  # trolleybus side view with its two poles
        objects = [(
            ['<rect x="5" y="24" width="62" height="30" rx="6"/>',
             '<circle cx="19" cy="56" r="7"/>', '<circle cx="53" cy="56" r="7"/>'],
            [f'<rect x="{x}" y="29" width="9" height="10" rx="1.5"/>' for x in (11, 23, 35, 47)] +
            ['<rect x="58" y="29" width="5" height="18" rx="1"/>',
             '<rect x="5" y="44" width="50" height="2"/>',
             '<circle cx="19" cy="56" r="2.5"/>', '<circle cx="53" cy="56" r="2.5"/>'],
        )]
        poles = ['<path d="M24 24L50 6M32 24L58 6" fill="none" stroke="#000" stroke-width="2.5" '
                 'stroke-linecap="round"/>',
                 '<rect x="2" y="5" width="68" height="2"/>']
        return [(FRONT, p) for p in poles] + scene_layers(objects, 2, 2)
    if name == "cards":  # a flashcard with a word and lines, on an outlined card behind it
        back = ('<rect x="8" y="10" width="40" height="50" rx="5" transform="rotate(-10 28 35)" '
                'fill="none" stroke="#000" stroke-width="3"/>')
        halo = '<rect x="19" y="8" width="45" height="55" rx="7" transform="rotate(7 41 35)"/>'
        card = '<rect x="21" y="10" width="41" height="51" rx="5" transform="rotate(7 41 35)"/>'
        marks = ['<rect x="27" y="22" width="25" height="6" rx="1.5"/>',
                 '<rect x="27" y="36" width="29" height="2.5"/>',
                 '<rect x="27" y="44" width="22" height="2.5"/>']
        details = [f'<g transform="rotate(7 41 35)">{m}</g>' for m in marks]
        return [(FRONT, back), (DETAIL, halo)] + scene_layers([([card], details)], 2, 2)
    raise ValueError(name)


APP_ICONS = ["reader", "tea", "kalaha", "routes", "cards"]


def pack(image):
    height, width = len(image), len(image[0])
    stride = (width + 7) // 8
    data = bytearray(stride * height)
    for y in range(height):
        for x in range(width):
            if image[y][x]:
                data[y * stride + x // 8] |= 0x80 >> (x & 7)
    return bytes(data)


def emit(name, image):
    data = pack(image)
    lines = [f"inline constexpr uint8_t {name}Bits[] = {{"]
    for i in range(0, len(data), 24):
        lines.append("    " + ", ".join(f"0x{v:02x}" for v in data[i:i + 24]) + ",")
    lines.append("};")
    lines.append(f"inline constexpr ArtImage {name} = {{{len(image[0])}, {len(image)}, {name}Bits}};")
    return lines


def main():
    icons = json.loads((ART / "tea_icons.json").read_text(encoding="utf-8"))
    images = {}
    for size in ICON_SIZES:
        for key in ICON_ORDER:
            icon = icons[key]
            images[(key, size)] = compose(icon_layers(icon), icon["viewBox"], size, size, "none")
    poweroff = compose(poweroff_layers(), "0 0 400 240", 400, 240)
    apps = {name: compose(app_icon_layers(name), "0 0 72 72", 72, 72) for name in APP_ICONS}

    out = [
        "// Generated by tools/generate_art.py. Do not edit.",
        "// Tea-type icons adapted from TeaDB (frontend/src/utils/teaIcons.ts).",
        "#ifndef READER_ART_H_",
        "#define READER_ART_H_",
        "",
        "#include <cstdint>",
        "",
        "// 1-bit image, rows of (width + 7) / 8 bytes, MSB first, 1 = black ink.",
        "struct ArtImage {",
        "    uint16_t width;",
        "    uint16_t height;",
        "    const uint8_t* bits;",
        "};",
        "",
        "// Order of the icon tables below.",
        "enum class TeaIcon : uint8_t {",
    ]
    out += [f"    k{key.capitalize()}," for key in ICON_ORDER]
    out += ["    kCount,", "};", ""]
    for size in ICON_SIZES:
        names = []
        for key in ICON_ORDER:
            name = f"kIcon{key.capitalize()}{size}"
            names.append(name)
            out += emit(name, images[(key, size)])
        out.append(f"inline constexpr const ArtImage* kTeaIcons{size}[] = {{")
        out.append("    " + ", ".join(f"&{n}" for n in names) + ",")
        out += ["};", ""]
    out += emit("kPowerOffArt", poweroff)
    for name in APP_ICONS:
        out += emit(f"kApp{name.capitalize()}", apps[name])
    out += ["", "#endif  // READER_ART_H_", ""]
    OUTPUT.write_text("\n".join(out), encoding="utf-8")
    print(f"wrote {OUTPUT}")

    if len(sys.argv) == 3 and sys.argv[1] == "--preview":
        width = max(400, 7 * 132)
        sheet = Image.new("1", (width, 250 + 2 * 46 + 2 * 70 + 2 * 134), 1)

        def paste(image, ox, oy):
            for y, row in enumerate(image):
                for x, black in enumerate(row):
                    if black:
                        sheet.putpixel((ox + x, oy + y), 0)

        paste(poweroff, 0, 0)
        for i, name in enumerate(APP_ICONS):
            paste(apps[name], 420 + i * 80, 20)
        y = 250
        for size in ICON_SIZES:
            per_row = 7
            for i, key in enumerate(ICON_ORDER):
                paste(images[(key, size)], (i % per_row) * (size + 4),
                      y + (i // per_row) * (size + 6))
            y += 2 * (size + 6)
        sheet = sheet.resize((sheet.width * 2, sheet.height * 2), Image.NEAREST)
        sheet.save(sys.argv[2])
        print(f"wrote {sys.argv[2]}")


if __name__ == "__main__":
    main()
