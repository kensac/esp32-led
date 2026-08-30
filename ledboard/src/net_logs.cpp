#include "tracker.h"
#include "config.h"

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <time.h>
#include <stdarg.h>

// ----------------------------------------------------------------------------
// Log shipping to the homelab's Loki.
//
// PUSH, not scrape. Prometheus and Loki are both bound to the tailnet, and the
// board is on the apartment WiFi behind client isolation, so nothing can reach
// in to collect anything. Every observability path for this device has to be
// outbound, which is the same constraint that put the remote settings on a
// polled PocketBase document.
//
// The point of this file is that serial only exists when someone is standing
// at the board with a USB cable. The failure worth diagnosing -- the panel
// going quiet after days of uptime -- never happens while that cable is
// plugged in.
//
// Design notes:
//
//   * Batched, not per-line. Each push is a full TLS handshake to a public
//     host; a handshake per log line would cost more than the tracking does.
//     30s of latency is irrelevant for after-the-fact diagnosis.
//
//   * Bounded ring buffer, oldest dropped. When the buffer overflows the NEW
//     lines are the ones worth keeping -- they are the ones next to whatever
//     just went wrong. The count of dropped lines is shipped too, so a gap is
//     visible as a gap rather than silently closing up.
//
//   * Failure is non-destructive and silent-ish. An unreachable log host must
//     never affect the display: the flight tracker is the product, this is
//     instrumentation. Failures are reported to serial only, once per state
//     change, and never through logf() -- that would append a line describing
//     the failure to push lines, which is a feedback loop.
// ----------------------------------------------------------------------------

struct LogLine {
  uint64_t timeNs;
  char     text[LOG_LINE_MAX];
};

static LogLine ring[LOG_RING_LINES];
static int      ringHead   = 0;   // next slot to write
static int      ringCount  = 0;   // valid entries
static uint32_t droppedTotal = 0; // lines lost to overflow, ever

static unsigned long lastPushMs = 0;
static bool          timeReady  = false;
static bool          lastPushOk = true;
static bool          shipping   = false;

// Wall-clock nanoseconds, which is what Loki indexes on. Returns 0 until NTP
// has landed -- callers treat that as "not shippable yet".
static uint64_t nowNs() {
  if (!timeReady) return 0;
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  if (tv.tv_sec < 1700000000L) return 0;   // clock still obviously unset
  return (uint64_t)tv.tv_sec * 1000000000ULL + (uint64_t)tv.tv_usec * 1000ULL;
}

// The clock starts at the epoch and NTP fills it in asynchronously, so
// "is it set yet" is a plausibility check, not a status flag the SDK exposes.
static bool clockLooksSet() {
  time_t t = time(nullptr);
  return t > 1700000000L;   // some time after Nov 2023
}

void logsBegin() {
  shipping = (strlen(LOG_PUSH_URL) > 0);

  // Kick NTP off regardless of whether shipping is on: a real clock is cheap
  // and useful on its own. UTC deliberately, with no timezone -- Loki wants
  // absolute time and Grafana renders it in the viewer's zone.
  configTime(0, 0, NTP_SERVER);

  if (!shipping) {
    Serial.println("[logs] shipping disabled (no LOG_PUSH_URL)");
    return;
  }
  Serial.printf("[logs] shipping to %s as {job=\"%s\", host=\"%s\"}\n",
                LOG_PUSH_URL, LOG_PUSH_JOB, LOG_PUSH_HOST);
}

void logf(const char* fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return;

  // Serial always gets the line, in full, whether or not shipping is on or
  // the clock is set. USB debugging must not depend on any of this working.
  Serial.print(buf);

  if (!shipping) return;

  // Strip the trailing newline: Loki lines are records, not a byte stream,
  // and a stray \n renders as a blank second line in Grafana.
  size_t len = strlen(buf);
  while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = 0;
  if (len == 0) return;

  if (ringCount == LOG_RING_LINES) {
    // Full: overwrite the oldest. ringHead already points at it.
    droppedTotal++;
  } else {
    ringCount++;
  }

  LogLine& slot = ring[ringHead];
  ringHead = (ringHead + 1) % LOG_RING_LINES;

  // Timestamp at capture, not at push, so a 30s batch does not collapse into
  // one instant and lose the ordering that makes a log readable.
  slot.timeNs = nowNs();
  strlcpy(slot.text, buf, sizeof(slot.text));
}

