#pragma once
//
// Copy this file to include/config.h and fill in your own values.
// config.h is gitignored because it holds your WiFi password and home location.
//
//     cp include/config.example.h include/config.h
//

// ----------------------------------------------------------------------------
// WiFi
// ----------------------------------------------------------------------------
#define WIFI_SSID      "your-ssid"
#define WIFI_PASSWORD  "your-password"

// ----------------------------------------------------------------------------
// Observer location + window geometry
// ----------------------------------------------------------------------------
// Where the board is sitting.
#define OBS_LAT   40.7128
#define OBS_LON  -74.0060

// Compass heading the window faces, degrees true. 0=N, 90=E, 180=S, 270=W.
// This and the geometry below are only the STARTING values -- they can be
// changed at runtime from the homelab (see docs/remote-state.md), which is the
// practical way to tune them without a reflash per guess.
#define WINDOW_HEADING_DEG  210.0f

// Eye height above sea level, feet. 6th floor in Hoboken: roughly 15ft of
// ground elevation plus five storeys at ~11ft. Aircraft altitudes from the
// feed are MSL, so this is subtracted before working out the elevation angle.
// The correction itself is small (well under a degree for airliners) - what
// being up here really buys is a clear horizon, which is why the minimum
// elevation below is set lower than it would be at street level.
#define OBSERVER_ALT_FT  70

// Half-width of the window's field of view. A plane is "visible" when its
// bearing is within +/- this many degrees of WINDOW_HEADING_DEG. 60 gives a
// 120-degree arc, about what you see through an ordinary window.
#define WINDOW_FOV_HALF_DEG  60.0f

// Search radius in nautical miles.
// 40nm is tuned for this location: a tighter radius leaves the panel idle
// because only a couple of aircraft sit inside the window arc at any moment.
#define SEARCH_RADIUS_NM  40

// ----------------------------------------------------------------------------
// Visibility filtering
// ----------------------------------------------------------------------------
// Elevation angle limits, degrees above the horizon.
//
// Being on the 6th floor does NOT clear the horizon here: the building
// opposite is also six storeys, so it sets the floor rather than the street
// does. Its roofline sits roughly 8ft above eye level (a 6-storey roof at
// ~66ft against an eye height of ~60ft) across a Hoboken street of about
// 60ft, which hides everything below atan(8/60) ~ 7.6 degrees.
//
// Both numbers are estimates. To calibrate: when the panel shows an aircraft
// you cannot actually find above the opposite roofline, raise this; if planes
// clear the roofline before the panel picks them up, lower it.
#define MIN_ELEVATION_DEG   7.5f

// Upper limit: how far up you can see before the wall or overhang above the
// window cuts the view off. Lower this if you have a deep window reveal.
#define MAX_ELEVATION_DEG  55.0f

// Reject aircraft that are on the ground. Newark is ~5nm away, so without
// these the nearest "aircraft" is usually one taxiing at EWR.
#define MIN_ALTITUDE_FT     500
#define MIN_GROUNDSPEED_KT   40

// Vertical speed, ft/min, past which an aircraft counts as climbing (departing)
// or descending (arriving) rather than in level cruise.
#define VERT_RATE_THRESHOLD_FPM  300

// A new candidate must be this much closer (slant range) than the one already
// on screen before we switch, so two similar aircraft don't flip back and forth.
#define SWITCH_HYSTERESIS  0.85f

// ----------------------------------------------------------------------------
// Timing
// ----------------------------------------------------------------------------
#define POLL_INTERVAL_MS      6000UL   // the feeds ask for <= 1 req/sec
#define STALE_AFTER_MS       45000UL   // dim the panel after this with no target
#define CLEAR_AFTER_MS      600000UL   // blank entirely after 10 min idle

// Radar aircraft symbol: 0 = chevron pointing along the track, 1 = single
// pixel. Chevrons show heading but merge into a blob when the sky is busy;
// dots stay readable. Switchable at runtime from the homelab.
#define RADAR_GLYPH_DEFAULT  0

#define BRIGHTNESS_ACTIVE  128
#define BRIGHTNESS_STALE    32

