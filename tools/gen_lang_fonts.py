#!/usr/bin/env python3
"""
Fonts for the scripts the board shows besides Thai + ASCII (T213, wiki 06).

    python tools/gen_lang_fonts.py     # writes src/display/fonts/{LangExt15,LangExt18,CjkCn16,CjkKr16}.{h,cpp}
    python tools/gen_lang_fonts.py --preview out.png

1. LangExt<size>: Latin-1 + Latin Extended-A + pinyin tone letters + Vietnamese + Cyrillic, rendered from
   Noto Sans Bold into the same VLW format as the Thai fonts (T215: bold like them). (The NotoSans-Bold.ttf on the build PC is
   v1.04, (c) 2012 Google Inc., Apache License 2.0 - notice in src/display/fonts/noto/NOTICE.txt; the current
   Google Fonts release is SIL OFL: change the notice when the font is regenerated from it.)
2. CjkCn16 / CjkKr16: SUBSETS of the 16 px /efont/ bitmap fonts that ship inside LovyanGFX (U8g2 format, 1 bit,
   BSD-style licence in src/display/fonts/efont/COPYRIGHT.txt). The library's own efontCN_16 / efontKR_16 carry
   7,545 / 8,320 glyphs (318 / 324 KB): with the Japanese font all three would leave the ES3C28P 20 KB of flash.
   Kept here: GB 2312 level 1 (3,755 hanzi) and the 2,350 KS X 1001 Hangul syllables + jamo, plus CJK punctuation
   and the full-width forms. Glyph records are copied byte for byte; only the Unicode lookup table is rebuilt.
   (Japanese uses the library's lgfxJapanGothic_16 as it is: 4,425 glyphs in 159 KB.)

U8g2 font layout (what LovyanGFX's U8g2font::getGlyph walks):
  23-byte header (bit widths, box, offsets of 'A', 'a' and of the Unicode part, big-endian)
  glyphs < 0x100 : [code][record size][bits...] ... a record with size 0 ends them
  Unicode part   : lookup table of [offset to the block, big-endian][last code of the block] x n, the last entry
                   0xFFFF; each offset counts from the previous block (the first from the table itself)
                   then [code hi][code lo][record size][bits...] ..., code 0 ends them
"""

import argparse
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_thai_font as vlw  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EFONT_DIR = os.path.join(ROOT, ".pio", "libdeps", "esp32s3", "LovyanGFX", "src", "lgfx", "Fonts", "efont")
NOTO = r"C:\Windows\Fonts\NotoSans-Bold.ttf"
BLOCK = 48  # glyphs per lookup block: the search inside a block is linear


def rng(*pairs):
    out = []
    for a, b in pairs:
        out.extend(range(a, b + 1))
    return out


def codec_rows(codec, first, last):
    """The 94 x n characters of a national double-byte set, as code points."""
    out = []
    for row in range(first, last + 1):
        for cell in range(0xA1, 0xFF):
            try:
                ch = bytes([row, cell]).decode(codec)
            except UnicodeDecodeError:
                continue
            if len(ch) == 1 and ord(ch) < 0x10000:
                out.append(ord(ch))
    return out


LATIN_EXT = rng(
    (0x00A1, 0x00FF),                    # Latin-1: French, German, Spanish, Italian, Portuguese, Nordic
    (0x0100, 0x017F),                    # Latin Extended-A: Polish, Czech, Turkish, romaji macrons
    (0x01A0, 0x01A1), (0x01AF, 0x01B0),  # Vietnamese o-horn / u-horn
    (0x01CD, 0x01DC),                    # pinyin third tone + u-diaeresis tones
    (0x1EA0, 0x1EF9),                    # Vietnamese
    (0x0401, 0x0401), (0x0404, 0x0407), (0x0410, 0x044F), (0x0451, 0x0451), (0x0454, 0x0457), (0x0490, 0x0491),
)                                        # Cyrillic: Russian, Ukrainian
CJK_COMMON = rng((0x3000, 0x303F), (0xFF01, 0xFF5E), (0xFFE0, 0xFFE6))
SETS = {
    "CjkCn16": ("lgfx_efont_cn.c", "lgfx_efont_cn_16", lambda: codec_rows("gb2312", 0xB0, 0xD7) + CJK_COMMON),
    "CjkKr16": ("lgfx_efont_kr.c", "lgfx_efont_kr_16",
                lambda: codec_rows("euc_kr", 0xB0, 0xC8) + rng((0x3131, 0x318E)) + CJK_COMMON),
}

