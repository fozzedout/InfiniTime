#!/usr/bin/env python3
"""Generate compiled-in RLE LVGL images for the Sport watch face digits and BPM.

Reads the source PNGs src/resources/images/sport_h0..9.png, sport_m0..9.png
and sport_bpm.png, converts them with exactly the same RGB565 + alpha byte
mapping as lv_img_conv.py (--color-format CF_TRUE_COLOR_ALPHA
--binary-format ARGB8565_RBSWAP at 16-bit depth), and emits
src/displayapp/screens/SportDigits.{h,cpp}.

Each image is stored losslessly run-length encoded per row, with a uint16_t
little-endian row offset table (relative to the start of the image data):

    control byte c:
      c < 0x80  : literal run of (c + 1) pixels, followed by 3*(c+1) bytes
      c >= 0x80 : run of (c & 0x7F) + 1 copies of the next 3-byte pixel

The generator decodes its own output and checks it against the converted
source pixels. With --bin-dir <dir> it also checks the conversion byte-for-byte
against the littlefs .bin files (sport_*.bin) in that directory when present.

Run from anywhere:
    python3 src/resources/generate-sport-digits.py [--bin-dir <dir-with-sport_*.bin>]
"""

import argparse
import decimal
import struct
import sys
from decimal import Decimal
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent          # src/resources
REPO = ROOT.parent.parent                        # InfiniTime
IMAGES = ROOT / "images"
SCREENS = REPO / "src" / "displayapp" / "screens"

CF_TRUE_COLOR_ALPHA = 5


def fail(msg):
    sys.exit(f"generate-sport-digits.py: error: {msg}")


def classify_pixel(value, bits):
    # Same school-rounding as src/resources/lv_img_conv.py.
    tmp = 1 << (8 - bits)
    val = int(Decimal(value / tmp).quantize(Decimal("1"), rounding=decimal.ROUND_HALF_UP)) * tmp
    if val < 0:
        val = 0
    return val


def convert_png(path):
    """Return (w, h, pixels) with 3 bytes/pixel: RGB565 MSB, LSB, then alpha."""
    if not path.is_file():
        fail(f"missing input image {path}")
    img = Image.open(path)
    if img.mode != "RGBA":
        img = img.convert("RGBA")
    w, h = img.size
    px = img.load()
    data = bytearray(w * h * 3)
    i = 0
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            r_act = min(classify_pixel(r, 5), 0xF8)
            g_act = min(classify_pixel(g, 6), 0xFC)
            b_act = min(classify_pixel(b, 5), 0xF8)
            c16 = (r_act << 8) | (g_act << 3) | (b_act >> 3)
            data[i] = (c16 >> 8) & 0xFF
            data[i + 1] = c16 & 0xFF
            data[i + 2] = a
            i += 3
    return w, h, bytes(data)


def encode_row(row, w):
    pixels = [row[i * 3:i * 3 + 3] for i in range(w)]
    out = bytearray()
    i = 0
    while i < w:
        j = i + 1
        while j < w and j - i < 128 and pixels[j] == pixels[i]:
            j += 1
        run = j - i
        if run >= 2:
            out.append(0x80 | (run - 1))
            out.extend(pixels[i])
            i = j
        else:
            start = i
            i += 1
            while i < w and i - start < 128:
                if i + 1 < w and pixels[i] == pixels[i + 1]:
                    break
                i += 1
            n = i - start
            out.append(n - 1)
            for k in range(start, i):
                out.extend(pixels[k])
    return bytes(out)


def encode_image(w, h, pixels):
    rows = []
    for y in range(h):
        row = pixels[y * w * 3:(y + 1) * w * 3]
        rows.append(encode_row(row, w))
    offset = 2 * h
    offsets = []
    for row in rows:
        if offset > 0xFFFF:
            fail(f"image row offset {offset} does not fit uint16_t")
        offsets.append(offset)
        offset += len(row)
    data = bytearray()
    for off in offsets:
        data.extend(struct.pack("<H", off))
    for row in rows:
        data.extend(row)
    return bytes(data)


