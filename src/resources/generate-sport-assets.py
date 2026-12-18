#!/usr/bin/env python3
"""Generate the Sport watch-face's raster assets.

LVGL 7 on InfiniTime cannot draw gradient-filled / skewed / outlined text, so the
hero clock digits are rendered here (Python 3 + Pillow, using Inter Display Black
with tabular numerals, matching the v5d mockup SVG) as per-digit RGBA PNGs that
generate-img.py folds into the external resource package.

The same script emits the tiny alpha-mask icons (recolourable in LVGL) and the
digit placement tables as C++ into src/displayapp/screens/SportAssets.{h,cpp},
and registers the remaining external images in images.json (seconds digits and
the Inter fonts are compiled into the firmware for the son build).

Run from anywhere:
    python3 src/resources/generate-sport-assets.py
"""

import json
import math
import os
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent          # src/resources
REPO = ROOT.parent.parent                        # InfiniTime
IMG_DIR = ROOT / "images"
SCREENS = REPO / "src" / "displayapp" / "screens"

FONT_DISPLAY = "/usr/share/fonts/rsms-inter-fonts/InterDisplay-Black.ttf"
FONT_TEXT = "/usr/share/fonts/rsms-inter-fonts/Inter-Bold.ttf"

S = 4  # supersampling factor for vector masks / Downsample with BOX


def hex_rgb(h):
    h = h.lstrip("#")
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


def lerp_stops(stops, t):
    if t <= stops[0][0]:
        return stops[0][1]
    for i in range(1, len(stops)):
        if t <= stops[i][0]:
            p0, c0 = stops[i - 1]
            p1, c1 = stops[i]
            f = (t - p0) / (p1 - p0) if p1 > p0 else 0.0
            return tuple(round(c0[k] + (c1[k] - c0[k]) * f) for k in range(3))
    return stops[-1][1]


# ---------------------------------------------------------------------------
# Clock / text glyph rendering
# ---------------------------------------------------------------------------

def _font(size, scaled=True):
    return ImageFont.truetype(FONT_DISPLAY, int(round(size * (S if scaled else 1))))


