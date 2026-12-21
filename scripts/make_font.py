#!/usr/bin/env python3
"""Builds src/font_latin.h: the UI's 8x16 font with Latin accented letters, in the same look as today's.

Source: the IBM VGA 8x16 glyphs M5GFX ships as AsciiFont8x16 (code page 437). Its accented letters (e acute,
c cedilla, n tilde, u umlaut...), Greek and symbols are mapped to Unicode as they are; the rest of Latin-1 and
Latin Extended-A (Portuguese a/o tilde, Polish, Czech, Romanian...) is composed from the base letter and an
accent drawn in the same style. Output is an LovyanGFX BDFfont (every glyph 8x16, 16 bytes, sorted index).

Usage: make_font.py [path/to/Ascii8x16.h]   (default: the copy PlatformIO downloaded)
"""
import glob
import re
import sys
import unicodedata

src = sys.argv[1] if len(sys.argv) > 1 else sorted(glob.glob(".pio/libdeps/*/M5GFX*/src/lgfx/Fonts/Ascii8x16.h"))[0]
data = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", open(src).read())]
assert len(data) == 256 * 16, f"{src}: expected 256 glyphs"
VGA = [data[i * 16:(i + 1) * 16] for i in range(256)]

# code page 437 bytes 0x80-0xFF in Unicode
CP437_HIGH = ("ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌"
              "█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u00a0")
glyphs = {}
for c in range(0x20, 0x7F):
    glyphs[c] = VGA[c]
for i, ch in enumerate(CP437_HIGH):
    glyphs.setdefault(ord(ch), VGA[0x80 + i])
glyphs[0x2022] = VGA[0x07]   # bullet
glyphs[0x2302] = VGA[0x7F]

# accents: rows 1-3 above a lowercase letter, rows 0-1 above a capital (the capital moves down a row)
ABOVE = {   # name: (lowercase rows 1-3, capital rows 0-1)
    "ACUTE": ([0x0C, 0x18, 0x30], [0x0C, 0x18]),
    "GRAVE": ([0x60, 0x30, 0x18], [0x30, 0x18]),
    "CIRCUMFLEX": ([0x10, 0x38, 0x6C], [0x38, 0x6C]),
    "CARON": ([0x6C, 0x38, 0x10], [0x6C, 0x38]),
    "TILDE": ([0x00, 0x76, 0xDC], [0x76, 0xDC]),
    "DIAERESIS": ([0x00, 0x6C, 0x00], [0x6C, 0x00]),
    "MACRON": ([0x00, 0x7C, 0x00], [0x7C, 0x00]),
    "BREVE": ([0x00, 0x6C, 0x38], [0x6C, 0x38]),
    "DOT ABOVE": ([0x00, 0x18, 0x00], [0x18, 0x00]),
    "RING ABOVE": ([0x38, 0x6C, 0x38], [0x38, 0x38]),
    "DOUBLE ACUTE": ([0x36, 0x6C, 0xD8], [0x36, 0x6C]),
}
BELOW = {   # rows 12-14
    "CEDILLA": [0x18, 0x0C, 0x78],
    "OGONEK": [0x0C, 0x18, 0x0E],
    "COMMA BELOW": [0x18, 0x18, 0x30],
}

def lower_body(g):   # rows 0-4 clear: an x-height letter
    return not any(g[0:5])

def compose(base, above=None, below=None):
    g = list(VGA[ord(base)])
    if base in "ij" and above:   # the accent replaces the dot
        g[0:5] = [0] * 5
    if above:
        low, cap = ABOVE[above]
        if lower_body(g):
            for r, v in enumerate(low):
                g[1 + r] |= v
        else:   # capital or ascender (rows 2-11): squeeze it into rows 3-11 by dropping its most redundant
            # middle row (the one closest to its neighbours), then the accent goes in rows 0-1
            body = g[2:12]
            cost = lambda i: bin(body[i] ^ body[i - 1]).count("1") + bin(body[i] ^ body[i + 1]).count("1")
            del body[min(range(1, 9), key=cost)]
            g = [cap[0], cap[1], 0] + body + g[12:]
    if below:
        for r, v in enumerate(BELOW[below]):
            g[12 + r] |= v
    return g

