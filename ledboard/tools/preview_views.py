#!/usr/bin/env python3
"""Render the panel's views on the host, pixel-accurately, without hardware.

    pip install Pillow
    python3 tools/preview_views.py            # live traffic if any, else samples
    python3 tools/preview_views.py --sample   # always use sample data

Writes preview.png: list view on the left, radar on the right, scaled up.

This parses the real TomThumb.h out of .pio/libdeps and reimplements
Adafruit_GFX::drawChar, so glyph positions match the panel exactly. The panel
is 64x64 and every column is within a few pixels of its neighbour, so checking
a layout here is much faster than reflashing and squinting. It has already
caught an unreadable list view and a label overlapping a range ring.

Keep the constants below in sync with src/ui.cpp when the layout changes.
"""

import argparse
import glob
import json
import math
import os
import re
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)

# --- layout, mirroring src/ui.cpp -------------------------------------------
TT_ADV, TT_PITCH = 4, 6
X_CODE, X_FL_R, X_NM_R, X_DIR = 0, 44, 58, 59
CODE_MAX, LIST_HDR_Y, LIST_ROW0_Y, LIST_ROWS = 7, 5, 13, 9
RADAR_CX, RADAR_CY, RADAR_R = 32, 32, 25

COL_HDR   = (0, 170, 220)
COL_RULE  = (0, 70, 110)
COL_DIST  = (60, 240, 110)
COL_DIR   = (160, 160, 160)
COL_GRID  = (0, 50, 78)
COL_WEDGE = (0, 95, 135)
COL_LEVEL = (210, 210, 210)
COL_CLIMB = (60, 230, 90)
COL_DESC  = (255, 110, 40)
COL_OUT   = (100, 100, 100)

# --- observer geometry, mirroring include/config.h --------------------------
LAT, LON = 40.7128, -74.0060        # overridden from config.h when present
HEADING, FOV, RADIUS = 210.0, 60.0, 40
MIN_ALT, MIN_GS, MIN_EL, MAX_EL, OBS_FT = 500, 40, 7.5, 55.0, 70
FT_PER_NM = 6076.12


def load_config():
    """Pull the real observer geometry out of config.h if it exists."""
    global LAT, LON, HEADING, FOV, RADIUS, MIN_EL, MAX_EL, OBS_FT
    path = os.path.join(PROJECT, "include", "config.h")
    if not os.path.exists(path):
        return
    src = open(path).read()

    def num(name, default):
        m = re.search(r"#define\s+%s\s+(-?[\d.]+)" % name, src)
        return float(m.group(1)) if m else default

    LAT, LON = num("OBS_LAT", LAT), num("OBS_LON", LON)
    HEADING = num("WINDOW_HEADING_DEG", HEADING)
    FOV = num("WINDOW_FOV_HALF_DEG", FOV)
    RADIUS = int(num("SEARCH_RADIUS_NM", RADIUS))
    MIN_EL, MAX_EL = num("MIN_ELEVATION_DEG", MIN_EL), num("MAX_ELEVATION_DEG", MAX_EL)
    OBS_FT = num("OBSERVER_ALT_FT", OBS_FT)


# --- the real font ----------------------------------------------------------
def load_font():
    hits = glob.glob(os.path.join(PROJECT, ".pio", "libdeps", "*",
                                  "Adafruit GFX Library", "Fonts", "TomThumb.h"))
    if not hits:
        sys.exit("TomThumb.h not found - run a build first so libdeps exists")
    src = open(hits[0]).read()

    def section(name):
        raw = re.search(r"%s\[\]\s*PROGMEM\s*=\s*\{(.*?)\n\};" % name, src, re.S).group(1)
        # Comments carry text like "// 0x20 ' '" that a byte regex would read as
        # data, and the extended block sits behind #if TOMTHUMB_USE_EXTENDED 0.
        raw = raw.split("#if (TOMTHUMB_USE_EXTENDED)")[0]
        raw = re.sub(r"/\*.*?\*/", "", raw, flags=re.S)
        return re.sub(r"//[^\n]*", "", raw)

    bitmaps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", section("TomThumbBitmaps"))]
    glyphs = {}
    for i, m in enumerate(re.finditer(
            r"\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*\}",
            section("TomThumbGlyphs"))):
        glyphs[0x20 + i] = tuple(int(g) for g in m.groups())
    return bitmaps, glyphs


BITMAPS, GLYPHS = [], {}


def draw_char(px, x, y, ch, col):
    """Adafruit_GFX::drawChar for a custom font. y is the BASELINE."""
    g = GLYPHS.get(ord(ch))
    if not g:
        return 0
    off, w, h, xadv, xo, yo = g
    bo, bits, cur = 0, 0, 0
    for yy in range(h):
        for xx in range(w):
            if bits == 0:
                cur = BITMAPS[off + bo]
                bo += 1
                bits = 8
            if cur & 0x80:
                X, Y = x + xo + xx, y + yo + yy
                if 0 <= X < 64 and 0 <= Y < 64:
                    px[X, Y] = col
            cur = (cur << 1) & 0xFF
            bits -= 1
    return xadv


