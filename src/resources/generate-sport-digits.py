#!/usr/bin/env python3
"""Generate compact lossless RLE LVGL images for Sport digits & BPM.

Reads src/resources/images/sport_h0..9.png, sport_m0..9.png, and sport_bpm.png,
converts them with the same RGB565 + alpha byte mapping as lv_img_conv.py, and
emits src/displayapp/screens/SportDigits.{h,cpp}.

Format (stored in data[0], with LV_IMG_CF_USER_ENCODED_0, presented as
LV_IMG_CF_TRUE_COLOR_ALPHA: RGB565 hi, lo, alpha):
  Header: [fmt, param, edge_hi, edge_lo]
    fmt = 1: one colour for the whole image; param = 0; edge = image colour
    fmt = 2: row colours from shared minuteRowColors; param = row offset;
             edge = 0 (edge colour = row colour)
    fmt = 3: each row starts with its own RGB565 row colour; edge = outline 0xEF5D
  Then h little-endian uint16 row offsets from the start of the data.
  Row data ops, control byte top 2 bits kind, low 6 bits length-1 (1..64):
    kind 0: transparent run, no payload
    kind 1: opaque row-colour run, no payload
    kind 2: edge-colour literals, 1 alpha byte per pixel (runs 1..63;
            0xBF is an escape followed by hi, lo, alpha for one pixel)
    kind 3: opaque literals, 2 bytes per pixel (colour hi, lo)

Run from anywhere:
    python3 src/resources/generate-sport-digits.py
"""

import argparse
import decimal
import itertools
import struct
import sys
from decimal import Decimal
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent
REPO = ROOT.parent.parent
IMAGES = ROOT / "images"
SCREENS = REPO / "src" / "displayapp" / "screens"

OUTLINE_RGB565 = 0xEF5D


def fail(msg):
    sys.exit(f"generate-sport-digits.py: error: {msg}")


def classify_pixel(value, bits):
    tmp = 1 << (8 - bits)
    val = int(Decimal(value / tmp).quantize(Decimal("1"), rounding=decimal.ROUND_HALF_UP)) * tmp
    return max(0, val)


def convert_png(path):
    if not path.is_file():
        fail(f"missing input image {path}")
    img = Image.open(path)
    if img.mode != "RGBA":
        img = img.convert("RGBA")
    w, h = img.size
    px = img.load()
    rows = []
    for y in range(h):
        row = []
        for x in range(w):
            r, g, b, a = px[x, y]
            r_act = min(classify_pixel(r, 5), 0xF8)
            g_act = min(classify_pixel(g, 6), 0xFC)
            b_act = min(classify_pixel(b, 5), 0xF8)
            c16 = (r_act << 8) | (g_act << 3) | (b_act >> 3)
            row.append((c16, a))
        rows.append(row)
    return w, h, rows


def encode_ops(row, row_color, edge_color):
    out = bytearray()
    i = 0
    n = len(row)
    while i < n:
        c, a = row[i]
        if a == 0:
            j = i + 1
            while j < n and j - i < 64 and row[j][1] == 0:
                j += 1
            out.append((j - i) - 1)
            i = j
        elif a == 255 and c == row_color:
            j = i + 1
            while j < n and j - i < 64 and row[j][1] == 255 and row[j][0] == row_color:
                j += 1
            out.append(0x40 | ((j - i) - 1))
            i = j
        elif c == edge_color:
            j = i + 1
            while j < n and j - i < 63:
                c2, a2 = row[j]
                if not (a2 > 0 and c2 == edge_color and not (a2 == 255 and c2 == row_color)):
                    break
                j += 1
            out.append(0x80 | ((j - i) - 1))
            for m in range(i, j):
                out.append(row[m][1])
            i = j
        elif a == 255:
            j = i + 1
            while j < n and j - i < 64:
                c2, a2 = row[j]
                if not (a2 == 255 and c2 != row_color and c2 != edge_color):
                    break
                j += 1
            out.append(0xC0 | ((j - i) - 1))
            for m in range(i, j):
                c2 = row[m][0]
                out.append((c2 >> 8) & 0xFF)
                out.append(c2 & 0xFF)
            i = j
        else:
            out.extend([0xBF, (c >> 8) & 0xFF, c & 0xFF, a])
            i += 1
    return bytes(out)


