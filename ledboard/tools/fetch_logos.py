#!/usr/bin/env python3
"""Download airline logos into tools/logos/ for the LED panel.

Usage:
    python3 tools/fetch_logos.py            # fetch the default carrier list
    python3 tools/fetch_logos.py LH AF KL   # fetch specific IATA codes

Logos come from pics.avs.io, which serves airline marks by IATA code at an
arbitrary size with a transparent background and needs no API key.

These are airline trademarks. Rendering them on a personal desk display is
ordinary nominative use; don't redistribute the generated header.

After fetching, run tools/make_logos.py to convert them into the C header.
"""

import os
import sys
import urllib.request
import urllib.error

# Requested larger than the 64x20 band so downscaling has detail to work with.
SRC_W, SRC_H = 200, 60
URL = "https://pics.avs.io/{w}/{h}/{code}.png"

HERE = os.path.dirname(os.path.abspath(__file__))
LOGO_DIR = os.path.join(HERE, "logos")

# Carriers you are likely to see over the New York area: the EWR/JFK/LGA
# based airlines plus the transatlantic and long-haul traffic that crosses
# the corridor. Trim or extend freely - each logo costs about 2.4KB of flash.
DEFAULT_CODES = [
    # US majors and low-cost
    "UA", "AA", "DL", "B6", "WN", "AS", "NK", "F9", "MX", "G4", "SY", "HA",
    # Cargo
    "FX", "5X",
    # Europe
    "LH", "BA", "AF", "KL", "LX", "TP", "EI", "VS", "IB", "AZ", "SK", "AY",
    "TK", "OS", "SN", "LO", "UX", "WK",
    # Middle East and Asia
    "EK", "QR", "EY", "SQ", "CX", "NH", "JL", "KE", "OZ", "AI", "PR",
    # Americas
    "AC", "WS", "AM", "CM", "AV", "LA",
    # Africa
    "ET", "SA", "MS",
]


def fetch(code):
    url = URL.format(w=SRC_W, h=SRC_H, code=code)
    req = urllib.request.Request(url, headers={"User-Agent": "ledboard-logos/1.0"})
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            if r.headers.get("Content-Type", "") != "image/png":
                return None, "not a png"
            data = r.read()
    except urllib.error.HTTPError as e:
        return None, f"HTTP {e.code}"
    except Exception as e:  # noqa: BLE001 - network is best-effort here
        return None, str(e)

    # A missing carrier comes back as a tiny fully-transparent placeholder.
    if len(data) < 500:
        return None, "empty/placeholder"
    return data, None


def main():
    codes = [c.upper() for c in sys.argv[1:]] or DEFAULT_CODES
    os.makedirs(LOGO_DIR, exist_ok=True)

    ok = skipped = 0
    for code in codes:
        data, err = fetch(code)
        if data is None:
            print(f"  {code}: skipped ({err})")
            skipped += 1
            continue
        with open(os.path.join(LOGO_DIR, f"{code}.png"), "wb") as f:
            f.write(data)
        print(f"  {code}: {len(data)} bytes")
        ok += 1

    print(f"\n{ok} logo(s) in {os.path.relpath(LOGO_DIR)}, {skipped} skipped")
    print("Now run: python3 tools/make_logos.py")


if __name__ == "__main__":
    main()