// ----------------------------------------------------------------------------
// Remote view control (homelab)
// ----------------------------------------------------------------------------
// Which page to show, read from the existing PocketBase on the homelab.
// PocketBase's traefik router has no authentik middleware, so the board can
// talk to its API directly - an ESP32 cannot do an OAuth redirect.
//
// The collection needs a public read rule; see docs/remote-state.md.
// Set to "" to disable remote control entirely.
#define REMOTE_STATE_URL \
  "https://pocketbase.example.com/api/collections/ledboard_state/records?perPage=1"

// How often to ask. This is a full TLS handshake to a public host, not a cheap
// LAN request, so it is deliberately not sub-second. Five seconds keeps a web
// UI feeling responsive without doubling the board's TLS churn.
#define REMOTE_STATE_POLL_MS  5000UL

// ----------------------------------------------------------------------------
// Touch button (view cycling)
// ----------------------------------------------------------------------------
// ESP32 Trinity: HUB75 occupies most touch-capable GPIOs. The breakout leaves
// T9 (GPIO32) and T8 (GPIO33). T9 is only free because displaySetup() moves
// the E address line to GPIO18 - the matrix library defaults E to 32.
#define TOUCH_PIN  T9

// A press pulls the reading below this fraction of the idle baseline. Lower
// the number to make the pad less sensitive.
#define TOUCH_THRESHOLD_PCT   70
#define TOUCH_DEBOUNCE_MS    400

// Baselines below this mean nothing is attached to the pin (a floating touch
// input reads near zero and would look permanently pressed), so touch stays
// disabled and the board just runs the detail view.
#define TOUCH_MIN_BASELINE    20

// Identify ourselves to the free APIs. Some of them 403 a generic or absent
// User-Agent.
#define HTTP_USER_AGENT  "ledboard-flighttracker/1.0"

// ----------------------------------------------------------------------------
// Aircraft feed
// ----------------------------------------------------------------------------
// Base URL of the readsb-style point query; "/{lat}/{lon}/{radius}" is appended.
// The feed must return an "ac" array whose entries carry "dst" and "dir"
// precomputed relative to the query point -- the firmware does not do the
// great-circle maths itself.
//
// api.airplanes.live was the original source and now 403s every request with
// "please contact us", so it needs an arrangement rather than a User-Agent
// tweak. api.adsb.lol serves the identical schema with no key. Both are
// community feeds; if this one closes too, opendata.adsb.fi is the next
// candidate (its path is /api/v2/point).
#define FLIGHT_API_BASE  "https://api.adsb.lol/v2/point"

// ----------------------------------------------------------------------------
// Self-heal (health.cpp)
// ----------------------------------------------------------------------------
// Nothing can reach the board: the apartment WiFi blocks client-to-client
// traffic, so every recovery has to be the board's own decision. These are the
// thresholds for that. See the comment block at the top of health.cpp for why
// there are three separate guards rather than one.

// Task watchdog, seconds. Must clear the WORST-case loop pass, not the typical
// one: a single pass can do a settings poll, a flight poll and a route lookup
// back to back, each with an 8s HTTP timeout on top of a TLS handshake. Set
// this too low and the board reboots itself on a slow day, which is the same
// symptom it is meant to cure.
#define WATCHDOG_TIMEOUT_S  60

// Restart if no flight poll has SUCCEEDED in this long. This is the guard that
// catches the real-world failure: loop() still running and feeding the
// watchdog, but every poll failing, which from the window looks exactly like a
// hang. An empty sky counts as success -- it is a valid answer from a working
// feed. 10 minutes is well past the 5-failure WiFi bounce already in loop().
#define POLL_LIVENESS_TIMEOUT_MS  600000UL

// Heap floor. No PSRAM here, so total-free is not the whole story and the
// largest contiguous block is checked too: days of churn can leave plenty free
// but nothing big enough for a TLS handshake, and a restart is the only
// defragmenter available.
//
// MEASURED, not guessed. During a busy poll (86KB feed, ~110 aircraft) the
// board legitimately runs down to ~92KB free and a largest block of ~45KB.
// An earlier draft of this file used 60000 for the block floor, which sits
// ABOVE that normal working low -- it would have restarted a perfectly healthy
// board every busy evening, manufacturing the exact fault it exists to catch.
// These are set below the observed working range, so they mean "something is
// actually wrong", not "the board is busy".
#define MIN_FREE_HEAP_BYTES      30000
#define MIN_LARGEST_BLOCK_BYTES  25000

