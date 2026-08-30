#include "tracker.h"
#include "config.h"

#include <esp_task_wdt.h>
#include <esp_system.h>

// ----------------------------------------------------------------------------
// Self-heal.
//
// The board is on the apartment WiFi, which blocks client-to-client traffic,
// so nothing can reach IN to restart it -- not this Mac, not the homelab, not
// a phone. Every recovery path has to be something the board decides for
// itself. That is the whole reason this file exists: the failure mode being
// fixed is "the panel silently stops updating and has to be power-cycled by
// hand", and a remote reset button cannot fix it, because a board wedged badly
// enough to stop polling flights has also stopped polling for the button.
//
// Three independent guards, because they catch different things:
//
//   1. The task watchdog catches a genuine HANG -- loop() stops returning at
//      all (a TLS read that never times out, a library spin). Nothing in
//      software can recover from that except the hardware timer, so this one
//      is the floor.
//
//   2. The liveness rule catches the nastier case: loop() is running fine and
//      feeding the watchdog, but every poll fails. The watchdog is perfectly
//      happy here -- the task is alive, it is just useless. From the window
//      this looks identical to a hang, which is presumably why it kept
//      getting diagnosed as one.
//
//   3. The heap floor catches slow fragmentation. This part has no PSRAM,
//      the flight feed needs a contiguous ~110KB, and a TLS handshake wants
//      ~40KB more. Days of allocate/free churn can leave the heap with enough
//      total free but no block big enough, at which point every poll fails
//      forever. Restarting is the only defragmenter available.
//
// Guards 2 and 3 come back through esp_restart(), so the reason is recorded in
// RTC memory first -- see below.
// ----------------------------------------------------------------------------

// RTC_NOINIT_ATTR survives a software reset (the RTC domain keeps power), and
// is deliberately NOT zeroed at startup -- which is the point, and also why it
// needs a magic number: on a cold power-on it holds whatever was in the SRAM
// cells, so without the magic we would read garbage and report a fake reason.
//
// Without this, a board that restarted itself comes back looking exactly like
// one that was unplugged, and the log cannot tell you which guard fired or
// whether any fired at all.
RTC_NOINIT_ATTR static uint32_t rtcMagic;
RTC_NOINIT_ATTR static uint32_t rtcReason;
RTC_NOINIT_ATTR static uint32_t rtcRestartCount;

// What the loop task was doing when the lights went out. A task-watchdog
// reboot otherwise tells you only THAT loop() stopped, never where -- and the
// board is across the room with no cable in it, so there is no other way to
// find out. Written on entry to each blocking phase, read back on the next
// boot. Lives in RTC memory for the same reason as the reason code above: it
// has to survive the reset that destroys the evidence.
RTC_NOINIT_ATTR static char rtcPhase[24];

static const uint32_t RTC_MAGIC = 0x1EDB0A2D;

static unsigned long lastGoodPollMs = 0;
static int           lowHeapStreak  = 0;
static unsigned long lastHeapCheckMs = 0;
static bool          wdtArmed       = false;

static const char* selfReasonName(uint32_t r) {
  switch (r) {
    case HEALTH_RESTART_NO_POLLS: return "no successful poll";
    case HEALTH_RESTART_LOW_HEAP: return "heap exhausted";
    default:                      return "unknown";
  }
}

// esp_reset_reason() is the hardware's account of the LAST boot. It is the
// first thing worth knowing after an unexplained restart, because it separates
// causes that live in completely different places:
//
//   BROWNOUT  the 5V rail sagged. A 64x64 HUB75 panel at full white pulls
//             several amps, so this points at the PSU or the cable, NOT at
//             any code in this repo. Worth ruling out first.
//   TASK_WDT  guard 1 fired: something blocked loop() past the timeout.
//   PANIC     a crash. Look for the backtrace above this line.
//   SW        esp_restart(), i.e. one of our own guards, or the WiFi-failed
//             path in connectWiFi(). rtcReason says which.
//   POWERON   actually unplugged, or the reset button.
static const char* resetReasonName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_EXT:      return "external reset";
    case ESP_RST_SW:       return "software restart";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT:      return "other watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO:     return "sdio";
    case ESP_RST_DEEPSLEEP: return "deep sleep wake";
    default:               return "unknown";
  }
}

