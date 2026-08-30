#include "tracker.h"
#include "config.h"

#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <esp_task_wdt.h>
#include <math.h>

static const float FT_PER_NM = 6076.12f;

// ----------------------------------------------------------------------------
// Runtime settings
// ----------------------------------------------------------------------------
// The radius ceiling is not arbitrary. The feed grows with the area covered:
// ~35KB at 40nm on a quiet hour, ~109KB on a busy one. Parsing is streamed so
// the response size itself no longer has to fit in RAM, but the filtered
// document still does, and that scales with aircraft count. 50nm keeps it
// inside the heap the panel's DMA buffers leave behind.
static const int   RADIUS_MIN_NM = 5;
static const int   RADIUS_MAX_NM = 50;

Settings& settings() {
  static Settings s = {
    WINDOW_HEADING_DEG,
    WINDOW_FOV_HALF_DEG,
    MIN_ELEVATION_DEG,
    MAX_ELEVATION_DEG,
    SEARCH_RADIUS_NM,
    RADAR_GLYPH_DEFAULT,
  };
  return s;
}

static float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

bool applySetting(Settings& s, const char* field, float value) {
  if (isnan(value)) return false;

  if (!strcmp(field, "heading")) {
    float v = fmodf(value, 360.0f);
    if (v < 0) v += 360.0f;                 // accept -150 as 210
    if (fabsf(v - s.headingDeg) < 0.01f) return false;
    s.headingDeg = v;
    return true;
  }
  if (!strcmp(field, "fov")) {
    float v = clampf(value, 5.0f, 180.0f);  // 180 = see the whole hemisphere
    if (fabsf(v - s.fovHalfDeg) < 0.01f) return false;
    s.fovHalfDeg = v;
    return true;
  }
  if (!strcmp(field, "min_elev")) {
    float v = clampf(value, 0.0f, 80.0f);
    if (v >= s.maxElevDeg) return false;    // never invert the window
    if (fabsf(v - s.minElevDeg) < 0.01f) return false;
    s.minElevDeg = v;
    return true;
  }
  if (!strcmp(field, "max_elev")) {
    float v = clampf(value, 1.0f, 90.0f);
    if (v <= s.minElevDeg) return false;
    if (fabsf(v - s.maxElevDeg) < 0.01f) return false;
    s.maxElevDeg = v;
    return true;
  }
  if (!strcmp(field, "radius_nm")) {
    int v = (int)lroundf(clampf(value, RADIUS_MIN_NM, RADIUS_MAX_NM));
    if (v == s.radiusNm) return false;
    s.radiusNm = v;
    return true;
  }
  return false;
}

// Copy a JSON string field into a fixed buffer, trimming the trailing spaces
// airplanes.live pads callsigns with ("UAL2235 ").
static void copyTrimmed(char* dst, size_t cap, const char* src) {
  if (!src) { dst[0] = '\0'; return; }
  while (*src == ' ') src++;
  size_t n = strlen(src);
  while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == '\t')) n--;
  if (n >= cap) n = cap - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

// alt_baro is an int in feet, or the string "ground". Returns false for ground
// and for anything non-numeric.
static bool parseAltitude(JsonVariantConst v, int& outFt) {
  if (v.is<int>() || v.is<float>()) { outFt = v.as<int>(); return true; }
  return false;
}

static const unsigned long BODY_IDLE_TIMEOUT_MS = 10000;

// Total wall-clock budget for reading one body, as opposed to the per-gap
// timeout above. Both are needed and they catch different things: the idle
// timeout catches a connection that STOPS, this catches one that trickles.
// readBytes() resets its idle timer on every chunk received, so a body
// arriving slowly enough can hold the loop task for minutes while never once
// tripping the gap timeout -- which is exactly what happened on 2026-08-30,
// when an 86KB feed on a weak signal held loop() long enough for the task
// watchdog to fire and reboot the board mid-poll.
static const unsigned long BODY_TOTAL_TIMEOUT_MS = 20000;

