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
  float relTrackDeg;     // direction of travel, same frame: 0 = flying away
  float elevationDeg;    // angle above the horizon
  float slantRangeNm;    // true line-of-sight distance
  int   altitudeFt;
  int   groundSpeedKt;
  int   verticalRateFpm; // >0 climbing (departure), <0 descending (arrival)

  // Inside the window's bearing arc AND its elevation limits, i.e. actually
  // seeable. The radar view plots everything; detail and list use only these.
  bool  inWindow;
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

enum TrackResult {
  TRACK_OK,     // the poll succeeded and at least one aircraft qualifies
  TRACK_NONE,   // poll succeeded, nothing qualifies -- an empty sky
  TRACK_ERROR,  // the poll itself failed; says nothing about the sky
};

// Every airborne aircraft in range, nearest first -- all bearings, because the
// radar view shows a full 360.
//
// Sized off measurement, not guesswork: a 40nm radius over Hoboken returns
// ~36 airborne at a quiet hour but 117 at a busy one, and the 50nm ceiling
// would scale that past 180. At 32 slots the busy case silently dropped
// aircraft that were actually visible out of the window (they sat at ranks
// 30, 36 and 43 by distance), which is the one thing this list must never do.
//
// 256 covers the worst case outright. It costs ~19KB of static RAM, which is
// affordable at ~20% usage on a 320KB part. insertSorted still evicts
// out-of-window traffic first, so if it ever did overflow, the radar's far
// field degrades rather than the list of what you can see.
#define MAX_TRACKED 256

struct FlightList {
  Flight items[MAX_TRACKED];
  int    count;        // entries stored, all bearings
  int    totalInView;  // how many of those are inWindow
};

// Poll airplanes.live and collect every airborne aircraft within range, sorted
// by slant range, each tagged with whether it is inside the window.
TrackResult pollFlights(FlightList& out);

// Runtime-tunable geometry. Seeded from config.h, then overridable from the
// homelab, because getting these right means standing at the window and
// comparing what the panel claims against what is actually up there.
//
// Everything derived from them -- relative bearing, relative track, inWindow
// -- is computed during the poll, so changes take effect on the next one.
enum RadarGlyph {
  GLYPH_CHEVRON = 0,  // shows direction of travel; clusters when busy
  GLYPH_DOT     = 1,  // one pixel each, stays legible on a crowded sky
};

struct Settings {
  float headingDeg;    // compass heading the window faces, 0..360 true
  float fovHalfDeg;    // half-width of the visible arc
  float minElevDeg;    // below this it is behind the building opposite
  float maxElevDeg;    // above this the window frame cuts it off
  int   radiusNm;      // search radius, and the radar's outer ring
  int   radarGlyph;    // a RadarGlyph
};

// Mutable singleton. Values are clamped on write, so a bad remote value
// cannot wedge the board.
Settings& settings();

// Apply one field, clamped. Returns true if the value actually changed.
bool applySetting(Settings& s, const char* field, float value);

// Choose which entry the detail view should show. Prefers whatever is already
// on screen unless something else is clearly closer, so the display doesn't
// flap between two similar aircraft. Returns false for an empty list.
bool selectFlight(const FlightList& list, const Flight& current, Flight& out);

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
// remote.cpp
// ----------------------------------------------------------------------------

// One poll of the homelab's settings document. Unspecified fields keep
// whatever the board already had, so a document mentioning only one setting
// leaves the rest alone. Floats use NaN as the "absent" marker because 0 is a
// legitimate elevation angle; the ints use -1 because 0 is meaningful for
// brightness and view.
struct RemoteState {
  int   view;        // a View, as int, to keep this header dependency-free
  int   brightness;  // 0..255; 0 means blank the panel but keep polling
  int   radiusNm;    // <=0 when absent
  int   radarGlyph;  // -1 when absent
  float headingDeg;  // NaN when absent
  float fovHalfDeg;
  float minElevDeg;
  float maxElevDeg;
};

// Ask the homelab for the current settings. Returns false when the feature is
// disabled, the host is unreachable, or the payload is unusable -- in every
// one of those cases the board keeps running with what it already had.
bool fetchRemoteState(RemoteState& out);

// ----------------------------------------------------------------------------
// touch.cpp
// ----------------------------------------------------------------------------

// Print raw touch readings so a non-working pad can be diagnosed: touch it and
// watch whether the number actually moves.
void touchDebugDump(unsigned long durationMs);

// Capacitive pad on one of the Trinity's broken-out touch pins. Call after the
// panel is running so the baseline is measured with DMA noise present.
void touchBegin();

// True once per press, debounced. Safe to call when no pad is attached: the
// baseline calibration simply never trips.
bool touchPressed();

// ----------------------------------------------------------------------------
// ui.cpp
// ----------------------------------------------------------------------------

enum View {
  VIEW_DETAIL = 0,  // one aircraft, logo + compass
  VIEW_LIST,        // everything in the arc, 3x5 font
  VIEW_RADAR,       // plan view, window arc pointing up
  VIEW_COUNT
};

void uiBegin(MatrixPanel_I2S_DMA* panel);

// Panel brightness for the active (non-stale) state, 0..255. 0 blanks the
// panel entirely -- the board keeps polling, it just shows nothing.
void uiSetBrightness(uint8_t brightness);
uint8_t uiGetBrightness();

// Blank the panel without forgetting what is being tracked.
void uiBlank();

void uiShowMessage(const char* line1, const char* line2, uint16_t color);
void uiShowFlight(const Flight& f, const Route& r, bool stale);
void uiShowList(const FlightList& list, const Flight& selected, bool stale);
void uiShowRadar(const FlightList& list, const Flight& selected, bool stale);
void uiClear();
