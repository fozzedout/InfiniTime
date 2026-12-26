#!/usr/bin/env python3
"""Generate compact compiled-in 4-bit nibble-packed RLE LVGL images for Sport digits & BPM.

Reads src/resources/images/sport_h0..9.png, sport_m0..9.png, and sport_bpm.png,
converts them with the same RGB565 + alpha byte mapping as lv_img_conv.py, and
emits src/displayapp/screens/SportDigits.{h,cpp}.

Formats (stored in data[0], with LV_IMG_CF_USER_ENCODED_0):
  fmt = 1 (bpm/sec): [1, c_hi, c_lo, 0] + uint16_t row_offsets[h] + nibble-RLE stream
  fmt = 2 (minute):  [2, 0] + uint16_t row_offsets[h] + nibble-RLE stream
                     (per-row RGB565 color from shared minuteRowColors[y])
  fmt = 3 (hour):    [3, 0] + uint16_t row_offsets[h] + nibble-RLE stream
                     (per-row interior RGB565 from hourRowColors[y], outline 0xEF5D)

Nibble-RLE control byte c:
  0x00..0x3F : run of (c + 1) transparent pixels (code 0)
  0x40..0x7F : run of ((c - 0x40) + 1) solid pixels (15 for fmt 1/2, 8 for fmt 3)
  0x80..0xFF : literal run of ((c & 0x7F) + 1) 4-bit nibbles packed 2/byte (hi first)

Run from anywhere:
    python3 src/resources/generate-sport-digits.py
"""

import argparse
import decimal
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


def unpack565(c):
    return ((c >> 11) & 0x1F, (c >> 5) & 0x3F, c & 0x1F)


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


def encode_nibble_rle(vals, solid_val):
    out = bytearray()
    i = 0
    n = len(vals)
    while i < n:
        if vals[i] == 0:
            j = i + 1
            while j < n and j - i < 64 and vals[j] == 0:
                j += 1
            out.append((j - i) - 1)
            i = j
        elif vals[i] == solid_val:
            j = i + 1
            while j < n and j - i < 64 and vals[j] == solid_val:
                j += 1
            out.append(0x40 | ((j - i) - 1))
            i = j
        else:
            start = i
            while i < n and i - start < 128 and vals[i] != 0 and vals[i] != solid_val:
                i += 1
            k = i - start
            out.append(0x80 | (k - 1))
            for m in range(start, i, 2):
                hi = vals[m] & 0x0F
                lo = (vals[m + 1] & 0x0F) if (m + 1 < i) else 0
                out.append((hi << 4) | lo)
    return bytes(out)


def build_row_palette(all_images):
    h = max(ih for _, ih, _ in all_images)
    counts = [{} for _ in range(h)]
    for _, ih, rows in all_images:
        for y in range(ih):
            for c, a in rows[y]:
                if a == 255:
                    counts[y][c] = counts[y].get(c, 0) + 1
    return [max(counts[y].items(), key=lambda kv: kv[1])[0] if counts[y] else 0 for y in range(h)]


def pack_rows(header, h, encoded_rows):
    off = len(header) + 2 * h
    data = bytearray(header)
    for r in encoded_rows:
        data.extend(struct.pack("<H", off))
        off += len(r)
    for r in encoded_rows:
        data.extend(r)
    return bytes(data)