// ----------------------------------------------------------------------------
// A Stream wrapper whose read() blocks instead of reporting end-of-input.
//
// This exists because of a specific failure. Handing ArduinoJson the raw TLS
// stream produced constant IncompleteInput: when the socket briefly ran dry
// mid-document, read() returned -1 and the parser took that as the end of the
// document. Buffering the whole body fixed it, but only until the feed grew --
// a busy 40nm radius now returns ~109KB, and the largest contiguous block this
// part can hand out is around 110KB, so a single allocation that size is
// hopeless.
//
// Blocking here means memory scales with the FILTERED result (tens of KB)
// rather than the response, and "no data yet" stays distinguishable from
// "actually finished".
// ----------------------------------------------------------------------------
class BlockingStream : public Stream {
 public:
  BlockingStream(WiFiClient& c, unsigned long timeoutMs, unsigned long totalMs)
      : client_(c), timeout_(timeoutMs), total_(totalMs), start_(millis()) {}

  int available() override { return client_.available(); }
  int peek() override      { return client_.peek(); }
  size_t write(uint8_t) override { return 0; }   // read-only

  int read() override {
    unsigned long t0 = millis();
    for (;;) {
      if (client_.available() > 0) return client_.read();
      if (!client_.connected() && client_.available() == 0) return -1;  // done
      if (millis() - t0 > timeout_) return -1;                          // stalled
      if (expired()) return -1;                                         // too slow
      wait();
    }
  }

  size_t readBytes(char* buf, size_t len) override {
    size_t got = 0;
    unsigned long t0 = millis();
    while (got < len) {
      int avail = client_.available();
      if (avail > 0) {
        size_t want = (size_t)avail < len - got ? (size_t)avail : len - got;
        int n = client_.readBytes((uint8_t*)buf + got, want);
        // NOTE: t0 resets on every chunk, which is why the per-gap timeout
        // alone cannot bound this loop. expired() is what does.
        if (n > 0) { got += (size_t)n; t0 = millis(); continue; }
      }
      if (!client_.connected() && client_.available() == 0) break;
      if (millis() - t0 > timeout_) break;
      if (expired()) break;
      wait();
    }
    return got;
  }

 private:
  bool expired() const { return millis() - start_ > total_; }

  // Feed the task watchdog while waiting for the socket. A body that is
  // arriving, just slowly, means the loop task is alive and doing its job --
  // rebooting it would be a false positive, and the bounded timeouts above
  // already guarantee this cannot become an unbounded stall. Without this the
  // watchdog and the flight poll fight each other on a weak signal.
  void wait() {
    esp_task_wdt_reset();
    delay(1);
  }

  WiFiClient& client_;
  unsigned long timeout_;   // max gap between bytes
  unsigned long total_;     // max wall-clock for the whole body
  unsigned long start_;
};

// `retryable` distinguishes a transport hiccup worth another go from a
// definitive answer like 404 (adsbdb's way of saying "callsign unknown").
static bool httpGetJsonOnce(const char* url, JsonDocument& doc,
                            const JsonDocument& filter, bool& retryable) {
  retryable = true;
  WiFiClientSecure client;
  client.setInsecure();          // no cert pinning; these are public read-only APIs
  client.setTimeout(15000);

  HTTPClient http;
  http.setTimeout(15000);
  http.setUserAgent(HTTP_USER_AGENT);   // a default/absent UA gets a 403
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  if (!http.begin(client, url)) {
    logf("[http] begin failed\n");
    return false;
  }

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    // A real HTTP status is a definitive answer. 404 from adsbdb just means
    // the callsign is unknown; retrying would only waste a poll interval.
    logf("[http] %s -> %d\n", url, code);
    retryable = (code < 0);      // negative codes are transport failures
    http.end();
    return false;
  }

  int expected = http.getSize();
  WiFiClient* raw = http.getStreamPtr();
  if (!raw) { http.end(); return false; }

  BlockingStream body(*raw, BODY_IDLE_TIMEOUT_MS, BODY_TOTAL_TIMEOUT_MS);
  DeserializationError err =
      deserializeJson(doc, body, DeserializationOption::Filter(filter));
  http.end();

  bool ok = !err;
  if (err) {
    logf("[json] %s (content-length %d, heap %u, max block %u)\n",
                  err.c_str(), expected, ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  }
  return ok;
}