// Build and send one batch. Returns true if Loki accepted it (204).
static bool pushBatch() {
  if (ringCount == 0) return true;
  if (WiFi.status() != WL_CONNECTED) return false;
  if (!timeReady) return false;

  // Oldest entry: head is the next write slot, so walk back by the count.
  int start = (ringHead - ringCount + LOG_RING_LINES) % LOG_RING_LINES;

  JsonDocument doc;
  JsonObject stream = doc["streams"].add<JsonObject>();
  JsonObject labels = stream["stream"].to<JsonObject>();
  labels["job"]     = LOG_PUSH_JOB;
  labels["host"]    = LOG_PUSH_HOST;
  JsonArray values  = stream["values"].to<JsonArray>();

  char tsBuf[24];
  int  sent = 0;
  for (int i = 0; i < ringCount; i++) {
    const LogLine& l = ring[(start + i) % LOG_RING_LINES];
    // Lines captured before NTP landed have no usable timestamp. Loki would
    // reject the whole batch over one of them (reject_old_samples), so they
    // are dropped rather than back-dated to a time they did not happen at.
    if (l.timeNs == 0) continue;
    snprintf(tsBuf, sizeof(tsBuf), "%llu", (unsigned long long)l.timeNs);
    JsonArray pair = values.add<JsonArray>();
    pair.add(tsBuf);
    pair.add(l.text);
    sent++;
  }
  if (sent == 0) {
    ringCount = 0;   // nothing shippable in there; don't keep re-scanning it
    return true;
  }

  String body;
  serializeJson(doc, body);

  bool secure = strncmp(LOG_PUSH_URL, "https:", 6) == 0;
  WiFiClientSecure tls;
  WiFiClient plain;
  if (secure) {
    // No cert pinning. The payload is this board's own log lines, the
    // credential is scoped to writing them, and pinning a cert on a device
    // that cannot be reached for maintenance is a way to brick the feature
    // at the next renewal.
    tls.setInsecure();
    tls.setTimeout(8000);
  }
  WiFiClient& client = secure ? (WiFiClient&)tls : plain;

  HTTPClient http;
  http.setTimeout(8000);
  http.setConnectTimeout(8000);
  http.setUserAgent(HTTP_USER_AGENT);
  http.setReuse(false);
  if (!http.begin(client, LOG_PUSH_URL)) return false;

  http.addHeader("Content-Type", "application/json");
  // Verbatim, so switching between "Basic <b64>" and "Bearer <token>" is a
  // config edit rather than a firmware change. A microcontroller cannot do an
  // OAuth redirect, so whatever the homelab settles on has to reduce to a
  // static header like this one.
  if (strlen(LOG_PUSH_AUTH) > 0) http.addHeader("Authorization", LOG_PUSH_AUTH);

  healthPhase("log-push");
  int code = http.POST(body);
  healthPhase("idle");
  http.end();

  // Loki answers 204 on success. 200 is accepted too rather than treated as a
  // failure, since a proxy in front may normalise it.
  bool ok = (code == 204 || code == 200);

  if (ok) {
    ringCount = 0;
    if (!lastPushOk) {
      Serial.println("[logs] push endpoint reachable again");
      lastPushOk = true;
    }
    if (droppedTotal) {
      // Reported to serial only, then folded into the next batch as a real
      // log line so the gap is visible in Grafana as well.
      Serial.printf("[logs] %u lines dropped to overflow\n", droppedTotal);
      logf("[logs] %u lines dropped to overflow\n", droppedTotal);
      droppedTotal = 0;
    }
  } else if (lastPushOk) {
    // Serial only. Routing this through logf() would append a line about the
    // failure to the buffer of lines that failed to send.
    Serial.printf("[logs] push -> %d (buffering)\n", code);
    lastPushOk = false;
  }
  return ok;
}

void logsTick() {
  if (!shipping) return;

  // NTP arrives whenever it arrives; notice the transition once rather than
  // checking a clock plausibility heuristic on every line.
  if (!timeReady && clockLooksSet()) {
    timeReady = true;
    Serial.println("[logs] clock set, shipping enabled");
  }

  unsigned long now = millis();
  if (now - lastPushMs < LOG_PUSH_INTERVAL_MS) return;
  lastPushMs = now;
  pushBatch();
}

void logsFlushBlocking(unsigned long budgetMs) {
  if (!shipping || !timeReady) return;
  unsigned long start = millis();
  // One attempt, bounded by the HTTP timeouts above. Retrying here would risk
  // outliving the budget, and this only ever runs on the way to a restart.
  pushBatch();
  (void)start;
  (void)budgetMs;
}
