#include "tracker.h"
#include "config.h"

#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <math.h>

static const float FT_PER_NM = 6076.12f;

// ----------------------------------------------------------------------------
// Runtime settings
// ----------------------------------------------------------------------------
// The radius ceiling is not arbitrary: the feed is ~35KB at 40nm and grows
// with the area, so around 50nm it approaches MAX_BODY_BYTES. Past that the
// body would be truncated and every poll would fail, so the clamp keeps the
// board working rather than letting a slider break it.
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

// Largest body we will buffer. The 40nm feed runs ~35KB; the cap stops a
// surprise response from exhausting the heap.
static const size_t MAX_BODY_BYTES = 72 * 1024;
static const unsigned long BODY_IDLE_TIMEOUT_MS = 10000;

// Read the whole body into `buf` with an explicit idle timeout.
//
// Parsing straight off the TLS socket looks tidier but is unreliable here:
// when the stream briefly runs dry ArduinoJson sees read() == -1, treats it as
// end of document, and reports IncompleteInput. Draining the socket ourselves
// makes the "no data yet" and "actually finished" cases distinguishable.
static bool readBody(HTTPClient& http, uint8_t* buf, size_t cap, size_t& outLen) {
  WiFiClient* stream = http.getStreamPtr();
  if (!stream) return false;

  int expected = http.getSize();   // -1 when the server does not send a length
  size_t got = 0;
  unsigned long lastData = millis();

  while (got < cap) {
    int avail = stream->available();
    if (avail <= 0) {
      bool done = expected > 0 && got >= (size_t)expected;
      if (done) break;
      if (!http.connected()) break;
      if (millis() - lastData > BODY_IDLE_TIMEOUT_MS) {
        Serial.printf("[http] body idle timeout at %u bytes\n", (unsigned)got);
        break;
      }
      delay(2);
      continue;
    }

    size_t want = (size_t)avail;
    if (want > cap - got) want = cap - got;
    int n = stream->readBytes(buf + got, want);
    if (n <= 0) { delay(2); continue; }
    got += (size_t)n;
    lastData = millis();

    if (expected > 0 && got >= (size_t)expected) break;
  }

  outLen = got;
  if (expected > 0 && got < (size_t)expected) {
    Serial.printf("[http] short read %u/%d\n", (unsigned)got, expected);
    return false;
  }
  return got > 0;
}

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
    Serial.println("[http] begin failed");
    return false;
  }

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    // A real HTTP status is a definitive answer. 404 from adsbdb just means
    // the callsign is unknown; retrying would only waste a poll interval.
    Serial.printf("[http] %s -> %d\n", url, code);
    retryable = (code < 0);      // negative codes are transport failures
    http.end();
    return false;
  }

  int expected = http.getSize();
  size_t cap = (expected > 0) ? (size_t)expected + 1 : MAX_BODY_BYTES;
  if (cap > MAX_BODY_BYTES) cap = MAX_BODY_BYTES;

  uint8_t* buf = (uint8_t*)malloc(cap);
  if (!buf) {
    Serial.printf("[http] malloc %u failed (heap %u, max block %u)\n",
                  (unsigned)cap, ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    http.end();
    return false;
  }

  size_t len = 0;
  bool ok = readBody(http, buf, cap, len);
  http.end();

  if (ok) {
    DeserializationError err =
        deserializeJson(doc, buf, len, DeserializationOption::Filter(filter));
    if (err) {
      Serial.printf("[json] %s (%u bytes, heap %u)\n",
                    err.c_str(), (unsigned)len, ESP.getFreeHeap());
      ok = false;
    }
  }

  free(buf);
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

// Insert into a list kept sorted by slant range, dropping the farthest when
// full. MAX_TRACKED is small, so a straight insertion beats sorting after.
static void insertSorted(FlightList& list, const Flight& f) {
  int pos = list.count;
  while (pos > 0 && list.items[pos - 1].slantRangeNm > f.slantRangeNm) pos--;
  if (pos >= MAX_TRACKED) return;

  int last = (list.count < MAX_TRACKED) ? list.count : MAX_TRACKED - 1;
  for (int i = last; i > pos; i--) list.items[i] = list.items[i - 1];
  list.items[pos] = f;
  if (list.count < MAX_TRACKED) list.count++;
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
  snprintf(url, sizeof(url), "https://api.airplanes.live/v2/point/%.5f/%.5f/%d",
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

  Serial.printf("[track] %d airborne (%d in window), nearest visible %s "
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