_SIMPLE = {"n": 10, "r": 13, "t": 9, "a": 7, "b": 8, "f": 12, "v": 11, "\\": 92, '"': 34, "'": 39, "?": 63}


def read_c_array(path, name):
    """The bytes of `const uint8_t name[N] = "..." "...";` (C string literals with octal escapes)."""
    with open(path, "r", encoding="latin-1") as f:
        text = f.read()
    m = re.search(r"const uint8_t %s\[(\d+)\]\s*=" % re.escape(name), text)
    if not m:
        raise SystemExit(f"{name} not found in {path}")
    declared, i, out = int(m.group(1)), m.end(), bytearray()
    while True:
        while text[i] in " \t\r\n":
            i += 1
        if text[i] == ";":
            break
        if text[i] != '"':
            raise SystemExit(f"{name}: unexpected {text[i]!r} at {i}")
        i += 1
        while text[i] != '"':
            ch = text[i]
            if ch != "\\":
                out.append(ord(ch))
                i += 1
                continue
            i += 1
            e = text[i]
            if e in "01234567":
                j = i
                while j < i + 3 and text[j] in "01234567":
                    j += 1
                out.append(int(text[i:j], 8) & 0xFF)
                i = j
            elif e == "x":
                j = i + 1
                while text[j] in "0123456789abcdefABCDEF":
                    j += 1
                out.append(int(text[i + 1:j], 16) & 0xFF)
                i = j
            else:
                out.append(_SIMPLE[e])
                i += 1
        i += 1
    if len(out) not in (declared, declared - 1):
        raise SystemExit(f"{name}: parsed {len(out)} bytes, declared {declared}")
    return bytes(out) + b"\0" * (declared - len(out))  # the literal's own NUL is half of the end record


def unicode_glyphs(font):
    """[(code, record bytes)] of the Unicode part, in file order."""
    body = font[23:]
    lut = (font[21] << 8) | font[22]
    p = lut + ((body[lut] << 8) | body[lut + 1])  # the first block starts right after the table
    out = []
    while True:
        code = (body[p] << 8) | body[p + 1]
        if code == 0:
            break
        size = body[p + 2]
        if size < 3:
            raise SystemExit(f"bad glyph record at {p}")
        out.append((code, body[p:p + size]))
        p += size
    return out


def subset(font, wanted):
    wanted = set(wanted)
    lut = (font[21] << 8) | font[22]
    keep = [g for g in unicode_glyphs(font) if g[0] in wanted]
    if [g[0] for g in keep] != sorted(g[0] for g in keep):
        raise SystemExit("glyphs are not in code order")
    blocks = [keep[i:i + BLOCK] for i in range(0, len(keep), BLOCK)]
    table, data = bytearray(), bytearray()
    start, prev = 4 * (len(blocks) + 1), 0  # offsets count from the table's first byte
    for blk in blocks:
        table += struct.pack(">HH", start - prev, blk[-1][0])
        prev = start
        for _, rec in blk:
            data += rec
            start += len(rec)
    table += struct.pack(">HH", start - prev, 0xFFFF)  # past the last glyph: the end record
    return font[:23 + lut] + bytes(table) + bytes(data) + b"\0\0\0\0", len(keep), len(wanted)


# ------------------------------------------------------------------ reference decoder (checks the result on the PC)
class Bits:
    def __init__(self, data, pos):
        self.d, self.p, self.b = data, pos, 0

    def u(self, n):
        v = self.d[self.p] >> self.b
        if self.b + n >= 8:
            self.p += 1
            v |= self.d[self.p] << (8 - self.b)
            self.b = self.b + n - 8
        else:
            self.b += n
        return v & ((1 << n) - 1)

    def s(self, n):
        return self.u(n) - (1 << (n - 1))


def find_glyph(font, code):
    """Same walk as U8g2font::getGlyph for code > 255; None = not in the font."""
    p = 23 + ((font[21] << 8) | font[22])
    lut = p
    while True:
        p += (font[lut] << 8) | font[lut + 1]
        e = (font[lut + 2] << 8) | font[lut + 3]
        lut += 4
        if e >= code:
            break
    while True:
        e = (font[p] << 8) | font[p + 1]
        if e == 0:
            return None
        if e == code:
            return p + 3
        p += font[p + 2]


def decode_glyph(font, code):
    """(width, height, x offset, y offset, advance, rows of 0/1) or None."""
    pos = find_glyph(font, code)
    if pos is None:
        return None
    b = Bits(font, pos)
    w, h = b.u(font[4]), b.u(font[5])
    x, y, adv = b.s(font[6]), b.s(font[7]), b.s(font[8])
    px = []
    while len(px) < w * h:
        zeros, ones = b.u(font[2]), b.u(font[3])
        while True:
            px += [0] * zeros + [1] * ones
            if not b.u(1):
                break
    px = px[:w * h]
    return w, h, x, y, adv, [px[r * w:(r + 1) * w] for r in range(h)]


