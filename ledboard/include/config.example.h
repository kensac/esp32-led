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
#define WINDOW_HEADING_DEG  210.0f

// Half-width of the window's field of view. A plane is "visible" when its
// bearing is within +/- this many degrees of WINDOW_HEADING_DEG. 60 gives a
// 120-degree arc, about what you see through an ordinary window.
#define WINDOW_FOV_HALF_DEG  60.0f

// Search radius in nautical miles (airplanes.live allows up to 250).
// Raise it if the panel sits idle, lower it if it only ever shows distant
// specks you cannot pick out of the sky.
#define SEARCH_RADIUS_NM  40

// ----------------------------------------------------------------------------
// Visibility filtering
// ----------------------------------------------------------------------------
// Elevation angle limits, degrees above the horizon. Below MIN it is behind
// the skyline; above MAX it is too close to straight up to see from a window.
#define MIN_ELEVATION_DEG   3.0f
#define MAX_ELEVATION_DEG  55.0f

// Reject aircraft on the ground. Without these, a nearby airport's taxiing
// traffic wins every time.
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
#define POLL_INTERVAL_MS      6000UL   // airplanes.live allows 1 req/sec
#define STALE_AFTER_MS       45000UL   // dim the panel after this with no target
#define CLEAR_AFTER_MS      600000UL   // blank entirely after 10 min idle

#define BRIGHTNESS_ACTIVE  128
#define BRIGHTNESS_STALE    32

// Identify ourselves to the free APIs. A generic/absent User-Agent gets a 403
// from airplanes.live.
#define HTTP_USER_AGENT  "ledboard-flighttracker/1.0"
