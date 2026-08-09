#!/usr/bin/env python3
"""Convert airline logo PNGs into an RGB565 C header for the LED panel.

Usage:
    pip install Pillow
    python3 tools/make_logos.py

Drop one PNG per airline in tools/logos/, named with the IATA code:

    tools/logos/UA.png      United
    tools/logos/B6.png      JetBlue
    tools/logos/DL.png      Delta

Each image is scaled to fit the 64x20 logo band, preserving aspect ratio, and
composited onto black (the panel has no alpha). Transparent pixels become
black, which reads as "off" on the LED matrix, so logos with transparent
backgrounds work well.

Airlines without a PNG fall back to their brand-coloured IATA code, which is
handled in src/airlines.cpp. You only need artwork for carriers you actually
see out the window.
"""

import colorsys
import os
import re
import sys

BAND_W = 64
BAND_H = 20

# Most airline wordmarks are dark navy on transparent, which is close to
# invisible on a panel whose background is unlit LEDs. Lift every pixel's
# value (HSV V) toward full brightness while preserving hue and saturation,
# so United's navy becomes a readable blue and Delta's already-bright red
# widget is left alone.
VALUE_GAIN  = 1.45
VALUE_FLOOR = 0.72
ALPHA_CUTOFF = 16

HERE = os.path.dirname(os.path.abspath(__file__))
LOGO_DIR = os.path.join(HERE, "logos")
OUT_PATH = os.path.join(HERE, os.pardir, "include", "logos_generated.h")

HEADER = """#pragma once
// ----------------------------------------------------------------------------
// GENERATED FILE - do not edit by hand.
//
// Regenerate with:   python3 tools/make_logos.py
// Drop PNGs in       tools/logos/<IATA>.png   (e.g. tools/logos/UA.png)
// ----------------------------------------------------------------------------

#include "tracker.h"

"""

EMPTY_NOTE = """// No PNGs found in tools/logos/ yet, so every airline falls back to its
// brand-coloured IATA code from src/airlines.cpp.
"""


def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def brighten(img):
    """Lift dark pixels so the logo reads against unlit LEDs."""
    px = img.load()
    for y in range(img.height):
        for x in range(img.width):
            r, g, b, a = px[x, y]
            if a < ALPHA_CUTOFF:
                px[x, y] = (0, 0, 0, 0)
                continue
            h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
            v = min(1.0, max(v * VALUE_GAIN, VALUE_FLOOR))
            r2, g2, b2 = colorsys.hsv_to_rgb(h, s, v)
            px[x, y] = (int(r2 * 255), int(g2 * 255), int(b2 * 255), a)
    return img


def convert(path, iata, Image):
    img = Image.open(path).convert("RGBA")

    scale = min(BAND_W / img.width, BAND_H / img.height)
    w = max(1, min(BAND_W, int(round(img.width * scale))))
    h = max(1, min(BAND_H, int(round(img.height * scale))))
    img = brighten(img.resize((w, h), Image.LANCZOS))

    # Flatten onto black: the panel has no alpha channel.
    flat = Image.new("RGB", (w, h), (0, 0, 0))
    flat.paste(img, (0, 0), img)

    px = flat.load()
    words = [rgb565(*px[x, y]) for y in range(h) for x in range(w)]

    lines = [f"static const uint16_t kLogo{iata}[] = {{"]
    for i in range(0, len(words), 12):
        chunk = ", ".join(f"0x{v:04X}" for v in words[i:i + 12])
        lines.append(f"  {chunk},")
    lines.append("};")
    return w, h, "\n".join(lines)


def main():
    try:
        from PIL import Image
    except ImportError:
        sys.exit("Pillow is required:  pip install Pillow")

    os.makedirs(LOGO_DIR, exist_ok=True)

    entries = []
    blocks = []
    for name in sorted(os.listdir(LOGO_DIR)):
        stem, ext = os.path.splitext(name)
        if ext.lower() != ".png":
            continue
        iata = stem.upper()
        if not re.fullmatch(r"[A-Z0-9]{2,3}", iata):
            print(f"  skip {name}: filename must be an IATA code like UA.png")
            continue

        # C identifiers can't start with a digit (e.g. 5X -> kLogo_5X).
        sym = iata if iata[0].isalpha() else "_" + iata
        w, h, block = convert(os.path.join(LOGO_DIR, name), sym, Image)
        blocks.append(block)
        entries.append(f'  {{ "{iata}", {w}, {h}, kLogo{sym} }},')
        print(f"  {iata}: {w}x{h} ({w * h * 2} bytes)")

    with open(OUT_PATH, "w") as f:
        f.write(HEADER)
        if not blocks:
            f.write(EMPTY_NOTE + "\n")
        f.write("\n\n".join(blocks))
        if blocks:
            f.write("\n\n")
        f.write("static const AirlineLogo kAirlineLogos[] = {\n")
        f.write("\n".join(entries) + ("\n" if entries else ""))
        f.write("};\n\n")
        f.write("static const size_t kAirlineLogoCount =\n"
                "    sizeof(kAirlineLogos) / sizeof(kAirlineLogos[0]);\n")

    total = sum(int(e.split(",")[1]) * int(e.split(",")[2])
                for e in entries) * 2 if entries else 0
    print(f"\nWrote {os.path.relpath(OUT_PATH)}: "
          f"{len(entries)} logo(s), {total} bytes of flash")


if __name__ == "__main__":
    main()