def _render_glyph_mask(ch, size, features, skew, stroke_w, y_bounds=None):
    """Render one glyph (pen x=0, baseline y=0) skewed about the baseline.

    Returns 1x alpha arrays for fill and stroke-union masks, plus the integer
    offset of the cropped array relative to the pen origin / baseline.  The
    masks cover a common bounding canvas from a generous high-res canvas.
    """
    f = _font(size, True)
    f1 = _font(size, False)
    feats = features if features else None
    advance = f1.getlength(ch, features=feats)
    if ch == " ":
        return None, None, 0, 0, advance

    By = 120 * S
    Bx = 60 * S
    W, H = 300 * S, 240 * S
    fill = Image.new("L", (W, H), 0)
    ImageDraw.Draw(fill).text((Bx, By), ch, font=f, fill=255, anchor="ls", features=feats)
    if stroke_w > 0:
        strk = Image.new("L", (W, H), 0)
        # Pillow's stroke_width is the outward border on each side; SVG stroke-width 2
        # (centred) shows 1 px outside the fill.
        ImageDraw.Draw(strk).text((Bx, By), ch, font=f, fill=255, anchor="ls", features=feats,
                                  stroke_width=max(1, int(round(stroke_w * S))), stroke_fill=255)
    else:
        strk = Image.new("L", (W, H), 0)

    t = math.tan(math.radians(skew))
    coeff = (1, -t, t * By, 0, 1, 0)
    fill_s = fill.transform((W, H), Image.AFFINE, coeff, resample=Image.BICUBIC)
    strk_s = strk.transform((W, H), Image.AFFINE, coeff, resample=Image.BICUBIC) if stroke_w > 0 else strk
    union = ImageChops.lighter(fill_s, strk_s)
    bbox = union.getbbox()
    if bbox is None:
        return None, None, 0, 0, advance
    x0, y0, x1, y1 = bbox
    cx0 = (x0 // S) * S
    cy0 = (y0 // S) * S
    cx1 = ((x1 + S - 1) // S) * S
    cy1 = ((y1 + S - 1) // S) * S
    w = (cx1 - cx0) // S
    h = (cy1 - cy0) // S
    fa = fill_s.crop((cx0, cy0, cx1, cy1)).resize((w, h), Image.BOX)
    sa = strk_s.crop((cx0, cy0, cx1, cy1)).resize((w, h), Image.BOX) if stroke_w > 0 else None
    fa = __import__("numpy").array(fa, dtype="float32") / 255.0
    sa = __import__("numpy").array(sa, dtype="float32") / 255.0 if sa is not None else None
    xoff = cx0 / S - Bx / S
    yoff = cy0 / S - By / S
    return fa, sa, xoff, yoff, advance


def _common_y_bounds(chars, size, features, skew, stroke_w):
    ymin, ymax = 1e9, -1e9
    for ch in chars:
        fa, sa, xoff, yoff, adv = _render_glyph_mask(ch, size, features, skew, stroke_w)
        if fa is None:
            continue
        alpha = fa if sa is None else __import__("numpy").maximum(fa, sa)
        ys = __import__("numpy").where(alpha.max(axis=1) > 0.01)[0]
        if len(ys):
            ymin = min(ymin, yoff + ys.min())
            ymax = max(ymax, yoff + ys.max() + 1)
    return ymin, ymax


def _paint_glyph(fa, sa, xoff, yoff, y_bounds, stops, solid_color):
    """Turn masks into straight-alpha RGBA uint8 array + tight trim offset."""
    import numpy as np
    h, w = fa.shape
    rgba = np.zeros((h, w, 4), dtype=np.float32)  # premultiplied
    y0, y1 = y_bounds
    for row in range(h):
        t = (yoff + row + 0.5 - y0) / (y1 - y0)
        t = max(0.0, min(1.0, t))
        if solid_color is not None:
            col = np.array(hex_rgb(solid_color), dtype=np.float32)
        else:
            col = np.array(lerp_stops(stops, t), dtype=np.float32)
        if sa is not None:
            a_s = sa[row][:, None]
            outline = np.array(hex_rgb("E6E8E6"), dtype=np.float32)
            rgba[row, :, :3] = outline * a_s + rgba[row, :, :3] * (1 - a_s)
            rgba[row, :, 3:4] = a_s + rgba[row, :, 3:4] * (1 - a_s)
        a_f = fa[row][:, None]
        rgba[row, :, :3] = col * a_f + rgba[row, :, :3] * (1 - a_f)
        rgba[row, :, 3:4] = a_f + rgba[row, :, 3:4] * (1 - a_f)
    alpha = rgba[:, :, 3]
    m = alpha > 0.004
    ys, xs = np.where(m)
    bx0, bx1 = int(xs.min()), int(xs.max()) + 1
    by0, by1 = int(ys.min()), int(ys.max()) + 1
    sub = rgba[by0:by1, bx0:bx1]
    aa = sub[:, :, 3]
    rgb = np.where(aa[:, :, None] > 0, sub[:, :, :3] / np.maximum(aa[:, :, None], 1e-6), 0)
    out = np.zeros((by1 - by0, bx1 - bx0, 4), dtype=np.uint8)
    out[:, :, :3] = np.clip(np.round(rgb), 0, 255).astype(np.uint8)
    out[:, :, 3] = np.clip(np.round(aa * 255), 0, 255).astype(np.uint8)
    return out, xoff + bx0, yoff + by0


def render_style_digits(style, chars="0123456789"):
    """Render each digit of a clock style to PNG; return metadata list and common advance."""
    import numpy as np
    size = style["size"]
    features = style.get("features")
    skew = style.get("skew", 0)
    stroke_w = style.get("stroke_w", 0)
    stops = style.get("stops", [])
    solid = style.get("solid")
    spaced = style.get("spacing", 0.0)
    y_bounds = _common_y_bounds(chars, size, features, skew, stroke_w)
    metas = []
    advances = []
    for ch in chars:
        fa, sa, xoff, yoff, adv = _render_glyph_mask(ch, size, features, skew, stroke_w)
        arr, ix, iy = _paint_glyph(fa, sa, xoff, yoff, y_bounds, stops, solid)
        name = f"{style['prefix']}{ch}"
        Image.fromarray(arr, "RGBA").save(IMG_DIR / f"{name}.png")
        style["images"].append(name)
        h, w = arr.shape[:2]
        metas.append({
            "ch": ch, "w": w, "h": h,
            "xOff": int(round(ix)), "yOff": int(round(iy)),
            "advQ8": int(round(adv * 256)),
        })
        advances.append(adv)
    # tabular numerals should all share a width; assert so the C++ layout can use first
    assert max(advances) - min(advances) < 0.01, (style["prefix"], advances)
    style["metas"] = metas
    style["advance"] = advances[0]
    return metas


def render_bpm_image():
    """Static 'BPM' caption (Inter Bold 9.5px, letter-spacing .08em, #D8E67A)."""
    import numpy as np
    size = 9.5
    spacing = 0.08 * size
    f = ImageFont.truetype(FONT_TEXT, int(round(size * S)))
    padv = {"B": 0, "P": 0, "M": 0}
    # advances at 1x for pen layout
    f1 = ImageFont.truetype(FONT_TEXT, size)
    adv = [f1.getlength(ch) for ch in "BPM"]
    W, H = 120 * S, 80 * S
    Bx, By = 30 * S, 50 * S
    mask = Image.new("L", (W, H), 0)
    d = ImageDraw.Draw(mask)
    pen = 0.0
    for i, ch in enumerate("BPM"):
        d.text((Bx + pen * S, By), ch, font=f, fill=255, anchor="ls")
        pen += adv[i] + (spacing if i < 2 else 0.0)
    a = np.array(mask.resize((120, 80), Image.BOX), dtype=np.float32) / 255.0
    ys, xs = np.where(a > 0.01)
    x0, x1 = int(xs.min()), int(xs.max()) + 1
    y0, y1 = int(ys.min()), int(ys.max()) + 1
    sub = a[y0:y1, x0:x1]
    out = np.zeros((y1 - y0, x1 - x0, 4), dtype=np.uint8)
    out[:, :, :3] = hex_rgb("D8E67A")
    out[:, :, 3] = np.clip(np.round(sub * 255), 0, 255).astype(np.uint8)
    Image.fromarray(out, "RGBA").save(IMG_DIR / "sport_bpm.png")
    return x0 - Bx // S, y0 - By // S, x1 - x0, y1 - y0


# ---------------------------------------------------------------------------
# Vector alpha icons (drawn in screen coordinates on a 240x240 canvas)
# ---------------------------------------------------------------------------

def _ellipse_poly(cx, cy, rx, ry, rot_deg=0.0, n=32):
    r = math.radians(rot_deg)
    cr, sr = math.cos(r), math.sin(r)
    pts = []
    for i in range(n):
        a = 2 * math.pi * i / n
        x = rx * math.cos(a)
        y = ry * math.sin(a)
        pts.append((cx + x * cr - y * sr, cy + x * sr + y * cr))
    return pts


def _bezier(p0, p1, p2, p3, n=24):
    pts = []
    for i in range(1, n + 1):
        t = i / n
        mt = 1 - t
        x = mt**3 * p0[0] + 3 * mt**2 * t * p1[0] + 3 * mt * t**2 * p2[0] + t**3 * p3[0]
        y = mt**3 * p0[1] + 3 * mt**2 * t * p1[1] + 3 * mt * t**2 * p2[1] + t**3 * p3[1]
        pts.append((x, y))
    return pts


def _arc_points(p0, rx, ry, xrot, large_arc, sweep, p1, n=24):
    # SVG endpoint-to-center arc conversion
    phi = math.radians(xrot)
    cphi, sphi = math.cos(phi), math.sin(phi)
    dx2, dy2 = (p0[0] - p1[0]) / 2.0, (p0[1] - p1[1]) / 2.0
    x1p = cphi * dx2 + sphi * dy2
    y1p = -sphi * dx2 + cphi * dy2
    rx, ry = abs(rx), abs(ry)
    lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry)
    if lam > 1:
        rx *= math.sqrt(lam)
        ry *= math.sqrt(lam)
    num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p
    den = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    coef = math.sqrt(max(0.0, num / den)) if den else 0.0
    if large_arc == sweep:
        coef = -coef
    cxp = coef * rx * y1p / ry
    cyp = -coef * ry * x1p / rx
    cx = cphi * cxp - sphi * cyp + (p0[0] + p1[0]) / 2.0
    cy = sphi * cxp + cphi * cyp + (p0[1] + p1[1]) / 2.0
    def ang(ux, uy, vx, vy):
        dot = ux * vx + uy * vy
        lens = math.hypot(ux, uy) * math.hypot(vx, vy)
        a = math.acos(max(-1.0, min(1.0, dot / lens)))
        return -a if ux * vy - uy * vx < 0 else a
    theta1 = ang(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry)
    dtheta = ang((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry)
    if not sweep and dtheta > 0:
        dtheta -= 2 * math.pi
    elif sweep and dtheta < 0:
        dtheta += 2 * math.pi
    pts = []
    for i in range(1, n + 1):
        th = theta1 + dtheta * i / n
        x = cx + rx * math.cos(th) * cphi - ry * math.sin(th) * sphi
        y = cy + rx * math.cos(th) * sphi + ry * math.sin(th) * cphi
        pts.append((x, y))
    return pts


class IconCanvas:
    def __init__(self):
        self.img = Image.new("L", (240 * S, 240 * S), 0)
        self.d = ImageDraw.Draw(self.img)

    def _p(self, pt):
        return (pt[0] * S, pt[1] * S)

    def poly(self, pts, fill=255):
        self.d.polygon([self._p(p) for p in pts], fill=fill)

    def ellipse(self, cx, cy, rx, ry, rot=0.0, fill=255):
        self.poly(_ellipse_poly(cx, cy, rx, ry, rot), fill)

    def stroke(self, pts, width, fill=255, closed=False, round_caps=True):
        p = [self._p(x) for x in pts]
        if closed:
            p = p + [p[0]]
        w = max(1, int(round(width * S)))
        self.d.line(p, fill=fill, width=w, joint="curve")
        if round_caps:
            r = width * S / 2.0
            ends = p + ([p[0]] if closed else [])
            for x, y in ends:
                self.d.ellipse((x - r, y - r, x + r, y + r), fill=fill)

    def ring(self, cx, cy, r, width, fill=255):
        w = max(1, int(round(width * S)))
        rr = r * S
        box = ((cx - r) * S, (cy - r) * S, (cx + r) * S, (cy + r) * S)
        self.d.ellipse(box, outline=fill, width=w)

    def rrect(self, x, y, w, h, r, width=None, fill=255):
        box = (x * S, y * S, (x + w) * S, (y + h) * S)
        if width is None:
            self.d.rounded_rectangle(box, radius=r * S, fill=fill)
        else:
            self.d.rounded_rectangle(box, radius=r * S, outline=fill, width=max(1, int(round(width * S))))

    def crop(self):
        import numpy as np
        a = np.array(self.img.resize((240, 240), Image.BOX), dtype=np.uint8)
        ys, xs = np.where(a > 0)
        if not len(xs):
            raise RuntimeError("empty icon")
        x0, x1 = int(xs.min()), int(xs.max()) + 1
        y0, y1 = int(ys.min()), int(ys.max()) + 1
        sub = a[y0:y1, x0:x1]
        return sub, x0, y0


def _cloud_poly(ox, oy):
    # SVG path: M4.5 10.5 H12.2 A2.2 2.2 0 0 0 12.4 6.2 A3 3 0 0 0 6.8 5.2 A2.5 2.5 0 0 0 4.5 10.5 Z
    p = [(ox + 4.5, oy + 10.5)]
    p.append((ox + 12.2, oy + 10.5))
    p += _arc_points((ox + 12.2, oy + 10.5), 2.2, 2.2, 0, 0, 0, (ox + 12.4, oy + 6.2))
    p += _arc_points((ox + 12.4, oy + 6.2), 3.0, 3.0, 0, 0, 0, (ox + 6.8, oy + 5.2))
    p += _arc_points((ox + 6.8, oy + 5.2), 2.5, 2.5, 0, 0, 0, (ox + 4.5, oy + 10.5))
    return p


def make_icons():
    icons = {}

    # Footprints (outer/steps symbol), screen coords from v5d SVG.
    c = IconCanvas()
    c.ellipse(108.7, 222.4, 1.35, 2.1, -8)
    c.ellipse(109.1, 226.0, 1.05, 1.25)
    c.ellipse(113.1, 224.2, 1.35, 2.1, 8)
    c.ellipse(112.7, 227.8, 1.05, 1.25)
    icons["footprints"] = c.crop()

    # Route / start-to-pin (distance symbol).
    c = IconCanvas()
    c.ellipse(106.5, 212.8, 1.4, 1.4)
    pts = [(106.5, 212.8)] + _bezier((106.5, 212.8), (107.2, 206.2), (113.8, 211.8), (114.8, 205.6), 28)
    c.stroke(pts, 1.45, round_caps=True)
    c.ring(115.0, 205.4, 1.8, 1.35)
    icons["route"] = c.crop()

    # Stopwatch / timer (active-time symbol).
    c = IconCanvas()
    c.stroke([(109.2, 187.4), (112.8, 187.4)], 1.35)
    c.stroke([(111.0, 187.4), (111.0, 188.7)], 1.35)
    c.ring(111.0, 193.5, 4.3, 1.45)
    c.stroke([(111.0, 193.5), (111.0, 190.8)], 1.35)
    c.stroke([(111.0, 193.5), (113.2, 194.6)], 1.35)
    icons["stopwatch"] = c.crop()

    # Heart in the HR button.
    c = IconCanvas()
    p = [(145, 206.5)]
    p += _bezier((145, 206.5), (145, 206.5), (136, 200.8), (136, 194.6), 24)
    p += _bezier((136, 194.6), (136, 191.5), (138.4, 189.2), (141.3, 189.2), 24)
    p += _bezier((141.3, 189.2), (143.1, 189.2), (144.3, 190.2), (145, 191.3), 16)
    p += _bezier((145, 191.3), (145.7, 190.2), (146.9, 189.2), (148.7, 189.2), 16)
    p += _bezier((148.7, 189.2), (151.6, 189.2), (154, 191.5), (154, 194.6), 24)
    p += _bezier((154, 194.6), (154, 200.8), (145, 206.5), (145, 206.5), 24)
    c.poly(p)
    icons["heart"] = c.crop()

    # Chevron '>' in HR button.
    c = IconCanvas()
    c.stroke([(216, 192), (222.5, 198), (216, 204)], 2.2)
    icons["chevron"] = c.crop()

    # Weather: sun + cloud (matches mockup).
    def sun(c, ox, oy, rays=True):
        c.ellipse(ox + 5.5, oy + 4.5, 2.6, 2.6)
        if rays:
            for a, b in [((5.5, 0.3), (5.5, 1.2)), ((1.3, 4.5), (2.2, 4.5)),
                         ((2.4, 1.6), (3.1, 2.3)), ((8.6, 1.6), (7.9, 2.3))]:
                c.stroke([(ox + a[0], oy + a[1]), (ox + b[0], oy + b[1])], 1.2)

    def cloud(c, ox, oy):
        c.poly(_cloud_poly(ox, oy))

    c = IconCanvas()
    sun(c, 67, 130)
    cloud(c, 67, 130)
    icons["weather_suncloud"] = c.crop()

    def draw_weather_clear():
        c = IconCanvas()
        sun(c, 67, 130)
        return c.crop()
    icons["weather_sun"] = draw_weather_clear()

    def draw_weather_cloud():
        c = IconCanvas()
        cloud(c, 67, 130)
        return c.crop()
    icons["weather_cloud"] = draw_weather_cloud()

    def draw_weather_rain():
        c = IconCanvas()
        cloud(c, 67, 130)
        for x in (7.0, 10.0, 13.0):
            c.stroke([(67 + x + 0.5, 141.3), (67 + x - 0.4, 143.2)], 1.2)
        return c.crop()
    icons["weather_rain"] = draw_weather_rain()

    def draw_weather_storm():
        c = IconCanvas()
        cloud(c, 67, 130)
        c.poly([(67 + 9.0, 139.5), (67 + 7.4, 143.0), (67 + 9.0, 143.0),
                (67 + 8.0, 146.0), (67 + 11.0, 141.8), (67 + 9.3, 141.8), (67 + 10.2, 139.5)])
        return c.crop()
    icons["weather_storm"] = draw_weather_storm()

    def draw_weather_snow():
        c = IconCanvas()
        cloud(c, 67, 130)
        for x in (7.5, 10.5, 13.5):
            c.ellipse(67 + x, 142.3, 0.8, 0.8)
        return c.crop()
    icons["weather_snow"] = draw_weather_snow()

    # Battery frame (outline + terminal); inner charge bar is a recoloured LVGL obj.
    c = IconCanvas()
    c.rrect(66.5, 157.0, 13.5, 8.5, 1.8, width=1.3)
    c.rrect(80.5, 159.2, 1.6, 4.0, 0.6)
    icons["battery_frame"] = c.crop()

    return icons


# ---------------------------------------------------------------------------
# Emit C++ assets
# ---------------------------------------------------------------------------

def emit_assets(styles, icons, bpm_meta):
    def glyph_array(name, style):
        lines = [f"const Glyph {name}[10] = {{"]
        for m in style["metas"]:
            lines.append("  {%d, %d, %d, %d, %d}," % (m["xOff"], m["yOff"], m["w"], m["h"], m["advQ8"]))
        lines.append("};")
        return "\n".join(lines)

    header = """#pragma once
// GENERATED by src/resources/generate-sport-assets.py -- do not edit by hand.
// Son-build Sport watch face assets (alpha icons + digit placement metadata).

#include <lvgl/lvgl.h>
#include <cstdint>

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace SportAssets {
        struct Glyph {
          int8_t xOff;   // image left relative to pen origin
          int8_t yOff;   // image top relative to baseline (negative = above)
          uint8_t w;
          uint8_t h;
          uint16_t advQ8; // pen advance in 1/256 px
        };
        struct Icon {
          const lv_img_dsc_t* img;
          int16_t x;
          int16_t y;
        };

        extern const Glyph hourDigits[10];
        extern const Glyph minuteDigits[10];
        extern const Glyph secondDigits[10];
        extern const int16_t hourSpacingQ8;
        extern const int16_t minuteSpacingQ8;
        extern const int16_t secondSpacingQ8;

        extern const int16_t bpmXOff;
        extern const int16_t bpmYOff;
        extern const uint8_t bpmW;
        extern const uint8_t bpmH;

        extern const lv_img_dsc_t iconFootprints;
        extern const lv_img_dsc_t iconRoute;
        extern const lv_img_dsc_t iconStopwatch;
        extern const lv_img_dsc_t iconHeart;
        extern const lv_img_dsc_t iconChevron;
        extern const lv_img_dsc_t iconWeatherSuncloud;
        extern const lv_img_dsc_t iconWeatherSun;
        extern const lv_img_dsc_t iconWeatherCloud;
        extern const lv_img_dsc_t iconWeatherRain;
        extern const lv_img_dsc_t iconWeatherStorm;
        extern const lv_img_dsc_t iconWeatherSnow;
        extern const lv_img_dsc_t iconBatteryFrame;

        extern const Icon iconSymbolFootprints;
        extern const Icon iconSymbolRoute;
        extern const Icon iconSymbolStopwatch;
        extern const lv_img_dsc_t* const weatherIcons[6];
        extern const int16_t weatherIconX[6];
        extern const int16_t weatherIconY[6];
        extern const int16_t heartIconX, heartIconY;
        extern const int16_t chevronIconX, chevronIconY;
        extern const int16_t batteryFrameX, batteryFrameY;
      }
    }
  }
}
"""
    cpp = ["""// GENERATED by src/resources/generate-sport-assets.py -- do not edit by hand.
#ifdef INFINITIME_SON_BUILD
#include "displayapp/screens/SportAssets.h"
#include <cstdint>

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace SportAssets {
"""]
    cpp.append(glyph_array("hourDigits", styles["hour"]))
    cpp.append(glyph_array("minuteDigits", styles["minute"]))
    cpp.append(glyph_array("secondDigits", styles["second"]))
    cpp.append(f"const int16_t hourSpacingQ8 = {int(round(-2.0*256))};")
    cpp.append(f"const int16_t minuteSpacingQ8 = {int(round(-2.0*256))};")
    cpp.append(f"const int16_t secondSpacingQ8 = {int(round(-0.5*256))};")
    cpp.append(f"const int16_t bpmXOff = {bpm_meta[0]};")
    cpp.append(f"const int16_t bpmYOff = {bpm_meta[1]};")
    cpp.append(f"const uint8_t bpmW = {bpm_meta[2]};")
    cpp.append(f"const uint8_t bpmH = {bpm_meta[3]};")

    def emit_icon(name, key):
        arr, x, y = icons[key]
        h, w = arr.shape
        # LV_IMG_CF_ALPHA is disabled in InfiniTime's lv_conf.h (stock build keeps its own
        # lv_conf), so encode icons as LV_IMG_CF_INDEXED_4BIT: a 16-entry white palette
        # whose alpha gives 16 antialias levels, then 4-bit packed indices. LVGL's
        # image_recolor style recolours the white palette entries to the face colour.
        # Palette: 16 * lv_color32_t {blue, green, red, alpha}.
        data = bytearray()
        for i in range(16):
            data += bytes((255, 255, 255, int(round(i * 255 / 15))))
        for row in arr:
            packed = bytearray((w + 1) // 2)
            for px in range(w):
                idx = int(round(int(row[px]) * 15 / 255))
                if px & 1:
                    packed[px >> 1] |= idx & 0x0F
                else:
                    packed[px >> 1] |= (idx & 0x0F) << 4
            data += packed
        cpp.append(f"static const uint8_t {name}_map[] = {{")
        for i in range(0, len(data), 16):
            cpp.append("  " + ", ".join(str(v) for v in data[i:i + 16]) + ",")
        cpp.append("};")
        cpp.append(f"const lv_img_dsc_t {name} = {{")
        cpp.append(f"  {{LV_IMG_CF_INDEXED_4BIT, 0, 0, {w}, {h}}},")
        cpp.append(f"  {len(data)},")
        cpp.append(f"  {name}_map,")
        cpp.append("};")
        return x, y

    fps = emit_icon("iconFootprints", "footprints")
    route = emit_icon("iconRoute", "route")
    stop = emit_icon("iconStopwatch", "stopwatch")
    heart = emit_icon("iconHeart", "heart")
    chev = emit_icon("iconChevron", "chevron")
    ws = emit_icon("iconWeatherSuncloud", "weather_suncloud")
    wsun = emit_icon("iconWeatherSun", "weather_sun")
    wcl = emit_icon("iconWeatherCloud", "weather_cloud")
    wrain = emit_icon("iconWeatherRain", "weather_rain")
    wstorm = emit_icon("iconWeatherStorm", "weather_storm")
    wsnow = emit_icon("iconWeatherSnow", "weather_snow")
    batt = emit_icon("iconBatteryFrame", "battery_frame")

    cpp.append(f"const Icon iconSymbolFootprints = {{&iconFootprints, {fps[0]}, {fps[1]}}};")
    cpp.append(f"const Icon iconSymbolRoute = {{&iconRoute, {route[0]}, {route[1]}}};")
    cpp.append(f"const Icon iconSymbolStopwatch = {{&iconStopwatch, {stop[0]}, {stop[1]}}};")
    cpp.append(f"const int16_t heartIconX = {heart[0]}, heartIconY = {heart[1]};")
    cpp.append(f"const int16_t chevronIconX = {chev[0]}, chevronIconY = {chev[1]};")
    cpp.append(f"const int16_t batteryFrameX = {batt[0]}, batteryFrameY = {batt[1]};")
    order = [("suncloud", ws), ("sun", wsun), ("cloud", wcl), ("rain", wrain), ("storm", wstorm), ("snow", wsnow)]
    names = ["iconWeatherSuncloud", "iconWeatherSun", "iconWeatherCloud", "iconWeatherRain", "iconWeatherStorm", "iconWeatherSnow"]
    cpp.append("const lv_img_dsc_t* const weatherIcons[6] = {" + ", ".join("&" + n for n in names) + "};")
    cpp.append("const int16_t weatherIconX[6] = {" + ", ".join(str(v[0]) for _, v in order) + "};")
    cpp.append("const int16_t weatherIconY[6] = {" + ", ".join(str(v[1]) for _, v in order) + "};")
    cpp.append("""      }
    }
  }
}
#endif
""")
    (SCREENS / "SportAssets.h").write_text(header)
    (SCREENS / "SportAssets.cpp").write_text("\n".join(cpp) + "\n")


def update_json_lists(styles):
    # images.json. Seconds digits are compiled into the firmware (SportSeconds.cpp) and the
    # remaining font/seconds external resources are marked obsolete, so don't re-register them.
    images_path = ROOT / "images.json"
    images = json.loads(images_path.read_text())
    for k in list(images.keys()):
        if k.startswith("sport_"):
            del images[k]
    names = []
    for st in styles.values():
        names.extend(st["images"])
    names.append("sport_bpm")
    for name in names:
        if name.startswith("sport_s"):
            continue
        images[name] = {
            "sources": f"images/{name}.png",
            "color_format": "CF_TRUE_COLOR_ALPHA",
            "output_format": "bin",
            "binary_format": "ARGB8565_RBSWAP",
            "target_path": "/images/",
        }
    images_path.write_text(json.dumps(images, indent=3).replace('": {', '" : {') + "\n")


def main():
    IMG_DIR.mkdir(parents=True, exist_ok=True)
    SCREENS.mkdir(parents=True, exist_ok=True)
    styles = {
        "hour": {
            "prefix": "sport_h", "size": 72, "features": ["tnum"], "skew": -9,
            "stroke_w": 1,  # PIL outward border 1px == SVG stroke-width 2 centred
            "stops": [(0.0, hex_rgb("E8FF3B")), (0.55, hex_rgb("9AA352")), (1.0, hex_rgb("6E7275"))],
            "solid": None, "spacing": -2.0, "images": [],
        },
        "minute": {
            "prefix": "sport_m", "size": 72, "features": ["tnum"], "skew": -9,
            "stroke_w": 0,
            "stops": [(0.0, hex_rgb("FFFFFF")), (1.0, hex_rgb("D8DCE0"))],
            "solid": None, "spacing": -2.0, "images": [],
        },
        "second": {
            "prefix": "sport_s", "size": 23, "features": ["tnum"], "skew": -9,
            "stroke_w": 0, "stops": [], "solid": "8A9099", "spacing": -0.5, "images": [],
        },
    }
    for st in styles.values():
        render_style_digits(st)
    bpm_meta = render_bpm_image()
    icons = make_icons()
    emit_assets(styles, icons, bpm_meta)
    update_json_lists(styles)
    print("Generated sport assets:")
    for st in styles.values():
        print(" ", st["prefix"], "advance", st["advance"])
    for k in icons:
        print("  icon", k, icons[k][0].shape[::-1], "at", icons[k][1], icons[k][2])
    print("  bpm", bpm_meta)


if __name__ == "__main__":
    main()
