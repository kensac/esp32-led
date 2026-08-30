#include "tracker.h"
#include "config.h"

#include <WiFi.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <esp_task_wdt.h>

// ----------------------------------------------------------------------------
// Over-the-air updates, pull-based.
//
// This is not a preference. The usual ESP32 OTA (ArduinoOTA / espota) works by
// the flashing machine connecting TO the board, and on this network nothing
// can: the apartment WiFi blocks client-to-client traffic, which is why the Mac
// cannot serve test data to the board and why the rpi is reachable over
// Tailscale only. The board can make outbound connections and nothing else, so
// the board has to be the one that asks.
//
// The host is GitHub Releases, because github.com/kensac/esp32-led is public:
// no homelab involvement, no credential to leak on a device sitting in a
// window, no service to keep up. The board fetches a small manifest, compares
// one integer, and only then spends bandwidth on a 1.3MB image.
//
// Safety comes from the partition table, not from this code:
// min_spiffs.csv gives two 1.875MB app slots, so the new image is written to
// the slot the board is NOT running from. A download that fails, a truncated
// image, or a bad checksum leaves the running slot untouched and the panel
// keeps working. That is the reason platformio.ini chose min_spiffs over
// huge_app -- huge_app is bigger but drops the second OTA slot, which would
// make a failed update a brick, on a device that cannot be reached to reflash.
// ----------------------------------------------------------------------------

static unsigned long lastCheckMs = 0;
static bool          enabled     = false;
static int           lastFailCode = 0;

// A 1.3MB image over TLS takes well over the watchdog's timeout, and
// httpUpdate.update() blocks for the whole download. Without this the task
// watchdog fires mid-flash and reboots the board in the middle of writing the
// inactive slot -- recoverable, since the running slot is intact, but it would
// mean OTA could never actually complete. Feeding from the progress callback
// keeps the watchdog armed for a genuine hang while letting a slow-but-moving
// download run as long as it needs.
static void otaProgress(int done, int total) {
  esp_task_wdt_reset();
  static int lastPct = -1;
  if (total <= 0) return;
  int pct = (done * 100) / total;
  if (pct != lastPct && pct % 20 == 0) {
    logf("[ota] %d%% (%d/%d)\n", pct, done, total);
    lastPct = pct;
  }
}

void otaBegin() {
  enabled = (strlen(OTA_MANIFEST_URL) > 0);
  logf("[ota] firmware v%d, %s\n", FIRMWARE_VERSION,
       enabled ? "update checks on" : "update checks off");
  // Stagger the first check away from boot. A board stuck in a restart loop
  // would otherwise hammer GitHub once per cycle, and the first minutes after
  // a restart are when the flight display most needs the bandwidth.
  lastCheckMs = millis();
}

// Fetch the manifest and, if it names a newer build, hand its URL to
// httpUpdate. Everything here is best-effort: on any failure the board carries
// on running the image it is already on.
static void checkForUpdate() {
  WiFiClientSecure tls;
  tls.setInsecure();          // see net_logs.cpp on why nothing is pinned here
  tls.setTimeout(10000);

  HTTPClient http;
  http.setTimeout(10000);
  http.setConnectTimeout(10000);
  http.setUserAgent(HTTP_USER_AGENT);
  http.setReuse(false);
  // GitHub serves release assets as a redirect to objects.githubusercontent.com,
  // so following redirects is mandatory, not defensive.
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  if (!http.begin(tls, OTA_MANIFEST_URL)) return;

  healthPhase("ota-manifest");
  int code = http.GET();
  healthPhase("idle");
  if (code != HTTP_CODE_OK) {
    // 404 is the normal state before the first release is published, so this
    // logs once per state change rather than once an hour forever.
    if (code != lastFailCode) {
      logf("[ota] manifest -> %d\n", code);
      lastFailCode = code;
    }
    http.end();
    return;
  }
  String body = http.getString();
  http.end();
  lastFailCode = 0;

  JsonDocument doc;
  if (deserializeJson(doc, body)) {
    logf("[ota] unparseable manifest\n");
    return;
  }

  int version = doc["version"] | -1;
  const char* url = doc["url"] | "";
  if (version < 0 || !url[0]) {
    logf("[ota] manifest missing version/url\n");
    return;
  }
  if (version <= FIRMWARE_VERSION) return;   // already current; say nothing

  logf("[ota] v%d available (running v%d), updating\n", version, FIRMWARE_VERSION);
  logsFlushBlocking(2000);   // this line is worth having if the update wedges

  WiFiClientSecure dl;
  dl.setInsecure();
  dl.setTimeout(20000);

  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(true);
  httpUpdate.onProgress(otaProgress);

  healthPhase("ota-download");
  t_httpUpdate_return ret = httpUpdate.update(dl, url);
  healthPhase("idle");
  switch (ret) {
    case HTTP_UPDATE_OK:
      // Unreachable in practice: rebootOnUpdate(true) restarts into the new
      // slot before this returns.
      logf("[ota] updated to v%d\n", version);
      break;
    case HTTP_UPDATE_NO_UPDATES:
      logf("[ota] server reported no update\n");
      break;
    case HTTP_UPDATE_FAILED:
    default:
      // The running slot is untouched, so this is a retry-in-an-hour, not an
      // incident.
      logf("[ota] failed: %d %s\n", httpUpdate.getLastError(),
           httpUpdate.getLastErrorString().c_str());
      break;
  }
}

void otaTick() {
  if (!enabled) return;
  if (WiFi.status() != WL_CONNECTED) return;

  unsigned long now = millis();
  if (now - lastCheckMs < OTA_CHECK_INTERVAL_MS) return;
  lastCheckMs = now;
  checkForUpdate();
}