def text(px, x, y, s, col):
    for ch in s:
        x += draw_char(px, x, y, ch, col)
    return x


def width(s):
    return sum(GLYPHS.get(ord(c), (0, 0, 0, 0))[3] for c in s)


def right(px, edge, y, s, col):
    text(px, edge - width(s), y, s, col)


# --- drawing helpers --------------------------------------------------------
def setp(px, X, Y, c):
    X, Y = int(round(X)), int(round(Y))
    if 0 <= X < 64 and 0 <= Y < 64:
        px[X, Y] = c


def line(px, x0, y0, x1, y1, c):
    n = int(max(abs(x1 - x0), abs(y1 - y0))) + 1
    for i in range(n + 1):
        t = i / max(n, 1)
        setp(px, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, c)


def polar(cx, cy, ang, r):
    t = math.radians(ang)
    return cx + math.sin(t) * r, cy - math.cos(t) * r


def circle(px, cx, cy, r, c):
    for a in range(3600):
        setp(px, *polar(cx, cy, a / 10.0, r), c)


def phase(vr):
    return COL_CLIMB if vr > 300 else (COL_DESC if vr < -300 else COL_LEVEL)


def bearing_char(rel):
    return "<" if rel < -25 else (">" if rel > 25 else "^")


# --- data -------------------------------------------------------------------
SAMPLE = [
    {"cs": "UAL1389", "fl": 340, "nm": 12, "rel": -40, "trk": 20,  "vr": -900,  "in": True},
    {"cs": "JBU1962", "fl": 85,  "nm": 6,  "rel": 5,   "trk": 200, "vr": 1800,  "in": True},
    {"cs": "DAL776",  "fl": 365, "nm": 26, "rel": 30,  "trk": 95,  "vr": 0,     "in": True},
    {"cs": "AAL2794", "fl": 29,  "nm": 8,  "rel": -10, "trk": 310, "vr": 2200,  "in": True},
    {"cs": "KLM248",  "fl": 150, "nm": 16, "rel": 45,  "trk": 140, "vr": -1200, "in": True},
    {"cs": "N918PD",  "fl": 5,   "nm": 3,  "rel": 0,   "trk": 60,  "vr": 0,     "in": True},
    {"cs": "GTI4360", "fl": 220, "nm": 31, "rel": -55, "trk": 250, "vr": 700,   "in": True},
    {"cs": "EDV5119", "fl": 95,  "nm": 19, "rel": 22,  "trk": 15,  "vr": -400,  "in": True},
    {"cs": "UAE8UW",  "fl": 410, "nm": 38, "rel": -18, "trk": 330, "vr": 0,     "in": True},
    {"cs": "SWA221",  "fl": 180, "nm": 22, "rel": 150, "trk": 80,  "vr": 0,     "in": False},
    {"cs": "FDX1234", "fl": 300, "nm": 34, "rel": -120,"trk": 200, "vr": -800,  "in": False},
    {"cs": "ACA759",  "fl": 260, "nm": 14, "rel": 100, "trk": 45,  "vr": 1100,  "in": False},
]


