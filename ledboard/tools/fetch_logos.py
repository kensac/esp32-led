#!/usr/bin/env python3
"""Download airline logos into tools/logos/ for the LED panel.

Usage:
    python3 tools/fetch_logos.py            # fetch the default carrier list
    python3 tools/fetch_logos.py LH AF KL   # fetch specific IATA codes

Logos come from pics.avs.io, which serves airline marks by IATA code at an
arbitrary size with a transparent background and needs no API key.

These are airline trademarks, used here to identify the airline being shown.
The downloaded artwork is committed so a clone can regenerate the header
without re-fetching.

After fetching, run tools/make_logos.py to convert them into the C header.
"""

import os
import sys
import time
import urllib.request
import urllib.error

# Requested larger than the 64x20 band so downscaling has detail to work with.
SRC_W, SRC_H = 200, 60
URL = "https://pics.avs.io/{w}/{h}/{code}.png"

HERE = os.path.dirname(os.path.abspath(__file__))
LOGO_DIR = os.path.join(HERE, "logos")

# Carriers ordered by how likely they are to appear over the New York area,
# because the flash budget is finite and make_logos.py fills it in this order.
# The leading group came out of an actual 40nm survey of the airspace; the
# rest is the traffic that plausibly crosses the corridor.
#
# Each logo costs about 2.4KB of flash. Trim or extend freely.
DEFAULT_CODES = [
    # --- seen in the live airspace survey, highest priority ---
    "UA", "AA", "DL", "B6", "AS", "F9", "FI", "BA", "KE", "VS", "AV", "AM",
    "AT", "9E",

    # --- US mainline and low-cost ---
    "WN", "NK", "MX", "G4", "SY", "HA",

    # --- US regionals: most EWR/LGA "Express" flying is these ---
    # (YX Republic and OH PSA have no artwork upstream and fall back to text)
    "OO", "MQ", "YV", "C5", "G7", "ZW", "PT", "QX",

    # --- cargo ---
    "FX", "5X", "5Y", "PO", "K4", "GB", "M6", "CV", "RU",

    # --- Europe ---
    "LH", "AF", "KL", "LX", "TP", "EI", "IB", "AZ", "SK", "AY", "TK", "OS",
    "SN", "LO", "UX", "WK", "EW", "VY", "FR", "U2", "W6", "DY", "N0", "BT",
    "OU", "JU", "A3", "RO", "FB", "KM", "TO", "LG", "EN", "HV",

    # --- Middle East and Africa ---
    "EK", "QR", "EY", "GF", "WY", "SV", "MS", "RJ", "LY", "ME", "KU",
    "ET", "SA", "KQ", "TU", "AH", "DT",

    # --- Asia and Pacific ---
    "SQ", "CX", "NH", "JL", "OZ", "AI", "PR", "6E", "UK", "TG", "MH", "GA",
    "VN", "CI", "BR", "CA", "MU", "CZ", "HU", "3U", "MF", "ZH",
    "QF", "NZ", "VA", "FJ",

    # --- Americas ---
    "AC", "WS", "TS", "PD", "F8", "Y4", "VB", "CM", "LA", "JJ", "G3", "AD",
    "AR", "H2", "BW", "3M",
]


def fetch(code, attempts=3):
    """Download one logo. Retries transient failures - a single dropped
    connection would otherwise silently leave a carrier on the text fallback."""
    url = URL.format(w=SRC_W, h=SRC_H, code=code)
    req = urllib.request.Request(url, headers={"User-Agent": "ledboard-logos/1.0"})
    last = "unknown"
    for attempt in range(attempts):
        try:
            with urllib.request.urlopen(req, timeout=20) as r:
                if r.headers.get("Content-Type", "") != "image/png":
                    return None, "not a png"
                data = r.read()
        except urllib.error.HTTPError as e:
            return None, f"HTTP {e.code}"          # 404 means no artwork; don't retry
        except Exception as e:  # noqa: BLE001 - network is best-effort here
            last = str(e)
            time.sleep(1 + attempt)
            continue

        # A missing carrier comes back as a tiny fully-transparent placeholder.
        if len(data) < 500:
            return None, "empty/placeholder"
        return data, None
    return None, last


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
