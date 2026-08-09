#include "tracker.h"
#include "config.h"

#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <math.h>

static const float FT_PER_NM = 6076.12f;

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

static bool httpGetJson(const char* url, JsonDocument& doc,
                        const JsonDocument& filter) {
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
    Serial.printf("[http] %s -> %d\n", url, code);
    http.end();
    return false;
  }

  // Filtered parse: memory scales with the fields we keep, not the response,
  // which matters because a busy 40nm radius returns ~80 aircraft.
  DeserializationError err =
      deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();

  if (err) {
    Serial.printf("[json] %s\n", err.c_str());
    return false;
  }
  return true;
}

bool findVisibleFlight(const Flight& current, Flight& out) {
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

  char url[128];
  snprintf(url, sizeof(url), "https://api.airplanes.live/v2/point/%.5f/%.5f/%d",
           (double)OBS_LAT, (double)OBS_LON, SEARCH_RADIUS_NM);

  JsonDocument doc;
  if (!httpGetJson(url, doc, filter)) return false;

  JsonArrayConst list = doc["ac"].as<JsonArrayConst>();
  if (list.isNull()) return false;

  Flight best;    // closest qualifying aircraft overall
  Flight matched; // the one already on screen, if it is still in view
  best.valid = matched.valid = false;
  float bestSlant = 1e9f;
  int considered = 0;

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
    float rel = fmodf(dir - WINDOW_HEADING_DEG + 540.0f, 360.0f) - 180.0f;
    if (fabsf(rel) > WINDOW_FOV_HALF_DEG) continue;

    float altNm = altFt / FT_PER_NM;
    float elev  = degrees(atan2f(altNm, dst));
    if (elev < MIN_ELEVATION_DEG || elev > MAX_ELEVATION_DEG) continue;

    float slant = sqrtf(dst * dst + altNm * altNm);
    considered++;

    Flight cand;
    copyTrimmed(cand.callsign,     sizeof(cand.callsign),     a["flight"] | "");
    copyTrimmed(cand.registration, sizeof(cand.registration), a["r"]      | "");
    copyTrimmed(cand.icaoType,     sizeof(cand.icaoType),     a["t"]      | "");
    copyTrimmed(cand.hex,          sizeof(cand.hex),          a["hex"]    | "");
    cand.distanceNm    = dst;
    cand.bearingDeg    = dir;
    cand.relBearingDeg = rel;
    cand.elevationDeg  = elev;
    cand.slantRangeNm  = slant;
    cand.altitudeFt      = altFt;
    cand.groundSpeedKt   = (int)lroundf(gs);
    cand.verticalRateFpm = a["baro_rate"] | 0;
    cand.valid           = true;

    if (slant < bestSlant) {
      bestSlant = slant;
      best = cand;
    }

    // Refresh the aircraft already on screen so its readings stay live even
    // when it is no longer the closest.
    if (current.valid && strcmp(current.hex, cand.hex) == 0) matched = cand;
  }

  Serial.printf("[track] %d in view, best %s at %.1fnm rel %+.0f elev %.0f\n",
                considered, best.valid ? best.callsign : "-",
                best.valid ? best.slantRangeNm : 0.0f,
                best.valid ? best.relBearingDeg : 0.0f,
                best.valid ? best.elevationDeg : 0.0f);

  // The aircraft on screen is still visible: hold it unless something else is
  // clearly closer, so two similar targets don't swap every poll.
  if (matched.valid) {
    bool switchAway = best.valid && strcmp(best.hex, matched.hex) != 0 &&
                      best.slantRangeNm < matched.slantRangeNm * SWITCH_HYSTERESIS;
    out = switchAway ? best : matched;
    return true;
  }

  if (!best.valid) return false;
  out = best;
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