def decode_image(data, w, h):
    """Mirror of the C++ SportRle decoder; used for the generator self-check."""
    if len(data) < 2 * h:
        fail("encoded data shorter than row offset table")
    out = bytearray()
    for y in range(h):
        off = struct.unpack_from("<H", data, 2 * y)[0]
        if off < 2 * h or off >= len(data):
            fail(f"row {y} offset {off} out of range ({len(data)} bytes)")
        p = off
        row = bytearray()
        col = 0
        while col < w:
            if p >= len(data):
                fail(f"row {y} truncated at column {col}")
            ctrl = data[p]
            p += 1
            if ctrl & 0x80:
                n = (ctrl & 0x7F) + 1
                if p + 3 > len(data) or col + n > w:
                    fail(f"row {y} bad pixel run at column {col}")
                row.extend(data[p:p + 3] * n)
                p += 3
                col += n
            else:
                n = ctrl + 1
                if p + n * 3 > len(data) or col + n > w:
                    fail(f"row {y} bad literal run at column {col}")
                row.extend(data[p:p + n * 3])
                p += n * 3
                col += n
        out.extend(row)
    return bytes(out)


def verify_against_bin(bin_dir, name, w, h, pixels):
    path = bin_dir / f"{name}.bin"
    if not path.is_file():
        return None
    raw = path.read_bytes()
    if len(raw) < 4:
        fail(f"{path}: shorter than the 4-byte LVGL header")
    header = struct.unpack_from("<I", raw, 0)[0]
    cf = header & 0x1F
    wb = (header >> 10) & 0x7FF
    hb = (header >> 21) & 0x7FF
    if cf != CF_TRUE_COLOR_ALPHA or wb != w or hb != h:
        fail(f"{path}: header mismatch cf={cf} {wb}x{hb}, expected {CF_TRUE_COLOR_ALPHA} {w}x{h}")
    if raw[4:] != pixels:
        for i, (a, b) in enumerate(zip(raw[4:], pixels)):
            if a != b:
                byte_off = i
                px = byte_off // 3
                fail(f"{path}: payload differs at byte {byte_off} "
                     f"(pixel {px % w},{px // w}, channel {byte_off % 3}): bin={a} converted={b}")
        fail(f"{path}: payload length {len(raw) - 4} != converted {len(pixels)}")
    return len(pixels)


def emit(images):
    header = """#pragma once
// GENERATED by src/resources/generate-sport-digits.py -- do not edit by hand.
// Son-build Sport watch face compiled-in hour/minute/bpm images (RLED, LV_IMG_CF_USER_ENCODED_0).

#ifdef INFINITIME_SON_BUILD
#include <lvgl/lvgl.h>

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace SportDigits {
        extern const lv_img_dsc_t hourDigitImgs[10];
        extern const lv_img_dsc_t minuteDigitImgs[10];
        extern const lv_img_dsc_t bpmImg;
      }
    }
  }
}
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
    ]
    for name, w, h, encoded in images:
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

    emit_descriptor_array("hourDigitImgs", images[0:10])
    emit_descriptor_array("minuteDigitImgs", images[10:20])
    bpm = images[20]
    cpp.extend([
        "const lv_img_dsc_t bpmImg = {",
        f"  {{LV_IMG_CF_USER_ENCODED_0, 0, 0, {bpm[1]}, {bpm[2]}}},",
        f"  {len(bpm[3])},",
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
    ap = argparse.ArgumentParser(description="Generate compiled-in RLE Sport digit/BPM images")
    ap.add_argument("--bin-dir", type=Path, default=None,
                    help="optional directory with sport_*.bin files to verify conversion byte-exactly")
    args = ap.parse_args()

    sources = (
        [(f"hourDigit{d}", f"sport_h{d}") for d in range(10)] +
        [(f"minuteDigit{d}", f"sport_m{d}") for d in range(10)] +
        [("bpm", "sport_bpm")]
    )
    images = []
    total_encoded = 0
    total_raw = 0
    verified_bins = 0
    for var_name, src_name in sources:
        w, h, pixels = convert_png(IMAGES / f"{src_name}.png")
        encoded = encode_image(w, h, pixels)
        decoded = decode_image(encoded, w, h)
        if decoded != pixels:
            fail(f"self-check failed for {src_name}: RLE round-trip differs")
        if args.bin_dir is not None:
            checked = verify_against_bin(args.bin_dir, src_name, w, h, pixels)
            if checked is not None:
                verified_bins += 1
        images.append((var_name, w, h, encoded))
        total_encoded += len(encoded)
        total_raw += len(pixels)

    emit(images)

    print("Generated SportDigits.h / SportDigits.cpp from", IMAGES)
    for var_name, w, h, encoded in images:
        print(f"  {var_name}: {w}x{h}, encoded {len(encoded)} bytes")
    print(f"  total raw: {total_raw} bytes, total encoded: {total_encoded} bytes")
    print(f"  self-check: all {len(images)} images decode back to the converted source pixels")
    if args.bin_dir is not None:
        print(f"  byte-exact .bin verification: {verified_bins} files matched in {args.bin_dir}")


if __name__ == "__main__":
    main()
