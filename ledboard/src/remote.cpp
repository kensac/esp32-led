#include "tracker.h"
#include "config.h"

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>

// ----------------------------------------------------------------------------
// Remote view control.
//
// The board asks the homelab which page to show, so the view can be changed
// from a phone or a web UI rather than a touch pad.
//
// Storage is the existing PocketBase instance at pocketbase.kanishksachdev.com
// rather than a new service. Its traefik router carries no authentik
// middleware, so it answers with its own API directly -- which matters because
// the ESP32 cannot perform an OAuth flow. Read access is controlled by
// PocketBase's own per-collection API rules.
//
// Two response shapes are accepted:
//
//   {"items":[{"view":"list","brightness":128}]}   PocketBase records listing
//   {"view":"list","brightness":128}               any equivalent endpoint
//
// `view` may be "detail" / "list" / "radar" or 0 / 1 / 2.
// `brightness` is 0..255, where 0 blanks the panel but keeps it polling.
//
// Fields are independent: a document with only one of them leaves the other
// as it was. An unreachable host or missing collection changes nothing.
// ----------------------------------------------------------------------------

static bool viewFromName(const char* s, int& out) {
  if (!s || !*s) return false;
  if (!strcasecmp(s, "detail") || !strcmp(s, "0")) { out = VIEW_DETAIL; return true; }
  if (!strcasecmp(s, "list")   || !strcmp(s, "1")) { out = VIEW_LIST;   return true; }
  if (!strcasecmp(s, "radar")  || !strcmp(s, "2")) { out = VIEW_RADAR;  return true; }
  return false;
}

static bool viewFromVariant(JsonVariantConst v, int& out) {
  if (v.is<const char*>()) return viewFromName(v.as<const char*>(), out);
  if (v.is<int>()) {
    int n = v.as<int>();
    if (n >= 0 && n < VIEW_COUNT) { out = n; return true; }
  }
  return false;
}

// Only complain when the situation changes, so an unreachable homelab does not
// fill the log at every poll.
static int lastFailCode = 0;

// Pull the recognised settings out of one record/object. Absent fields are
// left as -1 so a partial document only changes what it mentions.
// Read one optional number. Returns NaN when the field is absent or not a
// number, which is what marks a setting as "leave alone".
static float numberOrNan(JsonVariantConst v) {
  if (v.is<float>() || v.is<int>()) return v.as<float>();
  return NAN;
}

static bool extractState(JsonVariantConst src, RemoteState& out) {
  if (src.isNull()) return false;
  bool any = false;

  int v;
  if (viewFromVariant(src["view"], v)) { out.view = v; any = true; }

  JsonVariantConst b = src["brightness"];
  if (b.is<int>() || b.is<float>()) {
    int n = b.as<int>();
    if (n < 0) n = 0;
    if (n > 255) n = 255;
    out.brightness = n;   // 0 is meaningful: blank the panel, keep polling
    any = true;
  }

  out.headingDeg = numberOrNan(src["heading"]);
  out.fovHalfDeg = numberOrNan(src["fov"]);
  out.minElevDeg = numberOrNan(src["min_elev"]);
  out.maxElevDeg = numberOrNan(src["max_elev"]);
  if (!isnan(out.headingDeg) || !isnan(out.fovHalfDeg) ||
      !isnan(out.minElevDeg) || !isnan(out.maxElevDeg)) any = true;

  JsonVariantConst r = src["radius_nm"];
  if (r.is<int>() || r.is<float>()) { out.radiusNm = r.as<int>(); any = true; }

  JsonVariantConst g = src["radar_style"];
  if (g.is<const char*>()) {
    const char* t = g.as<const char*>();
    if (!strcasecmp(t, "chevron")) { out.radarGlyph = GLYPH_CHEVRON; any = true; }
    else if (!strcasecmp(t, "dot") || !strcasecmp(t, "dots")) {
      out.radarGlyph = GLYPH_DOT; any = true;
    }
  } else if (g.is<int>()) {
    int n = g.as<int>();
    if (n == GLYPH_CHEVRON || n == GLYPH_DOT) { out.radarGlyph = n; any = true; }
  }

  return any;
}

bool fetchRemoteState(RemoteState& out) {
  out.view = out.brightness = out.radiusNm = out.radarGlyph = -1;
  out.headingDeg = out.fovHalfDeg = NAN;
  out.minElevDeg = out.maxElevDeg = NAN;
  if (strlen(REMOTE_STATE_URL) == 0) return false;   // feature disabled
  if (WiFi.status() != WL_CONNECTED) return false;

  bool secure = strncmp(REMOTE_STATE_URL, "https:", 6) == 0;

  WiFiClientSecure tls;
  WiFiClient plain;
  if (secure) {
    tls.setInsecure();       // no cert pinning; the payload is a view name
    tls.setTimeout(8000);
  }
  // WiFiClientSecure derives from WiFiClient, which is what begin() takes.
  WiFiClient& client = secure ? (WiFiClient&)tls : plain;

  HTTPClient http;
  http.setTimeout(8000);
  http.setConnectTimeout(8000);
  http.setUserAgent(HTTP_USER_AGENT);
  http.setReuse(false);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  if (!http.begin(client, REMOTE_STATE_URL)) return false;

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    if (code != lastFailCode) {
      Serial.printf("[remote] %s -> %d (keeping current view)\n",
                    REMOTE_STATE_URL, code);
      lastFailCode = code;
    }
    http.end();
    return false;
  }

  // A few hundred bytes at most, so a plain String is fine here -- unlike the
  // ~35KB flight feed, which needs the explicit buffered read.
  String body = http.getString();
  http.end();

  if (lastFailCode != 0) {
    Serial.println("[remote] state endpoint reachable again");
    lastFailCode = 0;
  }

  JsonDocument doc;
  if (deserializeJson(doc, body)) {
    Serial.println("[remote] unparseable state payload");
    return false;
  }

  JsonArrayConst items = doc["items"].as<JsonArrayConst>();
  if (!items.isNull() && items.size() > 0) return extractState(items[0], out);
  return extractState(doc.as<JsonVariantConst>(), out);
}
