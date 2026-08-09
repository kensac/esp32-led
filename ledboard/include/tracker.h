#pragma once

#include <Arduino.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>

// ----------------------------------------------------------------------------
// A single aircraft, reduced to what the panel actually shows.
// ----------------------------------------------------------------------------
struct Flight {
  char  callsign[10];    // "UAL2235", trailing pad from the API stripped
  char  registration[8]; // "N17459"
  char  icaoType[6];     // "B739"
  char  hex[8];          // mode-s address, stable id across polls

  float distanceNm;      // ground distance from the observer
  float bearingDeg;      // true bearing observer -> aircraft
  float relBearingDeg;   // bearing relative to the window, -180..180, 0 = ahead
  float elevationDeg;    // angle above the horizon
  float slantRangeNm;    // true line-of-sight distance
  int   altitudeFt;
  int   groundSpeedKt;
  int   verticalRateFpm; // >0 climbing (departure), <0 descending (arrival)

  bool  valid;
};

// Route + airline, resolved separately from the position feed.
struct Route {
  char airlineName[28];  // "United Airlines"
  char airlineIata[4];   // "UA"
  char airlineIcao[5];   // "UAL"
  char flightNumber[10]; // "UA2235"
  char originIata[5];    // "SAN"
  char destIata[5];      // "SFO"
  bool valid;
};

// ----------------------------------------------------------------------------
// net_flights.cpp
// ----------------------------------------------------------------------------

// Poll airplanes.live and pick the most visible aircraft in the window arc.
// Returns false when nothing qualifies. `current` is used for hysteresis and
// may be an invalid Flight.
bool findVisibleFlight(const Flight& current, Flight& out);

// Resolve callsign -> airline + origin/destination via adsbdb. Cached, so
// repeat calls for the same callsign cost nothing.
bool lookupRoute(const char* callsign, Route& out);

// ----------------------------------------------------------------------------
// airlines.cpp
// ----------------------------------------------------------------------------

struct AirlineLogo {
  const char*     iata;   // "UA"
  uint8_t         width;
  uint8_t         height;
  const uint16_t* pixels; // RGB565, width*height, or nullptr
};

// Bitmap for an airline, or nullptr if we have no artwork for it.
const AirlineLogo* findLogo(const char* iata);

// Brand colour used for the text fallback when there is no bitmap.
uint16_t airlineColor(const char* iata);

// ----------------------------------------------------------------------------
// ui.cpp
// ----------------------------------------------------------------------------

void uiBegin(MatrixPanel_I2S_DMA* panel);
void uiShowMessage(const char* line1, const char* line2, uint16_t color);
void uiShowFlight(const Flight& f, const Route& r, bool stale);
void uiClear();