def pack_rows(header, h, encoded_rows):
    off = len(header) + 2 * h
    data = bytearray(header)
    for r in encoded_rows:
        data.extend(struct.pack("<H", off))
        off += len(r)
    for r in encoded_rows:
        data.extend(r)
    return bytes(data)


def encode_fmt1_solid(w, h, rows, label):
    visible = {c for row in rows for c, a in row if a > 0}
    if len(visible) > 1:
        fail(f"{label} has more than one visible colour")
    color = next(iter(visible)) if visible else 0
    row_color = color
    header = bytes([1, 0, (color >> 8) & 0xFF, color & 0xFF])
    encoded_rows = [encode_ops(row, row_color, color) for row in rows]
    return pack_rows(header, h, encoded_rows)


def encode_fmt2_minute(w, h, rows, table, offset):
    header = bytes([2, offset, 0, 0])
    encoded_rows = []
    for y, row in enumerate(rows):
        row_color = table[offset + y]
        encoded_rows.append(encode_ops(row, row_color, row_color))
    return pack_rows(header, h, encoded_rows)


def hour_row_color(row):
    counts = {}
    for c, a in row:
        if a == 255 and c != OUTLINE_RGB565:
            counts[c] = counts.get(c, 0) + 1
    if not counts:
        return OUTLINE_RGB565
    return max(counts.items(), key=lambda kv: kv[1])[0]


def encode_fmt3_hour(w, h, rows):
    header = bytes([3, 0, (OUTLINE_RGB565 >> 8) & 0xFF, OUTLINE_RGB565 & 0xFF])
    encoded_rows = []
    for row in rows:
        row_color = hour_row_color(row)
        ops = encode_ops(row, row_color, OUTLINE_RGB565)
        encoded_rows.append(bytes([(row_color >> 8) & 0xFF, row_color & 0xFF]) + ops)
    return pack_rows(header, h, encoded_rows)


def build_minute_table(min_raw):
    per_digit = []
    for d, (_, _, rows) in enumerate(min_raw):
        cols = []
        for y, row in enumerate(rows):
            visible = {c for c, a in row if a > 0}
            if len(visible) > 1:
                fail(f"minute digit {d} row {y} has multiple visible colours")
            cols.append(next(iter(visible)) if visible else None)
        per_digit.append(cols)

    table_len = max(h for _, h, _ in min_raw)
    choices = [[off for off in (0, 1) if off + h <= table_len] for _, h, _ in min_raw]
    if any(not c for c in choices):
        fail("minute digit does not fit a 55-row table with offset 0 or 1")

    valid = []
    for offsets in itertools.product(*choices):
        table = [None] * table_len
        ok = True
        for d, (_, _, rows) in enumerate(min_raw):
            off = offsets[d]
            for y, c in enumerate(per_digit[d]):
                if c is None:
                    continue
                if table[off + y] is None:
                    table[off + y] = c
                elif table[off + y] != c:
                    ok = False
                    break
            if not ok:
                break
        if not ok or any(c is None for c in table):
            continue
        for d, (_, _, rows) in enumerate(min_raw):
            off = offsets[d]
            for y, row in enumerate(rows):
                for c, a in row:
                    if a > 0 and c != table[off + y]:
                        ok = False
                        break
                if not ok:
                    break
            if not ok:
                break
        if ok:
            valid.append((offsets, table))

    if not valid:
        fail("minute digits do not match a shared 55-row table with offsets 0 or 1")
    return valid[0][1], valid[0][0]


