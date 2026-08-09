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

static Flight currentFlight;
static Route  currentRoute;
static unsigned long lastPollMs   = 0;
static unsigned long lastTargetMs = 0;
static bool          screenBlank  = false;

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

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.print("Connecting to WiFi");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 30000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi failed, restarting");
    uiShowMessage("WiFi failed", "retrying", dma_display->color565(255, 0, 0));
    delay(3000);
    ESP.restart();
  }

  Serial.print("Connected: ");
  Serial.println(WiFi.localIP());
}

void setup() {
  Serial.begin(115200);
  delay(200);

  currentFlight.valid = false;
  currentRoute.valid  = false;

  displaySetup();
  uiBegin(dma_display);
  connectWiFi();

  uiShowMessage("Scanning", "for traffic", dma_display->color565(0, 200, 255));
  Serial.printf("Observer %.5f,%.5f window %.0fdeg +/-%.0f radius %dnm\n",
                (double)OBS_LAT, (double)OBS_LON,
                (double)WINDOW_HEADING_DEG, (double)WINDOW_FOV_HALF_DEG,
                SEARCH_RADIUS_NM);
}

void loop() {
  unsigned long now = millis();

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi dropped, reconnecting");
    WiFi.reconnect();
    delay(2000);
    return;
  }

  if (now - lastPollMs < POLL_INTERVAL_MS) {
    delay(50);
    return;
  }
  lastPollMs = now;

  Flight found;
  if (findVisibleFlight(currentFlight, found)) {
    // Only hit adsbdb when the aircraft actually changes.
    bool changed = !currentFlight.valid || strcmp(currentFlight.hex, found.hex) != 0;
    currentFlight = found;
    lastTargetMs  = now;
    screenBlank   = false;

    if (changed) {
      currentRoute.valid = false;
      if (found.callsign[0]) lookupRoute(found.callsign, currentRoute);
      Serial.printf("[show] %s %s %s>%s\n", found.callsign,
                    currentRoute.valid ? currentRoute.airlineName : "(no route)",
                    currentRoute.valid ? currentRoute.originIata : "?",
                    currentRoute.valid ? currentRoute.destIata : "?");
    }

    uiShowFlight(currentFlight, currentRoute, false);
    return;
  }

  // Nothing in the window arc.
  if (!currentFlight.valid) {
    uiShowMessage("No traffic", "in view", dma_display->color565(80, 80, 80));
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
    uiShowFlight(currentFlight, currentRoute, true);
  }
}