def encode_fmt1_solid(w, h, rows):
    color = 0
    found = False
    for row in rows:
        for c, a in row:
            if a > 0:
                color = c
                found = True
                break
        if found:
            break
    header = bytes([1, (color >> 8) & 0xFF, color & 0xFF, 0])
    encoded_rows = [encode_nibble_rle([(a + 8) // 17 for _, a in row], 15) for row in rows]
    return pack_rows(header, h, encoded_rows)


def encode_fmt2_minute(w, h, rows):
    header = bytes([2, 0])
    encoded_rows = [encode_nibble_rle([(a + 8) // 17 for _, a in row], 15) for row in rows]
    return pack_rows(header, h, encoded_rows)


def encode_fmt3_hour(w, h, rows, palette):
    or_, og, ob = unpack565(OUTLINE_RGB565)
    header = bytes([3, 0])
    encoded_rows = []
    max_err = (0, 0, 0)
    sum_err = 0
    blended_px = 0
    for y in range(h):
        ir, ig, ib = unpack565(palette[y])
        stream = []
        for c, a in rows[y]:
            if a == 0:
                stream.append(0)
            elif a < 255:
                q = (a * 7 + 127) // 255
                if q < 1:
                    q = 1
                elif q > 7:
                    q = 7
                stream.append(q)
            elif c == palette[y]:
                stream.append(8)
            else:
                cr, cg, cb = unpack565(c)
                best_t = 1
                best_d = 1e9
                for t in range(1, 8):
                    rr = ir + ((or_ - ir) * t + 3) // 7
                    rg = ig + ((og - ig) * t + 3) // 7
                    rb = ib + ((ob - ib) * t + 3) // 7
                    dist = (cr - rr) ** 2 + (cg - rg) ** 2 + (cb - rb) ** 2
                    if dist < best_d:
                        best_d = dist
                        best_t = t
                rr = ir + ((or_ - ir) * best_t + 3) // 7
                rg = ig + ((og - ig) * best_t + 3) // 7
                rb = ib + ((ob - ib) * best_t + 3) // 7
                er, eg, eb = abs(cr - rr), abs(cg - rg), abs(cb - rb)
                max_err = (max(max_err[0], er), max(max_err[1], eg), max(max_err[2], eb))
                sum_err += er + eg + eb
                blended_px += 1
                stream.append(8 + best_t)
        encoded_rows.append(encode_nibble_rle(stream, 8))
    return pack_rows(header, h, encoded_rows), max_err, sum_err, blended_px


def emit(hour_imgs, hour_palette, min_imgs, min_palette, bpm_img):
    header = f"""#pragma once
// GENERATED by src/resources/generate-sport-digits.py -- do not edit by hand.
// Son-build Sport watch face compiled-in 4-bit nibble-RLE hour/minute/bpm images.

#ifdef INFINITIME_SON_BUILD
#include <lvgl/lvgl.h>
#include <cstdint>

namespace Pinetime {{
  namespace Applications {{
    namespace Screens {{
      namespace SportDigits {{
        static constexpr uint8_t kHourRows = {len(hour_palette)};
        static constexpr uint8_t kMinuteRows = {len(min_palette)};
        extern const uint16_t hourRowColors[{len(hour_palette)}];
        extern const uint16_t minuteRowColors[{len(min_palette)}];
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
        f"const uint16_t hourRowColors[{len(hour_palette)}] = {{",
    ]
    for i in range(0, len(hour_palette), 8):
        cpp.append("  " + ", ".join(f"0x{c:04X}" for c in hour_palette[i:i + 8]) + ",")
    cpp.append("};")
    cpp.append("")
    cpp.append(f"const uint16_t minuteRowColors[{len(min_palette)}] = {{")
    for i in range(0, len(min_palette), 8):
        cpp.append("  " + ", ".join(f"0x{c:04X}" for c in min_palette[i:i + 8]) + ",")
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
    parser = argparse.ArgumentParser(description="Generate 4-bit nibble-RLE Sport digit/BPM images")
    parser.parse_args()

    hour_raw = [convert_png(IMAGES / f"sport_h{d}.png") for d in range(10)]
    min_raw = [convert_png(IMAGES / f"sport_m{d}.png") for d in range(10)]
    bpm_raw = convert_png(IMAGES / "sport_bpm.png")

    hour_palette = build_row_palette(hour_raw)
    min_palette = build_row_palette(min_raw)

    hour_imgs = []
    max_err = (0, 0, 0)
    sum_err = 0
    blended_px = 0
    for d, (w, h, rows) in enumerate(hour_raw):
        enc, er, se, bp = encode_fmt3_hour(w, h, rows, hour_palette)
        max_err = (max(max_err[0], er[0]), max(max_err[1], er[1]), max(max_err[2], er[2]))
        sum_err += se
        blended_px += bp
        hour_imgs.append((f"hourDigit{d}", w, h, enc))

    min_imgs = [(f"minuteDigit{d}", w, h, encode_fmt2_minute(w, h, rows)) for d, (w, h, rows) in enumerate(min_raw)]
    bpm_img = ("bpm", bpm_raw[0], bpm_raw[1], encode_fmt1_solid(*bpm_raw))

    emit(hour_imgs, hour_palette, min_imgs, min_palette, bpm_img)

    h_tot = sum(len(x[3]) for x in hour_imgs) + 2 * len(hour_palette)
    m_tot = sum(len(x[3]) for x in min_imgs) + 2 * len(min_palette)
    b_tot = len(bpm_img[3])
    print("Generated 4-bit nibble-RLE SportDigits.h / SportDigits.cpp")
    print(f"  hour digits + palette:   {h_tot} bytes (max blended RGB565 err={max_err}, mean={sum_err/max(1,blended_px):.2f})")
    print(f"  minute digits + palette: {m_tot} bytes")
    print(f"  bpm:                     {b_tot} bytes")
    print(f"  total data+palettes:     {h_tot + m_tot + b_tot} bytes")


if __name__ == "__main__":
    main()