def decode_rows(data, w, h, minute_table=None):
    if len(data) < 4 + 2 * h:
        fail("self-check: truncated header/row offsets")
    fmt, param, edge_hi, edge_lo = data[0], data[1], data[2], data[3]
    rows = []
    for y in range(h):
        off = data[4 + 2 * y] | (data[5 + 2 * y] << 8)
        p = off
        if fmt == 1:
            row_color = (edge_hi << 8) | edge_lo
            edge_color = row_color
        elif fmt == 2:
            if minute_table is None or param + y >= len(minute_table):
                fail("self-check: bad minute row index")
            row_color = minute_table[param + y]
            edge_color = row_color
        elif fmt == 3:
            if p + 2 > len(data):
                fail("self-check: truncated row colour")
            row_color = (data[p] << 8) | data[p + 1]
            p += 2
            edge_color = (edge_hi << 8) | edge_lo
        else:
            fail(f"self-check: unknown format {fmt}")

        row = []
        col = 0
        while col < w:
            if p >= len(data):
                fail("self-check: truncated ops")
            ctrl = data[p]
            p += 1
            kind = ctrl >> 6
            length = (ctrl & 0x3F) + 1
            if kind == 0:
                if col + length > w:
                    fail("self-check: transparent run overflows row")
                row.extend([(0, 0)] * length)
                col += length
            elif kind == 1:
                if col + length > w:
                    fail("self-check: solid run overflows row")
                row.extend([(row_color, 255)] * length)
                col += length
            elif kind == 2:
                if ctrl == 0xBF:
                    if p + 3 > len(data) or col + 1 > w:
                        fail("self-check: truncated edge escape")
                    c = (data[p] << 8) | data[p + 1]
                    a = data[p + 2]
                    p += 3
                    row.append((c, a))
                    col += 1
                else:
                    if p + length > len(data) or col + length > w:
                        fail("self-check: truncated edge literal run")
                    for i in range(length):
                        row.append((edge_color, data[p + i]))
                    p += length
                    col += length
            else:
                if p + 2 * length > len(data) or col + length > w:
                    fail("self-check: truncated opaque literal run")
                for _ in range(length):
                    c = (data[p] << 8) | data[p + 1]
                    p += 2
                    row.append((c, 255))
                col += length
        rows.append(row)
    return rows


def normalized(rows):
    return [[(0, 0) if a == 0 else (c, a) for c, a in row] for row in rows]


def verify_decoding(encoded, w, h, rows, minute_table, label):
    decoded = decode_rows(encoded, w, h, minute_table)
    if normalized(decoded) != normalized(rows):
        fail(f"{label}: decoded pixels do not match source")