static bool httpGetJson(const char* url, JsonDocument& doc,
                        const JsonDocument& filter) {
  for (int attempt = 0; attempt < 2; attempt++) {
    bool retryable = true;
    if (httpGetJsonOnce(url, doc, filter, retryable)) return true;
    doc.clear();
    if (!retryable) return false;
    delay(800);   // let the old TLS session tear down before retrying
  }
  return false;
}

// Position `f` would occupy in a list ordered by slant range.
static int insertPos(const FlightList& list, const Flight& f) {
  int pos = list.count;
  while (pos > 0 && list.items[pos - 1].slantRangeNm > f.slantRangeNm) pos--;
  return pos;
}

// Insert into a list kept sorted by slant range. Straight insertion beats
// sorting afterwards at this size.
//
// When full, the entry evicted is the farthest OUT-OF-WINDOW one, not simply
// the farthest. Visible aircraft are frequently not the nearest -- the nearest
// is often behind you -- so plain distance eviction quietly dropped aircraft
// the list and detail views existed to show.
static void insertSorted(FlightList& list, const Flight& f) {
  if (list.count < MAX_TRACKED) {
    int pos = insertPos(list, f);
    for (int i = list.count; i > pos; i--) list.items[i] = list.items[i - 1];
    list.items[pos] = f;
    list.count++;
    return;
  }

  int victim = -1;
  for (int i = MAX_TRACKED - 1; i >= 0; i--) {
    if (!list.items[i].inWindow) { victim = i; break; }
  }
  if (victim < 0) victim = MAX_TRACKED - 1;   // everything kept is visible

  // Only displace the victim if `f` is a better keep: visible when the victim
  // is not, or simply nearer.
  bool better = (f.inWindow && !list.items[victim].inWindow) ||
                (f.inWindow == list.items[victim].inWindow &&
                 f.slantRangeNm < list.items[victim].slantRangeNm);
  if (!better) return;

  for (int i = victim; i < MAX_TRACKED - 1; i++) list.items[i] = list.items[i + 1];
  list.count = MAX_TRACKED - 1;

  int pos = insertPos(list, f);
  for (int i = list.count; i > pos; i--) list.items[i] = list.items[i - 1];
  list.items[pos] = f;
  list.count = MAX_TRACKED;
}