def fetch_live():
    url = "https://api.airplanes.live/v2/point/%.5f/%.5f/%d" % (LAT, LON, RADIUS)
    req = urllib.request.Request(url, headers={"User-Agent": "ledboard-flighttracker/1.0"})
    out = []
    for a in json.load(urllib.request.urlopen(req, timeout=25)).get("ac", []):
        alt = a.get("alt_baro")
        if not isinstance(alt, (int, float)) or alt < MIN_ALT:
            continue
        if (a.get("gs") or 0) < MIN_GS or "dst" not in a or "dir" not in a:
            continue
        alt_nm = (alt - OBS_FT) / FT_PER_NM
        if alt_nm <= 0:
            continue
        rel = math.fmod(a["dir"] - HEADING + 540.0, 360.0) - 180.0
        el = math.degrees(math.atan2(alt_nm, a["dst"]))
        trk = a.get("track", a.get("true_heading", a["dir"]))
        out.append({
            "cs": (a.get("flight") or a.get("r") or "?").strip(),
            "fl": int(alt // 100),
            "nm": math.sqrt(a["dst"] ** 2 + alt_nm ** 2),
            "rel": rel,
            "trk": math.fmod(trk - HEADING + 540.0, 360.0) - 180.0,
            "vr": a.get("baro_rate") or 0,
            "in": abs(rel) <= FOV and MIN_EL <= el <= MAX_EL,
        })
    out.sort(key=lambda z: z["nm"])
    return out


# --- views ------------------------------------------------------------------
def render_list(Image, acs):
    img = Image.new("RGB", (64, 64), (0, 0, 0))
    px = img.load()
    text(px, X_CODE, LIST_HDR_Y, "CODE", COL_HDR)
    right(px, X_FL_R, LIST_HDR_Y, "FL", COL_HDR)
    right(px, X_NM_R, LIST_HDR_Y, "NM", COL_HDR)
    for x in range(64):
        px[x, LIST_HDR_Y + 2] = COL_RULE

    drawn = 0
    for f in acs:
        if not f["in"] or drawn >= LIST_ROWS:
            continue
        y = LIST_ROW0_Y + drawn * TT_PITCH
        sel = drawn == 0
        if sel:
            for xx in range(64):
                for yy in range(y - 5, y + 1):
                    if 0 <= yy < 64:
                        px[xx, yy] = (0, 40, 70)
        text(px, X_CODE, y, f["cs"][:CODE_MAX],
             (255, 255, 255) if sel else (200, 200, 200))
        right(px, X_FL_R, y, str(f["fl"]), phase(f["vr"]))
        right(px, X_NM_R, y, "%.0f" % f["nm"], COL_DIST)
        text(px, X_DIR, y, bearing_char(f["rel"]), COL_DIR)
        drawn += 1

    if drawn == 0:
        text(px, X_CODE, 34, "NOTHING IN VIEW", (70, 70, 70))
    return img


def render_radar(Image, acs, style="chevron"):
    img = Image.new("RGB", (64, 64), (0, 0, 0))
    px = img.load()
    cx, cy, R = RADAR_CX, RADAR_CY, RADAR_R

    for r in (R // 3, R * 2 // 3, R):
        circle(px, cx, cy, r, COL_GRID)
    for x in range(cx - R, cx + R + 1):
        setp(px, x, cy, COL_GRID)
    for y in range(cy - R, cy + R + 1):
        setp(px, cx, y, COL_GRID)
    for s in (-1, 1):
        for t in range(R):
            setp(px, *polar(cx, cy, FOV * s, t), COL_WEDGE)
    d = -FOV
    while d <= FOV:
        setp(px, *polar(cx, cy, d, R), COL_WEDGE)
        d += 3.0

    for f in sorted(acs, key=lambda z: -z["nm"]):      # farthest first
        r = min(f["nm"] / RADIUS * R, R)
        X, Y = polar(cx, cy, f["rel"], r)
        body = phase(f["vr"]) if f["in"] else COL_OUT
        nose = (255, 255, 255) if f["in"] else (140, 140, 140)
        if style == "dot":
            setp(px, X, Y, body)
        else:
            nx, ny = polar(X, Y, f["trk"], 2.2)
            nx, ny = round(nx), round(ny)
            for s in (-1, 1):
                wx, wy = polar(X, Y, f["trk"] + 150 * s, 2.6)
                line(px, nx, ny, round(wx), round(wy), body)
            setp(px, nx, ny, nose)

    setp(px, cx, cy, (255, 255, 255))
    text(px, 0, 5, "%dNM 360" % RADIUS, COL_HDR)
    text(px, 0, 63, "%d AIR" % len(acs), COL_DIR)
    right(px, 64, 63, "%d VIS" % sum(1 for f in acs if f["in"]), (0, 200, 255))
    return img


def main():
    global BITMAPS, GLYPHS
    ap = argparse.ArgumentParser()
    ap.add_argument("--sample", action="store_true", help="skip the live fetch")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--out", default=os.path.join(HERE, "preview.png"))
    args = ap.parse_args()

    try:
        from PIL import Image
    except ImportError:
        sys.exit("Pillow is required:  pip install Pillow")

    load_config()
    BITMAPS, GLYPHS = load_font()
    print("font: %d glyphs (expect 95), advance %dpx"
          % (len(GLYPHS), GLYPHS[ord('A')][3]))

    acs = SAMPLE
    if not args.sample:
        try:
            live = fetch_live()
            visible = sum(1 for f in live if f["in"])
            print("live: %d airborne, %d in window" % (len(live), visible))
            # An empty sky tells you nothing about the layout.
            acs = live if visible else SAMPLE
            if not visible:
                print("nothing in window right now - using sample data")
        except Exception as e:  # noqa: BLE001 - preview tool, best effort
            print("live fetch failed (%s), using sample data" % e)

    panels = [render_list(Image, acs),
              render_radar(Image, acs, "chevron"),
              render_radar(Image, acs, "dot")]
    gap = 8
    sheet = Image.new("RGB", (64 * len(panels) + gap * (len(panels) - 1), 64), (20, 20, 20))
    for i, p in enumerate(panels):
        sheet.paste(p, (i * (64 + gap), 0))
    sheet.resize((sheet.width * args.scale, sheet.height * args.scale),
                 Image.NEAREST).save(args.out)
    print("wrote %s  (list | radar chevron | radar dots)" % args.out)


if __name__ == "__main__":
    main()
