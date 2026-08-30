#include <WiFi.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>

#include "tracker.h"
#include "config.h"

// --------------------------------
// -------   Matrix Config   ------
// --------------------------------
const int panelResX = 64;
const int panelResY = 64;
const int panel_chain = 1;

MatrixPanel_I2S_DMA* dma_display = nullptr;

static Flight     currentFlight;
static Route      currentRoute;
static FlightList currentList;
static View       currentView  = VIEW_DETAIL;

static unsigned long lastPollMs   = 0;
static unsigned long lastRemoteMs = 0;
static unsigned long lastTargetMs = 0;
static bool          screenBlank  = false;
static int           pollFailures = 0;

static const char* viewName(View v) {
  switch (v) {
    case VIEW_DETAIL: return "detail";
    case VIEW_LIST:   return "list";
    case VIEW_RADAR:  return "radar";
    default:          return "?";
  }
}

// Draw whatever the current view is from cached state, so switching views
// repaints immediately instead of waiting for the next poll.
static void render(bool stale) {
  switch (currentView) {
    case VIEW_LIST:  uiShowList(currentList, currentFlight, stale);  break;
    case VIEW_RADAR: uiShowRadar(currentList, currentFlight, stale); break;
    case VIEW_DETAIL:
    default:
      if (currentFlight.valid) uiShowFlight(currentFlight, currentRoute, stale);
      else uiShowMessage("No traffic", "in view", dma_display->color565(80, 80, 80));
      break;
  }
}

static void cycleView() {
  currentView = (View)((currentView + 1) % VIEW_COUNT);
  logf("[view] %s\n", viewName(currentView));
  screenBlank = false;
  render(millis() - lastTargetMs > STALE_AFTER_MS && currentFlight.valid);
}

void displaySetup() {
  HUB75_I2S_CFG mxconfig(panelResX, panelResY, panel_chain);
  mxconfig.gpio.e = 18;
  mxconfig.clkphase = false;

  dma_display = new MatrixPanel_I2S_DMA(mxconfig);
  dma_display->begin();
  dma_display->setBrightness8(BRIGHTNESS_ACTIVE);
  dma_display->clearScreen();
}

void connectWiFi() {
  uiShowMessage("WiFi", WIFI_SSID, dma_display->color565(255, 255, 0));

  healthPhase("wifi-connect");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.print("Connecting to WiFi");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 30000) {
    delay(500);
    Serial.print(".");
    // This wait is the longest stretch in setup() that does not go through
    // loop(), and the watchdog is already armed by here. Feed it, or a slow
    // association reboots the board while it is doing exactly the right thing.
    healthTick();
  }
  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {
    logf("WiFi failed, restarting\n");
    uiShowMessage("WiFi failed", "retrying", dma_display->color565(255, 0, 0));
    delay(3000);
    ESP.restart();
  }

  logf("Connected: %s (rssi %d)\n",
       WiFi.localIP().toString().c_str(), WiFi.RSSI());
  healthPhase("idle");
}

void setup() {
  Serial.begin(115200);
  delay(200);

  currentFlight.valid = false;
  currentRoute.valid  = false;
  currentList.count = currentList.totalInView = 0;

  // Before anything that can hang, and before the display: this reports why
  // the LAST boot happened, which is the single most useful line in the log
  // after the panel has gone quiet and come back on its own.
  healthBegin();

  displaySetup();
  uiBegin(dma_display);
  // Calibrate touch with the panel already running, so the baseline includes
  // the DMA noise it will have to reject.
  touchBegin();
  connectWiFi();

  // After WiFi, because the first thing it does is start an NTP sync -- Loki
  // indexes on wall-clock time and millis() is not one.
  logsBegin();
  otaBegin();

  uiShowMessage("Scanning", "for traffic", dma_display->color565(0, 200, 255));
  // Heap headroom at boot, with the panel's DMA buffers already allocated.
  // Worth watching: the flight feed needs a contiguous ~35KB and a TLS
  // handshake wants ~40KB more.
  logf("Heap free %u, largest block %u, tracking up to %d aircraft\n",
                ESP.getFreeHeap(), ESP.getMaxAllocHeap(), MAX_TRACKED);
  logf("Observer %.5f,%.5f window %.0fdeg +/-%.0f radius %dnm\n",
                (double)OBS_LAT, (double)OBS_LON,
                (double)settings().headingDeg, (double)settings().fovHalfDeg,
                settings().radiusNm);
}