def emit(hour_imgs, min_imgs, minute_palette, bpm_img):
    header = f"""#pragma once
// GENERATED by src/resources/generate-sport-digits.py -- do not edit by hand.
// Son-build Sport watch face compiled-in lossless RLE hour/minute/bpm images.

#ifdef INFINITIME_SON_BUILD
#include <lvgl/lvgl.h>
#include <cstdint>

namespace Pinetime {{
  namespace Applications {{
    namespace Screens {{
      namespace SportDigits {{
        static constexpr uint8_t kMinuteRows = {len(minute_palette)};
        extern const uint16_t minuteRowColors[{len(minute_palette)}];
        extern const lv_img_dsc_t hourDigitImgs[10];
        extern const lv_img_dsc_t minuteDigitImgs[10];
        extern const lv_img_dsc_t bpmImg;
      }}
    }}
  }}
}}
#endif
"""
    (SCREENS / "SportDigits.h").write_text(header)

    cpp = [
        "// GENERATED by src/resources/generate-sport-digits.py -- do not edit by hand.",
        "#ifdef INFINITIME_SON_BUILD",
        '#include "displayapp/screens/SportDigits.h"',
        "#include <lvgl/lvgl.h>",
        "#include <cstdint>",
        "",
        "namespace Pinetime {",
        "  namespace Applications {",
        "    namespace Screens {",
        "      namespace SportDigits {",
        f"const uint16_t minuteRowColors[{len(minute_palette)}] = {{",
    ]
    for i in range(0, len(minute_palette), 8):
        cpp.append("  " + ", ".join(f"0x{c:04X}" for c in minute_palette[i:i + 8]) + ",")
    cpp.append("};")
    cpp.append("")

    for name, w, h, encoded in hour_imgs + min_imgs + [bpm_img]:
        cpp.append(f"static const uint8_t {name}Data[] = {{")
        for i in range(0, len(encoded), 16):
            cpp.append("  " + ", ".join(str(b) for b in encoded[i:i + 16]) + ",")
        cpp.append("};")
        cpp.append("")

    def emit_descriptor_array(array_name, entries):
        cpp.append(f"const lv_img_dsc_t {array_name}[10] = {{")
        for name, w, h, encoded in entries:
            cpp.append("  {")
            cpp.append(f"    {{LV_IMG_CF_USER_ENCODED_0, 0, 0, {w}, {h}}},")
            cpp.append(f"    {len(encoded)},")
            cpp.append(f"    {name}Data,")
            cpp.append("  },")
        cpp.append("};")
        cpp.append("")

    emit_descriptor_array("hourDigitImgs", hour_imgs)
    emit_descriptor_array("minuteDigitImgs", min_imgs)
    cpp.extend([
        "const lv_img_dsc_t bpmImg = {",
        f"  {{LV_IMG_CF_USER_ENCODED_0, 0, 0, {bpm_img[1]}, {bpm_img[2]}}},",
        f"  {len(bpm_img[3])},",
        "  bpmData,",
        "};",
        "      }",
        "    }",
        "  }",
        "}",
        "#endif",
        "",
    ])
    (SCREENS / "SportDigits.cpp").write_text("\n".join(cpp))


def main():
    parser = argparse.ArgumentParser(description="Generate lossless RLE Sport digit/BPM images")
    parser.parse_args()

    hour_raw = [convert_png(IMAGES / f"sport_h{d}.png") for d in range(10)]
    min_raw = [convert_png(IMAGES / f"sport_m{d}.png") for d in range(10)]
    bpm_raw = convert_png(IMAGES / "sport_bpm.png")

    minute_palette, minute_offsets = build_minute_table(min_raw)

    hour_imgs = []
    for d, (w, h, rows) in enumerate(hour_raw):
        enc = encode_fmt3_hour(w, h, rows)
        verify_decoding(enc, w, h, rows, None, f"hour digit {d}")
        hour_imgs.append((f"hourDigit{d}", w, h, enc))

    min_imgs = []
    for d, (w, h, rows) in enumerate(min_raw):
        enc = encode_fmt2_minute(w, h, rows, minute_palette, minute_offsets[d])
        verify_decoding(enc, w, h, rows, minute_palette, f"minute digit {d}")
        min_imgs.append((f"minuteDigit{d}", w, h, enc))

    bpm_w, bpm_h, bpm_rows = bpm_raw
    bpm_enc = encode_fmt1_solid(bpm_w, bpm_h, bpm_rows, "bpm")
    verify_decoding(bpm_enc, bpm_w, bpm_h, bpm_rows, None, "bpm")
    bpm_img = ("bpm", bpm_w, bpm_h, bpm_enc)

    emit(hour_imgs, min_imgs, minute_palette, bpm_img)

    h_tot = sum(len(x[3]) for x in hour_imgs)
    m_tot = sum(len(x[3]) for x in min_imgs) + 2 * len(minute_palette)
    b_tot = len(bpm_img[3])
    print("Generated lossless RLE SportDigits.h / SportDigits.cpp")
    print(f"  hour digits:             {h_tot} bytes")
    print(f"  minute digits + palette: {m_tot} bytes")
    print(f"  bpm:                     {b_tot} bytes")
    print(f"  total data+palettes:     {h_tot + m_tot + b_tot} bytes")


if __name__ == "__main__":
    main()