for cp in list(range(0xA0, 0x180)) + [0x218, 0x219, 0x21A, 0x21B]:
    if cp in glyphs:
        continue
    d = unicodedata.decomposition(chr(cp)).split()
    if len(d) != 2 or d[0].startswith("<"):
        continue
    base, mark = chr(int(d[0], 16)), unicodedata.name(chr(int(d[1], 16))).replace("COMBINING ", "").replace(" ACCENT", "")
    if mark in ABOVE:
        glyphs[cp] = compose(base, above=mark)
    elif mark in BELOW:
        glyphs[cp] = compose(base, below=mark)
    elif mark == "OGONEK":
        glyphs[cp] = compose(base, below="OGONEK")

def overlay(base, rows):   # base letter with extra pixels (strokes, middle dots)
    g = list(VGA[ord(base)])
    for r, v in rows.items():
        g[r] |= v
    return g

def strip(base, rows):
    g = list(VGA[ord(base)])
    for r in rows:
        g[r] = 0
    return g

def slash(base, top, bottom):   # a diagonal from the bottom left to the top right across the letter
    g = list(VGA[ord(base)])
    for r in range(top, bottom + 1):
        g[r] |= 0x80 >> (7 * (bottom - r) // (bottom - top))
    return g

glyphs.update({
    0x00A4: [0, 0, 0, 0, 0x66, 0x3C, 0x66, 0x66, 0x3C, 0x66, 0, 0, 0, 0, 0, 0],                 # currency
    0x00A6: strip("|", [7]), 0x00A7: VGA[0x15], 0x00B6: VGA[0x14],                           # broken bar, section, pilcrow
    0x00A8: [0, 0x6C] + [0] * 14, 0x00B4: [0, 0x0C, 0x18] + [0] * 13, 0x00AF: [0, 0x7C] + [0] * 14,
    0x00B8: [0] * 12 + [0x18, 0x0C, 0x78, 0],                                               # cedilla
    0x00A9: [0, 0, 0x7C, 0x82, 0x9A, 0xA2, 0xA2, 0xA2, 0x9A, 0x82, 0x7C, 0, 0, 0, 0, 0],      # (c)
    0x00AE: [0, 0, 0x7C, 0x82, 0xB2, 0xAA, 0xB2, 0xAA, 0xAA, 0x82, 0x7C, 0, 0, 0, 0, 0],      # (R)
    0x00B9: [0, 0x30, 0x70, 0x30, 0x30, 0x78] + [0] * 10,                                     # superscript 1
    0x00B3: [0, 0x70, 0x18, 0x30, 0x18, 0x70] + [0] * 10,                                     # superscript 3
    0x00BE: [0, 0xE0, 0x30, 0x60, 0x32, 0xE6, 0x0C, 0x18, 0x30, 0x66, 0xCE, 0x9A, 0x3F, 0x06, 0x06, 0],   # 3/4
    0x00D7: [0, 0, 0, 0, 0, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0, 0, 0, 0, 0, 0],                 # times
    0x00D8: slash("O", 2, 11), 0x00F8: slash("o", 5, 11),                                   # O/o with stroke
    0x00D0: overlay("D", {6: 0xF0}),                                                         # Eth
    0x00F0: [0, 0, 0x6C, 0x38, 0x6C, 0x06, 0x7E, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0, 0, 0, 0],   # eth
    0x00DE: [0, 0, 0xF0, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x7C, 0x60, 0x60, 0xF0, 0, 0, 0, 0],   # Thorn
    0x00FE: [0, 0, 0xE0, 0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x7C, 0x60, 0x60, 0xF0, 0, 0],   # thorn
    0x0110: overlay("D", {6: 0xF0}), 0x0111: overlay("d", {3: 0x1E}),     # D/d with stroke
    0x0126: overlay("H", {4: 0xFF}), 0x0127: overlay("h", {3: 0xF0}),     # H/h with stroke
    0x0141: overlay("L", {6: 0x18, 7: 0xC0}), 0x0142: overlay("l", {6: 0x0C, 7: 0x30}),   # Polish L/l
    0x013F: overlay("L", {7: 0x06}), 0x0140: overlay("l", {7: 0x03}),     # L/l with middle dot
    0x0166: overlay("T", {7: 0x3C}), 0x0167: overlay("t", {7: 0x7C}),     # T/t with stroke
    0x0131: strip("i", range(0, 5)),                                      # dotless i
    0x0138: strip("k", range(0, 5)),                                      # kra
    0x0149: overlay("n", {2: 0xC0, 3: 0x40, 4: 0x80}),                    # 'n
    0x014B: overlay("n", {12: 0x06, 13: 0x0C}), 0x014A: overlay("N", {12: 0x06, 13: 0x0C}),   # eng
    0x0152: [0, 0, 0x7E, 0xD0, 0x90, 0x90, 0x9C, 0x90, 0x90, 0x90, 0xD0, 0x7E, 0, 0, 0, 0],   # OE
    0x0153: [0, 0, 0, 0, 0, 0x6C, 0x92, 0x92, 0x9E, 0x90, 0x92, 0x6C, 0, 0, 0, 0],             # oe
    0x0132: [0, 0, 0xEE, 0x44, 0x44, 0x44, 0x44, 0x44, 0x54, 0x54, 0xE8, 0, 0, 0, 0, 0],       # IJ
    0x0133: [0, 0, 0x22, 0x00, 0x00, 0x66, 0x22, 0x22, 0x22, 0x22, 0x72, 0x02, 0x22, 0x1C, 0, 0],   # ij
    0x017F: [0, 0, 0x1C, 0x36, 0x30, 0x30, 0x70, 0x30, 0x30, 0x30, 0x30, 0x78, 0, 0, 0, 0],   # long s
    0x2018: VGA[0x60], 0x2019: VGA[0x27], 0x201A: VGA[0x2C], 0x201C: VGA[0x22], 0x201D: VGA[0x22],
    0x2013: VGA[0x2D], 0x2014: [0] * 7 + [0xFF] + [0] * 8, 0x2026: [0] * 10 + [0x92] + [0] * 5,
    0x2010: VGA[0x2D], 0x2011: VGA[0x2D], 0x2212: VGA[0x2D], 0x00AD: VGA[0x2D],
    0x20AC: [0, 0, 0x3C, 0x66, 0xC0, 0xF8, 0xC0, 0xF8, 0xC0, 0xC0, 0x66, 0x3C, 0, 0, 0, 0],   # euro
})

codes = sorted(glyphs)
assert all(len(glyphs[c]) == 16 for c in codes) and codes[-1] <= 0xFFFF
missing = [hex(c) for c in range(0xA0, 0x180) if c not in glyphs]
out = ["// Generated by scripts/make_font.py from M5GFX's VGA 8x16 font (code page 437) - do not edit.",
       f"// {len(codes)} glyphs: ASCII, Latin-1, Latin Extended-A, code page 437 symbols. Unicode -> 8x16 bitmap.",
       "#pragma once", "#include <M5GFX.h>", "",
       f"static const uint16_t FONT_LATIN_INDEX[{len(codes)}] = {{"]
for i in range(0, len(codes), 12):
    out.append("  " + ", ".join(f"0x{c:04X}" for c in codes[i:i + 12]) + ",")
out += ["};", "", f"static const uint8_t FONT_LATIN_GLYPHS[{len(codes) * 16}] = {{"]
for c in codes:
    out.append("  " + ", ".join(f"0x{b:02X}" for b in glyphs[c]) + f",   // U+{c:04X} {chr(c) if c != 0x5C else 'backslash'}")
out += ["};", "",
        "// every glyph 8 wide (also above U+00FF), 16 high, baseline 13 as AsciiFont8x16; declared extern in ui.h",
        f"const lgfx::BDFfont FontLatin8x16 = {{ FONT_LATIN_GLYPHS, FONT_LATIN_INDEX, {len(codes)}, 8, 8, 16, 13, 16 }};",
        ""]
open("src/font_latin.h", "w", encoding="utf-8").write("\n".join(out))
print(f"src/font_latin.h: {len(codes)} glyphs, {len(codes) * 18} bytes; Latin-1/Ext-A not covered: {missing}")