TrackResult pollFlights(FlightList& out) {
  JsonDocument filter;
  JsonObject ac = filter["ac"].add<JsonObject>();
  ac["flight"]   = true;
  ac["r"]        = true;
  ac["t"]        = true;
  ac["hex"]      = true;
  ac["alt_baro"]  = true;
  ac["gs"]        = true;
  ac["baro_rate"] = true;   // climb/descent, i.e. departing vs arriving
  ac["dst"]      = true;
  ac["dir"]      = true;
  ac["track"]        = true;   // direction of travel, for the radar glyphs
  ac["true_heading"] = true;   // fallback when track is absent

  char url[128];
  const Settings& cfg = settings();
  snprintf(url, sizeof(url), FLIGHT_API_BASE "/%.5f/%.5f/%d",
           (double)OBS_LAT, (double)OBS_LON, cfg.radiusNm);

  JsonDocument doc;
  if (!httpGetJson(url, doc, filter)) return TRACK_ERROR;

  JsonArrayConst list = doc["ac"].as<JsonArrayConst>();
  if (list.isNull()) return TRACK_ERROR;   // 200 OK but not the shape we expect

  out.count = 0;
  out.totalInView = 0;

  for (JsonObjectConst a : list) {
    int altFt;
    if (!parseAltitude(a["alt_baro"], altFt)) continue;   // "ground"
    if (altFt < MIN_ALTITUDE_FT) continue;

    float gs = a["gs"] | 0.0f;
    if (gs < MIN_GROUNDSPEED_KT) continue;                // taxiing at EWR

    if (!a["dst"].is<float>() || !a["dir"].is<float>()) continue;
    float dst = a["dst"].as<float>();
    float dir = a["dir"].as<float>();

    // Bearing relative to the window, normalised to -180..180 (0 = straight out).
    float rel = fmodf(dir - cfg.headingDeg + 540.0f, 360.0f) - 180.0f;

    // Height above the observer's eye, not above sea level: the panel is on a
    // 6th floor, so the feed's MSL altitude overstates how high the aircraft
    // sits relative to the window.
    float altNm = (altFt - OBSERVER_ALT_FT) / FT_PER_NM;
    if (altNm <= 0.0f) continue;                  // at or below eye level
    float elev  = degrees(atan2f(altNm, dst));

    float slant = sqrtf(dst * dst + altNm * altNm);

    // Bearing and elevation decide visibility, but no longer decide whether we
    // keep the aircraft: the radar plots the full 360, so out-of-window traffic
    // is stored and simply tagged.
    bool inWindow = fabsf(rel) <= cfg.fovHalfDeg &&
                    elev >= cfg.minElevDeg &&
                    elev <= cfg.maxElevDeg;
    if (inWindow) out.totalInView++;

    Flight cand;
    copyTrimmed(cand.callsign,     sizeof(cand.callsign),     a["flight"] | "");
    copyTrimmed(cand.registration, sizeof(cand.registration), a["r"]      | "");
    copyTrimmed(cand.icaoType,     sizeof(cand.icaoType),     a["t"]      | "");
    copyTrimmed(cand.hex,          sizeof(cand.hex),          a["hex"]    | "");
    // Direction of travel. Not every aircraft reports `track`; fall back to
    // magnetic-ish heading, then to the bearing from us so a glyph always has
    // some orientation rather than defaulting to due north.
    float trk;
    if (a["track"].is<float>())              trk = a["track"].as<float>();
    else if (a["true_heading"].is<float>())  trk = a["true_heading"].as<float>();
    else                                     trk = dir;

    cand.distanceNm    = dst;
    cand.bearingDeg    = dir;
    cand.relBearingDeg = rel;
    cand.relTrackDeg   = fmodf(trk - cfg.headingDeg + 540.0f, 360.0f) - 180.0f;
    cand.elevationDeg  = elev;
    cand.slantRangeNm  = slant;
    cand.altitudeFt      = altFt;
    cand.groundSpeedKt   = (int)lroundf(gs);
    cand.verticalRateFpm = a["baro_rate"] | 0;
    cand.inWindow        = inWindow;
    cand.valid           = true;

    insertSorted(out, cand);
  }

  // The nearest aircraft overall is often behind you, so report the nearest
  // one actually in the window -- that is what the detail view will show.
  const Flight* lead = nullptr;
  for (int i = 0; i < out.count; i++) {
    if (out.items[i].inWindow) { lead = &out.items[i]; break; }
  }

  logf("[track] %d airborne (%d in window), nearest visible %s "
                "at %.1fnm rel %+.0f elev %.0f\n",
                out.count, out.totalInView,
                lead ? lead->callsign : "-",
                lead ? lead->slantRangeNm : 0.0f,
                lead ? lead->relBearingDeg : 0.0f,
                lead ? lead->elevationDeg : 0.0f);

  return out.count > 0 ? TRACK_OK : TRACK_NONE;
}

