# -*- coding: utf-8 -*-
"""
Generate 1bpp CJK bitmap font headers (16px / 12px) + GBK->Unicode table
for the Cardputer ADV Chinese MP3 player.

Font data layout (fixed-size entries, binary-search by codepoint):
  CP   : uint16 sorted array of codepoints (count = COUNT)
  DATA : entry_size bytes per glyph:
         [0]    = advance width (px)
         [1]    = unused (0)
         [2..]  = packed 1bpp bitmap, row-major, MSB first,
                  stride = (cell_w+7)//8, cell_h rows

GBK table: uint32 sorted array, value = (gbk_code << 16) | unicode

Glyph sources (both open fonts, see README): WenQuanYi Micro Hei covers the
GB2312 set except for a handful of characters (pinyin letters with tone marks,
U+2103, U+2164, U+2169 ...), which are taken from WenQuanYi Zen Hei. Anything
that neither font can draw becomes a hollow box, so it is visible as
"unsupported" instead of silently disappearing.
"""
import os
import struct
import sys
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
PRIMARY = os.path.join(HERE, "usr/share/fonts/truetype/wqy/wqy-microhei.ttc")
FALLBACK = os.path.join(HERE, "zenhei/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc")
OUT = os.path.join(HERE, "..", "ChineseMp3", "src")


# ---------------------------------------------------------------- cmap
def load_cmap(path, index=0):
    """codepoints the font really has a glyph for (parsed from its 'cmap' table).
    PIL renders missing characters as nothing, which is exactly how the blank
    glyphs got into the first font build, so do not guess - read the table."""
    data = open(path, "rb").read()

    def u16(o):
        return struct.unpack_from(">H", data, o)[0]

    def u32(o):
        return struct.unpack_from(">I", data, o)[0]

    off = 0
    if data[:4] == b"ttcf":  # collection: pick the face
        off = u32(12 + 4 * index)
    cmap = None
    for i in range(u16(off + 4)):  # table offsets are absolute within the file
        rec = off + 12 + 16 * i
        if data[rec:rec + 4] == b"cmap":
            cmap = u32(rec + 8)
            break
    if cmap is None:
        return set()

    def rank(fmt, pid, eid):  # prefer full Unicode subtables
        if fmt == 12:
            return 4 + (pid == 3)
        if fmt == 4:
            return 2 + (pid in (0, 3))
        return -1

    best = None
    for i in range(u16(cmap + 2)):
        pid, eid, so = u16(cmap + 4 + 8 * i), u16(cmap + 6 + 8 * i), u32(cmap + 8 + 8 * i)
        sub = cmap + so
        r = rank(u16(sub), pid, eid)
        if r >= 0 and (best is None or r > best[0]):
            best = (r, sub)
    sub = best[1]
    fmt = u16(sub)
    cps = set()
    if fmt == 12:
        for i in range(u32(sub + 12)):
            s, e, g = struct.unpack_from(">III", data, sub + 16 + 12 * i)
            if g:
                cps.update(range(s, e + 1))
    elif fmt == 4:
        seg = u16(sub + 6) // 2
        end_o = sub + 14
        start_o = end_o + 2 * seg + 2
        delta_o = start_o + 2 * seg
        range_o = delta_o + 2 * seg
        for i in range(seg):
            s, e, delta, ro = u16(start_o + 2 * i), u16(end_o + 2 * i), u16(delta_o + 2 * i), u16(range_o + 2 * i)
            if s == 0xFFFF:
                continue
            for c in range(s, e + 1):
                if ro == 0:
                    g = (c + delta) & 0xFFFF
                else:
                    g = u16(range_o + 2 * i + ro + 2 * (c - s))
                    if g:
                        g = (g + delta) & 0xFFFF
                if g:
                    cps.add(c)
    return cps


# ---------------------------------------------------------------- charset
def gb2312_charset():
    chars = []
    for hi in range(0xA1, 0xF8):
        for lo in range(0xA1, 0xFF):
            try:
                chars.append(bytes([hi, lo]).decode("gb2312"))
            except Exception:
                pass
    return chars


ASCII = [chr(c) for c in range(0x20, 0x7F)]
CJK = gb2312_charset()
CHARSET = ASCII + CJK