void loop() {
  unsigned long now = millis();

  // Every pass, not once per poll: the watchdog is measuring whether loop()
  // still turns over at all, and the heap guard wants samples between the
  // network calls rather than only after them.
  healthTick();
  logsTick();
  otaTick();

  // Input is checked every pass, not once per poll, so the panel reacts
  // immediately rather than up to POLL_INTERVAL_MS later.
  if (touchPressed()) cycleView();
  while (Serial.available()) {
    int c = Serial.read();
    if (c == 'n' || c == 'N' || c == ' ') cycleView();   // cycle without a pad
    else if (c == 't' || c == 'T') touchDebugDump(15000);
  }

  // Remote view control. Kept on its own timer so it stays responsive
  // independently of the slower flight poll.
  if (WiFi.status() == WL_CONNECTED &&
      now - lastRemoteMs >= REMOTE_STATE_POLL_MS) {
    lastRemoteMs = now;
    RemoteState rs;
    healthPhase("remote-state");
    bool gotRemote = fetchRemoteState(rs);
    healthPhase("idle");
    if (gotRemote) {
      bool dirty = false;

      if (rs.view >= 0 && rs.view != currentView) {
        currentView = (View)rs.view;
        logf("[view] %s (remote)\n", viewName(currentView));
        dirty = true;
      }
      if (rs.brightness >= 0 && (uint8_t)rs.brightness != uiGetBrightness()) {
        logf("[bright] %d%s\n", rs.brightness,
                      rs.brightness == 0 ? " (off)" : "");
        uiSetBrightness((uint8_t)rs.brightness);
        dirty = true;
      }

      if (rs.radarGlyph >= 0 && rs.radarGlyph != settings().radarGlyph) {
        settings().radarGlyph = rs.radarGlyph;
        logf("[cfg] radar_style %s\n",
                      rs.radarGlyph == GLYPH_DOT ? "dot" : "chevron");
        dirty = true;
      }

      // Window geometry. inWindow, relative bearing and relative track are all
      // derived during the poll, so a change here needs a fresh one to take
      // effect -- force it rather than leave the compass wrong for 6s.
      Settings& s = settings();
      bool geom = false;
      geom |= applySetting(s, "heading",   rs.headingDeg);
      geom |= applySetting(s, "fov",       rs.fovHalfDeg);
      geom |= applySetting(s, "min_elev",  rs.minElevDeg);
      geom |= applySetting(s, "max_elev",  rs.maxElevDeg);
      geom |= applySetting(s, "radius_nm",
                           rs.radiusNm > 0 ? (float)rs.radiusNm : NAN);
      if (geom) {
        logf("[cfg] heading %.0f fov +/-%.0f elev %.1f..%.0f radius %dnm\n",
                      s.headingDeg, s.fovHalfDeg, s.minElevDeg, s.maxElevDeg,
                      s.radiusNm);
        lastPollMs = 0;          // re-poll on the next loop pass
        dirty = true;
      }

      if (dirty) {
        screenBlank = false;
        render(currentFlight.valid && now - lastTargetMs > STALE_AFTER_MS);
      }
    }
  }

  if (WiFi.status() != WL_CONNECTED) {
    logf("WiFi dropped, reconnecting\n");
    WiFi.reconnect();
    delay(2000);
    return;
  }

  if (now - lastPollMs < POLL_INTERVAL_MS) {
    delay(20);
    return;
  }
  lastPollMs = now;

  // Poll straight into the persistent list rather than a local: at
  // MAX_TRACKED=128 a FlightList is ~10KB, which does not belong on the loop
  // stack next to a TLS handshake. Safe because pollFlights returns
  // TRACK_ERROR before it touches `out`, so a failed poll leaves this intact.
  healthPhase("flight-poll");
  TrackResult result = pollFlights(currentList);
  healthPhase("idle");

  // A failed poll says nothing about the sky, so don't let it age out the
  // aircraft on screen. Repeated failures usually mean the association is
  // wedged rather than that traffic stopped, so bounce WiFi.
  if (result == TRACK_ERROR) {
    if (++pollFailures >= 5) {
      logf("[net] %d consecutive poll failures, reconnecting WiFi\n",
                    pollFailures);
      pollFailures = 0;
      WiFi.disconnect();
      delay(500);
      WiFi.reconnect();
    }
    return;
  }
  pollFailures = 0;
  // Both TRACK_OK and TRACK_NONE land here. An empty sky is a successful poll
  // -- it is a real answer from a working feed -- so it must count as alive,
  // or a quiet night would restart the board every ten minutes.
  healthPollSucceeded();

  Flight found;
  if (result == TRACK_OK && selectFlight(currentList, currentFlight, found)) {
    // Only hit adsbdb when the aircraft actually changes.
    bool changed = !currentFlight.valid || strcmp(currentFlight.hex, found.hex) != 0;
    currentFlight = found;
    lastTargetMs  = now;
    screenBlank   = false;

    if (changed) {
      currentRoute.valid = false;
      if (found.callsign[0]) {
        healthPhase("route-lookup");
        lookupRoute(found.callsign, currentRoute);
        healthPhase("idle");
      }
      logf("[show] %s %s %s>%s\n", found.callsign,
                    currentRoute.valid ? currentRoute.airlineName : "(no route)",
                    currentRoute.valid ? currentRoute.originIata : "?",
                    currentRoute.valid ? currentRoute.destIata : "?");
    }

    render(false);
    return;
  }

  // Nothing in the window arc.
  if (!currentFlight.valid) {
    render(false);
    return;
  }

  unsigned long idle = now - lastTargetMs;
  if (idle > CLEAR_AFTER_MS) {
    if (!screenBlank) {
      uiClear();
      screenBlank = true;
      currentFlight.valid = false;
    }
  } else if (idle > STALE_AFTER_MS) {
    // Hold the last aircraft on screen, dimmed, so the panel is never blank
    // right after something passes.
    render(true);
  }
}
