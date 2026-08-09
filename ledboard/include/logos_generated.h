#pragma once
// ----------------------------------------------------------------------------
// GENERATED FILE - do not edit by hand.
//
// Regenerate with:   python3 tools/make_logos.py
// Drop PNGs in       tools/logos/<IATA>.png   (e.g. tools/logos/UA.png)
//
// Until you add artwork this is empty and every airline falls back to its
// brand-coloured IATA code, which is why the firmware works on first flash.
// ----------------------------------------------------------------------------

#include "tracker.h"

static const AirlineLogo kAirlineLogos[] = {
  // { "UA", 60, 18, kLogoUA },
};

static const size_t kAirlineLogoCount =
    sizeof(kAirlineLogos) / sizeof(kAirlineLogos[0]);