# ---------------------------------------------------------------- raster
def rasterize(font, d, tmp, pad, base_y, ch, cell_w, cell_h, baseline_row, is_ascii):
    """draw ch with `font`; return (advance or None, bitmap, ink height)"""
    stride = (cell_w + 7) // 8
    bitmap = bytearray(stride * cell_h)
    d.rectangle([0, 0, tmp.width, tmp.height], fill=0)
    d.text((pad, base_y), ch, font=font, fill=255, anchor="ls")
    bb = tmp.getbbox()  # ink box (l, t, r, b) in tmp coords
    if not bb:
        return None, bitmap, 0
    l, t, r, b = bb
    if is_ascii:
        left = 1  # ascii ink starts at col 1
    else:
        left = (cell_w - (r - l)) // 2  # cjk centered
    for cell_row in range(cell_h):
        sy = cell_row - baseline_row + base_y
        if sy < t or sy >= b:
            continue
        for cell_col in range(cell_w):
            sx = l + (cell_col - left)
            if sx < l or sx >= r:
                continue
            if tmp.getpixel((sx, sy)) > 100:
                bitmap[cell_row * stride + (cell_col >> 3)] |= 0x80 >> (cell_col & 7)
    adv = min(cell_w, (r - l) + 2) if is_ascii else None  # proportional latin
    return adv, bitmap, b - t


def build_font(px, cell_w, cell_h, adv_cjk, baseline_row, fonts, cmaps):
    """returns (cps, entries, info) where info lists fallback / placeholder chars"""
    pad = 16
    tmp = Image.new("L", (cell_w * 3 + pad * 2, cell_h * 3 + pad * 2), 0)
    d = ImageDraw.Draw(tmp)
    base_y = pad + cell_h  # baseline y inside tmp
    stride = (cell_w + 7) // 8

    def one(font, ch, is_ascii):
        return rasterize(font, d, tmp, pad, base_y, ch, cell_w, cell_h, baseline_row, is_ascii)

    def draw_box(bitmap):  # visible "unsupported" box instead of nothing
        for i in range(1, cell_w - 1):
            bitmap[stride + (i >> 3)] |= 0x80 >> (i & 7)
            bitmap[(cell_h - 2) * stride + (i >> 3)] |= 0x80 >> (i & 7)
        for row in range(1, cell_h - 1):
            bitmap[row * stride] |= 0x80
            bitmap[row * stride + ((cell_w - 2) >> 3)] |= 0x80 >> ((cell_w - 2) & 7)

    used_fallback, placeholder = [], []
    glyphs = []  # (cp, adv, bitmap)
    for ch in CHARSET:
        cp = ord(ch)
        is_ascii = cp < 128
        adv, bitmap, ink_h = one(fonts[0], ch, is_ascii)
        if ch == " ":
            adv = 5 if cell_w >= 16 else 4
            bitmap = bytearray(stride * cell_h)
        elif not is_ascii:
            # The primary font is skipped only when it really lacks the character,
            # or draws a fragment of it (a tone-mark letter reduced to its accent
            # is barely 2 px tall). Small symbols that are legitimately tiny keep
            # the primary face so the style stays uniform.
            missing = cp not in cmaps[0]
            for fi in range(1, len(fonts)):
                if cp not in cmaps[fi]:
                    continue
                adv2, bitmap2, ink_h2 = one(fonts[fi], ch, is_ascii)
                if missing or (ink_h * 3 < px and ink_h2 * 2 > px):
                    adv, bitmap, ink_h = adv2, bitmap2, ink_h2
                    used_fallback.append(ch)
                    break
            if ink_h == 0 and not ch.isspace():
                draw_box(bitmap)
                placeholder.append(ch)
            if adv is None:
                adv = adv_cjk
        glyphs.append((cp, adv, bitmap))

    glyphs.sort(key=lambda g: g[0])  # sorted by codepoint for binary search
    cps, entries = [], bytearray()
    for cp, adv, bitmap in glyphs:
        cps.append(cp)
        entries.append(adv)
        entries.append(0)
        entries.extend(bitmap)
    return cps, entries, {"fallback": used_fallback, "placeholder": placeholder}


def emit_header(path, name, cps, entries, entry_size, cell_w, cell_h, adv_cjk):
    with open(path, "w", encoding="ascii", newline="\n") as f:
        f.write("// Generated by make_font.py - do not edit\n")
        f.write("#pragma once\n#include <stdint.h>\n\n")
        f.write("#define %s_COUNT %d\n" % (name, len(cps)))
        f.write("#define %s_ENTRY_SIZE %d\n" % (name, entry_size))
        f.write("#define %s_CELL_W %d\n" % (name, cell_w))
        f.write("#define %s_CELL_H %d\n" % (name, cell_h))
        f.write("#define %s_ADV_CJK %d\n" % (name, adv_cjk))
        f.write("static const uint16_t %s_CP[%d] = {\n" % (name, len(cps)))
        for i in range(0, len(cps), 16):
            f.write("  " + ",".join("0x%04X" % c for c in cps[i:i + 16]) + ",\n")
        f.write("};\n")
        f.write("static const uint8_t %s_DATA[%d] = {\n" % (name, len(entries)))
        for i in range(0, len(entries), 20):
            f.write("  " + ",".join("0x%02X" % b for b in entries[i:i + 20]) + ",\n")
        f.write("};\n")
    print("wrote", os.path.relpath(path, HERE), "%.1f KB" % (len(entries) / 1024))