bool selectFlight(const FlightList& list, const Flight& current, Flight& out) {
  // The list now carries every bearing so the radar can draw a full 360, but
  // the detail view must only ever show something actually out the window.
  const Flight* best = nullptr;
  for (int i = 0; i < list.count; i++) {
    if (list.items[i].inWindow) { best = &list.items[i]; break; }   // sorted
  }
  if (!best) return false;

  // If the aircraft already on screen is still visible, refresh its readings
  // and keep it unless something else is clearly closer. Without this the
  // display flips between two similar targets on alternate polls.
  for (int i = 0; i < list.count; i++) {
    const Flight& f = list.items[i];
    if (!f.inWindow) continue;
    if (!current.valid || strcmp(current.hex, f.hex) != 0) continue;

    bool switchAway = strcmp(best->hex, f.hex) != 0 &&
                      best->slantRangeNm < f.slantRangeNm * SWITCH_HYSTERESIS;
    out = switchAway ? *best : f;
    return true;
  }

  out = *best;
  return true;
}

// ----------------------------------------------------------------------------
// Route lookup, with a small cache. adsbdb is a free community service, so we
// query it only when the displayed callsign changes.
// ----------------------------------------------------------------------------
#define ROUTE_CACHE_SIZE 8

struct RouteCacheEntry {
  char  callsign[10];
  Route route;
  bool  used;
};

static RouteCacheEntry routeCache[ROUTE_CACHE_SIZE];
static uint8_t routeCacheNext = 0;

bool lookupRoute(const char* callsign, Route& out) {
  if (!callsign || !callsign[0]) return false;

  for (int i = 0; i < ROUTE_CACHE_SIZE; i++) {
    if (routeCache[i].used && strcmp(routeCache[i].callsign, callsign) == 0) {
      out = routeCache[i].route;
      return out.valid;
    }
  }

  JsonDocument filter;
  JsonObject fr = filter["response"]["flightroute"].to<JsonObject>();
  fr["callsign_iata"] = true;
  fr["airline"]["name"] = true;
  fr["airline"]["iata"] = true;
  fr["airline"]["icao"] = true;
  fr["origin"]["iata_code"] = true;
  fr["destination"]["iata_code"] = true;

  char url[96];
  snprintf(url, sizeof(url), "https://api.adsbdb.com/v0/callsign/%s", callsign);

  Route r;
  r.valid = false;
  r.airlineName[0] = r.airlineIata[0] = r.airlineIcao[0] = '\0';
  r.flightNumber[0] = r.originIata[0] = r.destIata[0] = '\0';

  JsonDocument doc;
  if (httpGetJson(url, doc, filter)) {
    // Unknown callsigns come back as {"response":"unknown callsign"}.
    JsonObjectConst route = doc["response"]["flightroute"].as<JsonObjectConst>();
    if (!route.isNull()) {
      copyTrimmed(r.airlineName,  sizeof(r.airlineName),  route["airline"]["name"] | "");
      copyTrimmed(r.airlineIata,  sizeof(r.airlineIata),  route["airline"]["iata"] | "");
      copyTrimmed(r.airlineIcao,  sizeof(r.airlineIcao),  route["airline"]["icao"] | "");
      copyTrimmed(r.flightNumber, sizeof(r.flightNumber), route["callsign_iata"]   | "");
      copyTrimmed(r.originIata,   sizeof(r.originIata),   route["origin"]["iata_code"] | "");
      copyTrimmed(r.destIata,     sizeof(r.destIata),     route["destination"]["iata_code"] | "");
      r.valid = (r.originIata[0] != '\0' || r.destIata[0] != '\0');
    }
  }

  // Cache negative results too, so unknown callsigns aren't re-queried each poll.
  RouteCacheEntry& slot = routeCache[routeCacheNext];
  routeCacheNext = (routeCacheNext + 1) % ROUTE_CACHE_SIZE;
  strncpy(slot.callsign, callsign, sizeof(slot.callsign) - 1);
  slot.callsign[sizeof(slot.callsign) - 1] = '\0';
  slot.route = r;
  slot.used  = true;

  out = r;
  return r.valid;
}
