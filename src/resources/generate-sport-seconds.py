#!/usr/bin/env python3
"""Generate compact lossless RLE LVGL images for Sport seconds digits.

Reads sport_s0.bin .. sport_s9.bin from bin_dir (or with --from-git-ref <ref>,
reads raw payloads from that git commit's SportSeconds.cpp) and emits fmt=1
(lossless RGB565 + alpha RLE) data to src/displayapp/screens/SportSeconds.{h,cpp}.

Format (stored in data[0], with LV_IMG_CF_USER_ENCODED_0, presented as
LV_IMG_CF_TRUE_COLOR_ALPHA: RGB565 hi, lo, alpha):
  Header: [fmt, param, edge_hi, edge_lo]
    fmt = 1: one colour for the whole image; param = 0; edge = image colour
  Then h little-endian uint16 row offsets from the start of the data.
  Row data ops, control byte top 2 bits kind, low 6 bits length-1 (1..64):
    kind 0: transparent run, no payload
    kind 1: opaque row-colour run, no payload
    kind 2: edge-colour literals, 1 alpha byte per pixel (runs 1..63;
            0xBF is an escape followed by hi, lo, alpha for one pixel)
    kind 3: opaque literals, 2 bytes per pixel (colour hi, lo)
"""

import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
REPO = ROOT.parent.parent
SCREENS = REPO / "src" / "displayapp" / "screens"
CF_TRUE_COLOR_ALPHA = 5


def fail(msg):
    sys.exit(f"generate-sport-seconds.py: error: {msg}")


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


def payload_to_rows(w, h, payload):
    rows = []
    for y in range(h):
        row = []
        base = y * w * 3
        for x in range(w):
            i = base + x * 3
            row.append(((payload[i] << 8) | payload[i + 1], payload[i + 2]))
        rows.append(row)
    return rows


def encode_fmt1_solid(w, h, rows, label):
    visible = {c for row in rows for c, a in row if a > 0}
    if len(visible) > 1:
        fail(f"{label} has more than one visible colour")
    color = next(iter(visible)) if visible else 0
    header = bytes([1, 0, (color >> 8) & 0xFF, color & 0xFF])
    encoded_rows = [encode_ops(row, color, color) for row in rows]
    return pack_rows(header, h, encoded_rows)


def decode_rows(data, w, h):
    if len(data) < 4 + 2 * h:
        fail("self-check: truncated header/row offsets")
    fmt, param, edge_hi, edge_lo = data[0], data[1], data[2], data[3]
    if fmt != 1:
        fail(f"self-check: unexpected format {fmt}")
    edge_color = (edge_hi << 8) | edge_lo
    row_color = edge_color
    rows = []
    for y in range(h):
        p = data[4 + 2 * y] | (data[5 + 2 * y] << 8)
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


def verify_decoding(encoded, w, h, rows, label):
    decoded = decode_rows(encoded, w, h)
    if normalized(decoded) != normalized(rows):
        fail(f"{label}: decoded pixels do not match source")


def load_digit_bin(bin_dir, digit):
    path = bin_dir / f"sport_s{digit}.bin"
    raw = path.read_bytes()
    header = struct.unpack_from("<I", raw, 0)[0]
    cf = header & 0x1F
    w = (header >> 10) & 0x7FF
    h = (header >> 21) & 0x7FF
    payload = raw[4:]
    if cf != CF_TRUE_COLOR_ALPHA or w == 0 or h == 0 or w * h * 3 != len(payload):
        fail(f"{path}: unexpected header/payload")
    return w, h, payload


def load_from_cpp_text(txt):
    images = []
    for d in range(10):
        m = re.search(rf'secondDigitData{d}\[\] = \{{(.*?)\}};', txt, re.S)
        dm = re.search(rf'LV_IMG_CF_TRUE_COLOR_ALPHA, 0, 0, (\d+), (\d+)\}},\s*\d+,\s*secondDigitData{d}', txt)
        if not m or not dm:
            fail(f"could not parse raw digit {d}")
        w, h = int(dm.group(1)), int(dm.group(2))
        payload = bytes(int(x) for x in re.findall(r'\d+', m.group(1)))
        if len(payload) != w * h * 3:
            fail(f"raw digit {d} payload length mismatch")
        images.append((d, w, h, payload))
    return images


def emit(images):
    header = """#pragma once
// GENERATED by src/resources/generate-sport-seconds.py -- do not edit by hand.
// Son-build Sport watch face compiled-in lossless RLE seconds digit images.

#ifdef INFINITIME_SON_BUILD
#include <lvgl/lvgl.h>

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace SportAssets {
        extern const lv_img_dsc_t secondDigitImgs[10];
      }
    }
  }
}
#endif
"""
    (SCREENS / "SportSeconds.h").write_text(header)

    cpp = [
        "// GENERATED by src/resources/generate-sport-seconds.py -- do not edit by hand.",
        "#ifdef INFINITIME_SON_BUILD",
        '#include "displayapp/screens/SportSeconds.h"',
        "#include <lvgl/lvgl.h>",
        "#include <cstdint>",
        "",
        "namespace Pinetime {",
        "  namespace Applications {",
        "    namespace Screens {",
        "      namespace SportAssets {",
    ]
    for digit, _, _, encoded in images:
        cpp.append(f"static const uint8_t secondDigitData{digit}[] = {{")
        for i in range(0, len(encoded), 16):
            cpp.append("  " + ", ".join(str(b) for b in encoded[i:i + 16]) + ",")
        cpp.append("};")
        cpp.append("")
    cpp.append("const lv_img_dsc_t secondDigitImgs[10] = {")
    for digit, w, h, encoded in images:
        cpp.append("  {")
        cpp.append(f"    {{LV_IMG_CF_USER_ENCODED_0, 0, 0, {w}, {h}}},")
        cpp.append(f"    {len(encoded)},")
        cpp.append(f"    secondDigitData{digit},")
        cpp.append("  },")
    cpp.extend([
        "};",
        "      }",
        "    }",
        "  }",
        "}",
        "#endif",
        "",
    ])
    (SCREENS / "SportSeconds.cpp").write_text("\n".join(cpp))


def main():
    ap = argparse.ArgumentParser(description="Generate lossless RLE Sport seconds digit images")
    ap.add_argument("bin_dir", type=Path, nargs="?", help="directory containing sport_s0.bin .. sport_s9.bin")
    ap.add_argument("--from-git-ref", type=str, default=None, help="git ref containing raw SportSeconds.cpp")
    args = ap.parse_args()

    if args.from_git_ref:
        txt = subprocess.check_output(
            ["git", "-C", str(REPO), "show", f"{args.from_git_ref}:src/displayapp/screens/SportSeconds.cpp"],
            text=True,
        )
        raw_images = load_from_cpp_text(txt)
    elif args.bin_dir is not None:
        raw_images = [(d, *load_digit_bin(args.bin_dir, d)) for d in range(10)]
    else:
        fail("pass either bin_dir or --from-git-ref <ref>")

    images = []
    raw_total = 0
    enc_total = 0
    for d, w, h, payload in raw_images:
        rows = payload_to_rows(w, h, payload)
        enc = encode_fmt1_solid(w, h, rows, f"second digit {d}")
        verify_decoding(enc, w, h, rows, f"second digit {d}")
        images.append((d, w, h, enc))
        raw_total += len(payload)
        enc_total += len(enc)

    emit(images)
    print(f"Generated lossless RLE SportSeconds.h / SportSeconds.cpp: {raw_total} -> {enc_total} bytes")


if __name__ == "__main__":
    main()