void healthBegin() {
  esp_reset_reason_t hw = esp_reset_reason();

  // Cold boot: the RTC block is garbage, so claim it rather than read it.
  if (rtcMagic != RTC_MAGIC) {
    rtcMagic        = RTC_MAGIC;
    rtcReason       = HEALTH_RESTART_NONE;
    rtcRestartCount = 0;
    rtcPhase[0]     = 0;
  }
  rtcPhase[sizeof(rtcPhase) - 1] = 0;   // never trust RTC bytes to be terminated

  if (rtcReason != HEALTH_RESTART_NONE) {
    logf("[health] boot: %s, self-restart #%u (%s)\n",
         resetReasonName(hw), rtcRestartCount, selfReasonName(rtcReason));
    // Consume it, so the NEXT boot does not re-report this same restart.
    rtcReason = HEALTH_RESTART_NONE;
  } else {
    logf("[health] boot: %s\n", resetReasonName(hw));
  }

  // The line that turns "it hung" into something actionable.
  if ((hw == ESP_RST_TASK_WDT || hw == ESP_RST_INT_WDT || hw == ESP_RST_PANIC) &&
      rtcPhase[0]) {
    logf("[health] hung during: %s\n", rtcPhase);
  }
  rtcPhase[0] = 0;

  // panic=true is the whole point: without it the watchdog only prints a
  // backtrace and leaves the board hung, which is the state we are trying to
  // get out of.
  //
  // The timeout has to clear the worst-case blocking loop pass, not the
  // typical one. A single pass can do a settings poll, a flight poll and a
  // route lookup back to back, each with an 8s HTTP timeout on top of a TLS
  // handshake -- comfortably 30s of legitimate work. Anything under that
  // reboots a healthy board on a slow day, which would be a self-inflicted
  // version of the exact bug being fixed.
  if (esp_task_wdt_init(WATCHDOG_TIMEOUT_S, true) == ESP_OK &&
      esp_task_wdt_add(NULL) == ESP_OK) {
    wdtArmed = true;
    logf("[health] task watchdog armed at %ds\n", WATCHDOG_TIMEOUT_S);
  } else {
    // Not fatal. The liveness rule and heap floor still work, and they cover
    // the failure that actually gets reported from the window.
    Serial.println("[health] task watchdog unavailable");
  }

  // Start the liveness clock at boot, not at the first success. A board that
  // comes up and never manages a single poll is exactly as broken as one that
  // stopped after a week, and it is the case a "time since last success"
  // counter would otherwise never fire on.
  lastGoodPollMs = millis();
}

void healthPhase(const char* phase) {
  strlcpy(rtcPhase, phase ? phase : "", sizeof(rtcPhase));
}

void healthPollSucceeded() {
  lastGoodPollMs = millis();
}

const char* healthRestartReasonName(int reason) {
  return selfReasonName((uint32_t)reason);
}

void healthRestart(int reason) {
  rtcMagic  = RTC_MAGIC;
  rtcReason = (uint32_t)reason;
  rtcRestartCount++;

  logf("[health] restarting: %s (self-restart #%u)\n",
       selfReasonName((uint32_t)reason), rtcRestartCount);
  Serial.flush();   // the reason is the whole value of this path; don't lose it

  // Give a log shipper a moment to push the line above before the radio dies
  // with it. Best-effort by design: this must never be the thing that stops a
  // restart from happening.
  logsFlushBlocking(HEALTH_RESTART_FLUSH_MS);

  esp_restart();
}

void healthTick() {
  if (wdtArmed) esp_task_wdt_reset();

  unsigned long now = millis();

  // Unsigned subtraction, so this stays correct across the millis() wrap at
  // ~49.7 days -- which this board is expected to reach.
  if (now - lastGoodPollMs > POLL_LIVENESS_TIMEOUT_MS) {
    healthRestart(HEALTH_RESTART_NO_POLLS);
  }

  // Sample on a wall-clock interval, NOT every loop pass. healthTick() runs
  // every pass and the idle path only delays 20ms, so a bare consecutive-sample
  // streak would span a fifth of a second -- short enough that one TLS
  // handshake's transient allocation could satisfy it and reboot a completely
  // healthy board. Rate-limiting first is what makes LOW_HEAP_STREAK mean
  // "sustained for ten seconds" rather than "briefly, once".
  if (now - lastHeapCheckMs < HEAP_CHECK_INTERVAL_MS) return;
  lastHeapCheckMs = now;

  // Both numbers matter and they fail differently. Total free running out is
  // ordinary exhaustion; the largest contiguous block running out while plenty
  // is still free is fragmentation, which is the one that quietly kills the
  // flight poll -- it needs a big contiguous allocation and there is no PSRAM
  // to fall back on.
  if (ESP.getFreeHeap() < MIN_FREE_HEAP_BYTES ||
      ESP.getMaxAllocHeap() < MIN_LARGEST_BLOCK_BYTES) {
    if (++lowHeapStreak >= LOW_HEAP_STREAK) {
      logf("[health] heap %u free, largest block %u\n",
                    ESP.getFreeHeap(), ESP.getMaxAllocHeap());
      healthRestart(HEALTH_RESTART_LOW_HEAP);
    }
  } else {
    lowHeapStreak = 0;
  }
}
