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