# ---------------------------------------------------------------- gbk table
def build_gbk_table():
    ent = []
    for hi in range(0x81, 0xFF):
        for lo in range(0x40, 0x100):
            if lo == 0x7F:
                continue
            try:
                uni = bytes([hi, lo]).decode("gbk")
            except Exception:
                continue
            if len(uni) == 1 and ord(uni) <= 0xFFFF:
                ent.append(((hi << 8) | lo, ord(uni)))
    ent.sort()
    return ent


def emit_gbk(path, ent):
    with open(path, "w", encoding="ascii", newline="\n") as f:
        f.write("// Generated by make_font.py - do not edit\n")
        f.write("#pragma once\n#include <stdint.h>\n\n")
        f.write("#define GBK2UNI_COUNT %d\n" % len(ent))
        f.write("// value = (gbk_code << 16) | unicode, sorted by gbk_code\n")
        f.write("static const uint32_t GBK2UNI[%d] = {\n" % len(ent))
        vals = ["0x%04X%04X" % (g, u) for g, u in ent]
        for i in range(0, len(vals), 8):
            f.write("  " + ",".join(vals[i:i + 8]) + ",\n")
        f.write("};\n")
    print("wrote", os.path.relpath(path, HERE), "%.1f KB" % (len(ent) * 4 / 1024))


# ---------------------------------------------------------------- preview
def render_preview(cps, entries, entry_size, cell_w, cell_h, lines, out_png, adv_cjk, scale=3):
    """render sample text EXACTLY as the device renderer will"""
    idx = {cp: i for i, cp in enumerate(cps)}
    stride = (cell_w + 7) // 8

    def line_adv(ln):
        w = 0
        for ch in ln:
            i = idx.get(ord(ch))
            w += entries[i * entry_size] if i is not None else adv_cjk
        return w

    W = max(line_adv(ln) for ln in lines) + cell_w
    img = Image.new("L", (W + 4, cell_h * len(lines) + 4), 0)
    for li, ln in enumerate(lines):
        x = 2
        for ch in ln:
            i = idx.get(ord(ch))
            if i is None:
                x += adv_cjk
                continue
            off = i * entry_size
            adv = entries[off]
            for row in range(cell_h):
                for col in range(cell_w):
                    px, py = x + col, li * cell_h + row
                    if px < img.width and entries[off + 2 + row * stride + (col >> 3)] & (0x80 >> (col & 7)):
                        img.putpixel((px, py), 255)
            x += adv
    img = img.resize((img.width * scale, img.height * scale), Image.NEAREST)
    inv = Image.eval(img, lambda p: 255 - p)  # white text on black
    inv.save(out_png)
    print("wrote", os.path.relpath(out_png, HERE))


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    print("charset size:", len(CHARSET), "(ascii %d + cjk %d)" % (len(ASCII), len(CJK)))

    font_paths = [PRIMARY] + ([FALLBACK] if os.path.exists(FALLBACK) else [])
    cmaps = [load_cmap(p) for p in font_paths]
    absent = [ch for ch in CHARSET if ord(ch) > 127 and ord(ch) not in cmaps[0]]
    print("primary font lacks %d of the charset characters: %s" % (len(absent), "".join(absent)))
    if len(cmaps) < 2 and absent:
        sys.exit("fallback font missing: install fonts-wqy-zenhei (see README)")

    sample = ["周杰伦 - 晴天", "中国话 ABCabc 0123", "一生所爱·卢冠廷",
              "ǎǐǒǔǖǘǚǜ ℃ⅤⅩ 一二三", "夜空中最亮的星 - 逃跑计划"]

    for px, cell, entry, adv, base, name, fn in (
            (16, 16, 34, 16, 13, "FONT16", "font_cjk16.h"),   # entry = 2 + stride 2 * 16 rows
            (12, 12, 26, 12, 10, "FONT12", "font_cjk12.h")):  # entry = 2 + stride 2 * 12 rows
        faces = [ImageFont.truetype(p, px, index=0) for p in font_paths]
        cps, dat, info = build_font(px, cell, cell, adv, base, faces, cmaps)
        emit_header(os.path.join(OUT, fn), name, cps, dat, entry, cell, cell, adv)
        print("  %dpx: %d glyphs from the fallback font (%s), %d placeholders (%s)" % (
            px, len(info["fallback"]), "".join(info["fallback"]),
            len(info["placeholder"]), "".join(info["placeholder"])))
        if info["placeholder"]:
            sys.exit("glyphs missing from every font: " + "".join(info["placeholder"]))
        render_preview(cps, dat, entry, cell, cell, sample,
                       os.path.join(HERE, "preview%d.png" % px), adv)

    emit_gbk(os.path.join(OUT, "gbk2uni.h"), build_gbk_table())