// Consecutive low readings before restarting, and how often to take one.
// The interval is load-bearing, not a tuning knob: healthTick() runs every loop
// pass and the idle path only delays 20ms, so without it a "streak" of 10 would
// span a fifth of a second and one TLS handshake's transient allocation could
// trip it. At 1s apart, 10 means "low for ten seconds".
#define HEAP_CHECK_INTERVAL_MS  1000UL
#define LOW_HEAP_STREAK  10

// How long to let the log shipper push the reason line before the radio dies
// with it. Best-effort -- it must never prevent the restart.
#define HEALTH_RESTART_FLUSH_MS  2000UL

// ----------------------------------------------------------------------------
// Log shipping (net_logs.cpp)
// ----------------------------------------------------------------------------
// The board batches its log and pushes it to the homelab's Loki so the panel
// can be debugged from Grafana instead of from a USB cable. Push, not scrape:
// Prometheus and Loki both live on the tailnet and neither can reach in here.
//
// Set to "" to disable shipping entirely; the board then just logs to serial.
#define LOG_PUSH_URL  "https://ingest.kanishksachdev.com/loki/api/v1/push"

// Sent verbatim as the Authorization header. A microcontroller cannot complete
// an OAuth redirect -- the same constraint that put the remote settings on
// PocketBase -- so this has to be a static credential. Taking the whole header
// value rather than a user/password pair means switching between "Basic <b64>"
// and "Bearer <token>" is a config edit, not a firmware change.
//
// base64("ledboard-trinity:<secret>"). The username is the DEVICE id and gets
// one htpasswd entry of its own on the homelab side, so a credential can be
// revoked for this board alone; the secret lives in Infisical
// (HETZNER_LOKI_INGEST_USERS) and is per-device, never shared.
//
// Note the ingest router matches Path(), not PathPrefix() -- exactly
// /loki/api/v1/push and nothing else, so this credential cannot read anything
// back out of Loki even if it leaks.
#define LOG_PUSH_AUTH  "Basic REPLACE_ME"

// Loki stream labels. Keep these low-cardinality: a label per device is right,
// a label per flight would blow up the index.
#define LOG_PUSH_JOB   "ledboard"
#define LOG_PUSH_HOST  "trinity"

// One TLS handshake per push, so this is deliberately not chatty. Logs are for
// after-the-fact diagnosis, not live tailing.
#define LOG_PUSH_INTERVAL_MS  30000UL

// Ring buffer. Overflow drops the OLDEST lines and records how many, because
// the newest lines are the ones next to whatever just went wrong. ~6KB of RAM.
#define LOG_RING_LINES      48
#define LOG_LINE_MAX        128

// Loki rejects samples whose timestamps are implausible (reject_old_samples),
// and millis() is not a wall clock, so the board needs real time before it can
// push anything. Until NTP lands, lines are buffered, not sent.
#define NTP_SERVER    "pool.ntp.org"
#define NTP_TIMEOUT_MS  10000UL

// ----------------------------------------------------------------------------
// Over-the-air updates (ota.cpp)
// ----------------------------------------------------------------------------
// PULL-based, and it has to be: LAN OTA (ArduinoOTA, espota) needs to reach the
// board, and client isolation means nothing can. So the board polls a manifest
// on a public host and updates itself.
//
// GitHub Releases is that host -- github.com/kensac/esp32-led is public, so it
// costs nothing and needs no homelab involvement. min_spiffs.csv keeps both
// 1.875MB OTA slots alive (firmware is ~1.29MB), so a failed update rolls back
// to the running image rather than bricking the panel.
//
// Set to "" to disable.
#define OTA_MANIFEST_URL \
  "https://github.com/kensac/esp32-led/releases/latest/download/firmware.json"

// Bumped by hand, compared against the manifest's "version". Integer rather
// than semver because the only question being asked is "is the published build
// newer than this one".
#define FIRMWARE_VERSION  1

// Hourly. There is no urgency to an update and each check is a TLS handshake.
#define OTA_CHECK_INTERVAL_MS  3600000UL
