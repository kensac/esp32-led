#include "tracker.h"
#include "config.h"

// ----------------------------------------------------------------------------
// Capacitive touch on one of the ESP32 Trinity's broken-out pins.
//
// The Trinity's HUB75 wiring takes 25/26/27, 14/12/13, 23/19/5/17/18 and
// 4/15/16, which covers most of the touch-capable GPIOs. What is left on the
// breakout is GPIO32 (T9) and GPIO33 (T8). GPIO32 is only free because
// displaySetup() moves the E address line to 18; the library would otherwise
// default to 32.
//
// Touch readings fall when a pad is touched. The panel's I2S DMA is
// electrically noisy, so the baseline is measured with the display already
// running, samples are median-filtered, and the baseline drifts slowly to
// track temperature and humidity.
// ----------------------------------------------------------------------------

static uint16_t baseline    = 0;
static bool     enabled     = false;
static bool     wasDown     = false;
static unsigned long lastEventMs = 0;

static uint16_t readFiltered() {
  // Median of five: a single DMA-induced spike should not register as a press.
  uint16_t s[5];
  for (int i = 0; i < 5; i++) {
    s[i] = touchRead(TOUCH_PIN);
    delayMicroseconds(200);
  }
  for (int i = 1; i < 5; i++) {
    uint16_t v = s[i];
    int j = i - 1;
    while (j >= 0 && s[j] > v) { s[j + 1] = s[j]; j--; }
    s[j + 1] = v;
  }
  return s[2];
}

void touchBegin() {
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) sum += readFiltered();
  baseline = sum / 16;

  // A floating pin reads near zero and would look permanently pressed. Treat
  // an implausible baseline as "no pad attached" and stay disabled.
  enabled = baseline > TOUCH_MIN_BASELINE;

  Serial.printf("[touch] pin %d baseline %u -> %s\n",
                TOUCH_PIN, baseline,
                enabled ? "enabled" : "disabled (no pad detected)");
  if (enabled) {
    Serial.printf("[touch] press threshold %u\n",
                  (unsigned)(baseline * TOUCH_THRESHOLD_PCT / 100));
  }
}

void touchDebugDump(unsigned long durationMs) {
  Serial.printf("[touch] dumping raw reads on T9/GPIO32 and T8/GPIO33 for %lums\n",
                durationMs);
  Serial.println("[touch] touch the pad now - if neither number moves, the pad "
                 "is not connected to that pin");
  unsigned long end = millis() + durationMs;
  uint16_t lo32 = 0xFFFF, lo33 = 0xFFFF, hi32 = 0, hi33 = 0;
  while (millis() < end) {
    uint16_t v32 = touchRead(T9);
    uint16_t v33 = touchRead(T8);
    if (v32 < lo32) lo32 = v32;
    if (v32 > hi32) hi32 = v32;
    if (v33 < lo33) lo33 = v33;
    if (v33 > hi33) hi33 = v33;
    Serial.printf("[touch] T9/32=%-5u T8/33=%-5u\n", v32, v33);
    delay(150);
  }
  Serial.printf("[touch] range over sample: T9/32 %u..%u (spread %u), "
                "T8/33 %u..%u (spread %u)\n",
                lo32, hi32, hi32 - lo32, lo33, hi33, hi33 - lo33);
  Serial.println("[touch] a working pad shows a spread of tens of counts; "
                 "a few counts of jitter means nothing is attached");
}

bool touchPressed() {
  if (!enabled) return false;

  uint16_t v = readFiltered();
  uint16_t threshold = baseline * TOUCH_THRESHOLD_PCT / 100;
  bool down = v < threshold;

  unsigned long now = millis();
  bool edge = false;

  if (down && !wasDown && now - lastEventMs > TOUCH_DEBOUNCE_MS) {
    edge = true;
    lastEventMs = now;
    Serial.printf("[touch] press (%u < %u)\n", v, threshold);
  }
  wasDown = down;

  // Drift the baseline only while released, so a held finger never becomes
  // the new "untouched" reference.
  if (!down) baseline = (uint16_t)((baseline * 63 + v) / 64);

  return edge;
}