def write_c(data, name, out_dir, what):
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, f"{name}.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write(f"/**\n * @file {name}.h\n * @brief {what}\n * Generated by tools/gen_lang_fonts.py - do not edit\n */\n\n"
                f"#pragma once\n\n#include <stddef.h>\n#include <stdint.h>\n\n"
                f"extern const uint8_t {name}[];\nextern const size_t {name}_size;\n")
    with open(os.path.join(out_dir, f"{name}.cpp"), "w", encoding="utf-8", newline="\n") as f:
        f.write(f"// Generated by tools/gen_lang_fonts.py - do not edit\n#include \"{name}.h\"\n\n")
        f.write(f"const uint8_t {name}[] = {{\n")
        for i in range(0, len(data), 20):
            f.write("    " + ",".join(f"0x{b:02X}" for b in data[i:i + 20]) + ",\n")
        f.write("};\n")
        f.write(f"const size_t {name}_size = sizeof({name});\n")


def preview(fonts, path):
    from PIL import Image

    lines = [("CjkCn16", "你好，请问火车站在哪里？我想学习中文。"), ("CjkCn16", "谢谢你！吃饭、喝水、睡觉（ＡＢＣ１２３）"),
             ("CjkKr16", "안녕하세요, 역이 어디예요? 감사합니다"), ("CjkKr16", "한국어를 배워요。ㄱㄴㄷ ㅏㅑㅓ 먹다 읽다 없다")]
    img = Image.new("L", (330, 22 * len(lines) + 4), 0)
    for row, (name, text) in enumerate(lines):
        font, x, base = fonts[name], 4, 20 + row * 22
        for ch in text:
            g = decode_glyph(font, ord(ch)) if ord(ch) > 255 else None
            if not g:
                x += 8
                continue
            w, h, ox, oy, adv, rows = g
            for r, bits in enumerate(rows):
                for c, bit in enumerate(bits):
                    if bit and 0 <= x + ox + c < img.width:
                        img.putpixel((x + ox + c, base - oy - h + r), 255)
            x += adv
    img.resize((img.width * 2, img.height * 2), Image.NEAREST).save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "src", "display", "fonts"))
    ap.add_argument("--efont", default=EFONT_DIR, help="LovyanGFX src/lgfx/Fonts/efont (after one `pio run`)")
    ap.add_argument("--noto", default=NOTO, help="Noto Sans Bold TTF")
    ap.add_argument("--latin-sizes", default="15,18",
                    help="Noto Sans px sizes: 15 / 18 have the x-height of the UI fonts, TH SarabunPSK Bold 24 / 28 (8 / 10 px)")
    ap.add_argument("--preview")
    args = ap.parse_args()

    chars = "".join(chr(c) for c in sorted(set(LATIN_EXT)))
    for size in (int(s) for s in args.latin_sizes.split(",")):
        glyphs, ascent, descent = vlw.build(args.noto, size, chars)
        data = vlw.to_vlw(glyphs, size, ascent, descent)
        name = f"LangExt{size}"
        vlw.write_c(data, name, args.out, args.noto, size, len(glyphs))
        print(f"{name}: {len(glyphs)} glyphs, {len(data):,} bytes (Noto Sans {size} px, VLW)")

    made = {}
    for name, (src, array, wanted) in SETS.items():
        font = read_c_array(os.path.join(args.efont, src), array)
        out, kept, asked = subset(font, wanted())
        # every kept glyph must be found again by the board's own lookup, and nothing else
        codes = [g[0] for g in unicode_glyphs(out)]
        missing = [c for c in codes if find_glyph(out, c) is None]
        if missing or find_glyph(out, 0xFFFD) is not None and 0xFFFD not in codes:
            raise SystemExit(f"{name}: lookup check failed ({len(missing)} glyphs not found)")
        write_c(out, name, args.out, f"U8g2 font, {kept} glyphs: a subset of LovyanGFX's {array} (/efont/, 16 px, 1 bit)")
        made[name] = out
        print(f"{name}: {kept} of {asked} wanted glyphs kept ({len(unicode_glyphs(font))} in {array}), "
              f"{len(font):,} -> {len(out):,} bytes")
    if args.preview:
        preview(made, args.preview)
        print("preview ->", args.preview)


if __name__ == "__main__":
    main()
