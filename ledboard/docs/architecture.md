# esp32-led — window-facing flight tracker

A 64×64 HUB75 LED panel on a desk in Hoboken, NJ, pointed at a window. It shows
the aircraft you can actually see out of that window: airline logo, flight
number, route, altitude, speed, and a compass telling you where to look.

It used to play a GIF. That firmware is kept at
`ledboard/examples/gif_display/` (outside `src/`, so it is not compiled).

## Repo layout

```
esp32-led/
└── ledboard/                     the PlatformIO project
    ├── platformio.ini
    ├── include/
    │   ├── config.h              GITIGNORED — WiFi password + home coordinates
    │   ├── config.example.h      committed template; keep in sync
    │   ├── tracker.h             all shared types and declarations
    │   └── logos_generated.h     GENERATED — 124 airline logos, ~300KB
    ├── src/
    │   ├── main.cpp              loop, view state, WiFi, remote poll
    │   ├── net_flights.cpp       Settings, HTTP+JSON, pollFlights, route cache
    │   ├── remote.cpp            reads settings from PocketBase
    │   ├── ui.cpp                the three views
    │   ├── airlines.cpp          logo lookup + brand-colour fallback
    │   └── touch.cpp             capacitive touch (currently non-functional)
    ├── tools/
    │   ├── fetch_logos.py        downloads logos by IATA code
    │   ├── make_logos.py         PNG → RGB565 C header
    │   ├── preview_views.py      renders views on the host, pixel-accurate
    │   └── logos/                GITIGNORED source PNGs
    ├── docs/
    │   ├── architecture.md      this file
    │   └── remote-state.md      PocketBase schema + field semantics
    └── examples/gif_display/     previous firmware, not compiled
```

## Hardware

**ESP32 Trinity** (Brian Lough) — a plain ESP32-WROOM-32, 4MB flash, **no
PSRAM**. Driving one 64×64 HUB75 panel.

The board profile is `esp32dev`. It was `wemos_d1_mini32` early on; that built
and ran fine but actively misled about which pins were free, which matters
because the pin map is the whole basis of the touch work.

HUB75 occupies: `25 26 27` (R1 G1 B1), `14 12 13` (R2 G2 B2),
`23 19 5 17 18` (A–E), `4` (LAT), `15` (OE), `16` (CLK).

Broken out and free: `21 22` (I2C), **`32` (T9)**, **`33` (T8)**, `2` (onboard
LED), `34 35` (input only).

> `displaySetup()` sets `mxconfig.gpio.e = 18`. The matrix library defaults E to
> **32**, so that override is the only reason GPIO32 is free for touch. Do not
> "clean it up".

`platformio.ini` carries two non-obvious settings:

- `board_build.partitions = min_spiffs.csv` — 1.9MB app instead of the stock
  1.31MB, which the logo tables were filling. Chosen over `huge_app.csv`
  because it keeps the second OTA slot alive.
- `-DARDUINO_LOOP_STACK_SIZE=16384` — the Arduino loop task gets 8KB by
  default and an mbedTLS handshake needs most of that. See the crash note
  below: this was **not** the cause of the panic it was added for, but doing
  HTTPS from `loop()` is tight regardless, so it stays.

## Data sources, and why

All free, no API keys.

| Source | Used for | Notes |
|---|---|---|
| `api.airplanes.live/v2/point/{lat}/{lon}/{radius}` | live aircraft | returns `dst` (distance) and `dir` (bearing) **already computed from your point**. 35KB/~36 aircraft quiet, 109KB/~117 busy. 1 req/sec limit. |
| `api.adsbdb.com/v0/callsign/{cs}` | airline + origin/destination | ADS-B does not broadcast route. 404 = unknown callsign, which is normal. |
| `pics.avs.io/{w}/{h}/{IATA}.png` | airline logos | build-time only, via `tools/fetch_logos.py`. |

**FlightAware AeroAPI was evaluated and rejected.** Geographic search
(`/flights/search`) is **$0.05 per query** against a $5/month free tier — about
3 queries per day, which cannot drive a live display. Adafruit's guide for this
same project concedes the point and tells you to poll 3× daily. Cheap endpoints
like `/flights/{ident}` are $0.005, but the *search* is the part you can't
afford and the part you need. Don't reintroduce it without re-reading this.

An AeroAPI key was pasted into an early chat session. **It should be rotated**;
nothing in the firmware uses it.

## The visibility model

This is the core domain logic and the least obvious part of the codebase.
"Nearest aircraft" is the wrong question — the nearest one is often *behind
you*, or directly overhead where a window cannot see.

An aircraft is `inWindow` when all of these hold:

1. Airborne — `alt_baro` numeric (not the string `"ground"`), ≥ `MIN_ALTITUDE_FT`,
   **and** groundspeed ≥ `MIN_GROUNDSPEED_KT`. Newark is ~5nm away; without the
   speed filter the "nearest aircraft" is reliably one taxiing at EWR.
2. Bearing within `fovHalfDeg` of `headingDeg` (the window's arc).
3. Elevation angle between `minElevDeg` and `maxElevDeg`.

Ranking is by **slant range** — `√(ground² + height²)` — not ground distance. A
plane 1nm away at 35,000ft sits ~80° overhead and is invisible from a window.

`minElevDeg` is doing the most work. Being on the 6th floor does *not* clear the
horizon here: the building opposite is also six storeys, so its roofline sets
the floor at roughly 7.5°, not the street. Observer altitude (`OBSERVER_ALT_FT`)
is subtracted from aircraft MSL altitude before the elevation angle; that
correction is genuinely tiny for airliners (well under a degree) and is kept
because it is correct, not because it matters.

`SWITCH_HYSTERESIS` (0.85) stops the detail view flapping between two similar
aircraft on alternate polls.

**`pollFlights` keeps every bearing** and tags each aircraft `inWindow`, so one
poll feeds all three views. `insertSorted` evicts the farthest **out-of-window**
entry when full, never simply the farthest — visible aircraft are frequently not
the nearest, and plain distance eviction silently dropped the very aircraft the
list and detail views exist to show. The radar draws everything; the detail and list
views filter on the tag. `selectFlight` only ever returns an `inWindow`
aircraft — that is what keeps a plane behind you off the detail view.

## The three views

Selected remotely via `view`, by touch (broken — see Open items), or by sending
`n` over serial.

- **detail** — airline logo band, flight number + airframe type, route,
  altitude with a climb/descent arrow, speed, distance + elevation, and a
  compass whose needle points where to look (up = straight out the window).
- **list** — a `CODE / FL / NM` table in the 3×5 TomThumb font, 9 rows.
  Columns use explicit x positions with numbers right-aligned to their own
  edge. FL is coloured by vertical rate.
- **radar** — full 360°, observer centred, up = window heading. The window arc
  is drawn brighter than the rest of the grid. Aircraft are chevrons oriented
  along their track, or single dots (`radar_style`).

Layout constants live at the top of `ui.cpp`. The panel is 64px wide: the
default GFX font is 6×8 (10 chars) and TomThumb is 3×5 on a 4px advance
(16 chars). Everything is tight; check collisions before adding a field.

## Remote control

Settings are read from the **existing PocketBase** on hetzner, not a new
service — chosen because its traefik router carries no `authentik@file`
middleware, so it answers with its own API directly. An ESP32 cannot complete
an OAuth redirect.

Full schema and field semantics: **`remote-state.md`**, alongside this file.

Fields: `view`, `brightness` (0 = off but keep polling), `heading`, `fov`,
`min_elev`, `max_elev`, `radius_nm`, `radar_style`.

Every field is optional and every failure path is non-destructive — an
unreachable host, 403, 404, malformed JSON or an unrecognised value all leave
the board running on what it already had, logging once per state change rather
than per poll.

> **Status: the collection does not exist yet.** Creating it needs PocketBase
> superuser credentials, and per the homelab repo's own guidance production
> changes go through the user. The board currently gets a 404 and
> runs on `config.h` defaults. **The parse path has never seen a 200 response.**

## Build, flash, monitor

PlatformIO is not on `PATH`; it lives at `~/.platformio/penv/bin/pio`.

```bash
cd ledboard
~/.platformio/penv/bin/pio run                      # build
~/.platformio/penv/bin/pio run --target upload      # flash (auto-detects port)
```

**Do not hardcode the serial port.** It re-enumerates between sessions
(`/dev/cu.usbserial-210` → `-10` mid-session once). Let PlatformIO find it.

`pio device monitor` needs a TTY and fails in this harness. Read the port
directly instead:

```bash
~/.platformio/penv/bin/python - <<'EOF'
import serial, time, glob
port = sorted(glob.glob('/dev/cu.usbserial-*'))[0]
s = serial.Serial(port, 115200, timeout=1)
s.setDTR(False); s.setRTS(True); time.sleep(0.1); s.setRTS(False)   # reset
end = time.time() + 60
while time.time() < end:
    b = s.readline()
    if b: print(b.decode('utf-8','replace').rstrip(), flush=True)
EOF
```

Serial input: `n` cycles the view, `t` dumps raw touch readings for 15s.

Log prefixes: `[track]` per poll, `[show]` on aircraft change, `[cfg]` and
`[view]`/`[bright]` on remote changes, `[remote]` on endpoint state change,
`[http]`/`[json]` on failures, `[touch]` at boot.

### Logos

```bash
python3 tools/fetch_logos.py [IATA ...]   # default list is survey-ordered
python3 tools/make_logos.py               # regenerates include/logos_generated.h
```

Needs Pillow. The generated header is committed, so a normal build needs
neither. `make_logos.py` lifts each pixel's HSV value with a floor and gain —
airline wordmarks are mostly dark navy and would be invisible against unlit
LEDs. Airlines with no artwork fall back to a brand-coloured IATA code.

### Previewing views without hardware

`tools/preview_views.py` parses the real `TomThumb.h` and replicates Adafruit's
glyph renderer, so what it draws is pixel-accurate. Use it before changing any
layout — it caught an unreadable list view and a label colliding with a range
ring, both before flashing.

## Things that look weird but are intentional

- **`mxconfig.gpio.e = 18`** frees GPIO32 for touch. Not cosmetic.
- **The flight feed is parsed through `BlockingStream`**, not off the raw
  socket and not via a whole-body buffer. Both alternatives were tried and both
  failed; see the gotchas below before changing it.
- **`retryable` on `httpGetJsonOnce`** distinguishes a transport hiccup from a
  real HTTP status. A 404 from adsbdb is a definitive answer (unknown
  callsign); retrying it just wastes a poll interval.
- **`RemoteState` floats use NaN as the "absent" marker**, not a negative
  sentinel, because 0 is a legitimate elevation angle. The ints use -1 because
  0 is meaningful for brightness and view.
- **`radius_nm` is clamped to 50.** The feed grows with the area covered
  (~35KB at 40nm quiet, ~109KB busy). Streaming means the response no longer
  has to fit in RAM, but the filtered document still does and that scales with
  aircraft count.
- **Geometry changes force an immediate re-poll** (`lastPollMs = 0`), because
  `inWindow` and the relative bearings are all computed during the poll.
- **Negative route results are cached.** Unknown callsigns would otherwise be
  re-queried against a free community API every single poll.
- **`config.h` is gitignored**, `config.example.h` is committed. Keep them in
  sync when adding settings. Exact home coordinates are deliberately kept out
  of git; the city is in this file, the lat/long is not.

## Gotchas that cost real time

1. **`DeserializationError` default-constructs uninitialised.** An early
   version left the `err` out-param unassigned on the HTTP-error path; the
   caller then read garbage and passed it to `err.c_str()`, which indexes a
   string table — so printing it dereferenced a wild pointer and panicked with
   `LoadProhibited`. Any adsbdb 404 triggered a reboot loop. The first
   diagnosis (loop-task stack overflow) was **wrong**.
2. **Parsing JSON off a raw TLS socket gives `IncompleteInput`.** When the
   stream briefly runs dry ArduinoJson sees `read() == -1` and treats it as end
   of document. The fix is `BlockingStream` in `net_flights.cpp`, a `Stream`
   wrapper whose `read()` waits for data instead of reporting EOF.

   Buffering the whole body also fixes it and was tried first — **do not go
   back to that**. The feed grew from 34KB to **109KB** as traffic rose, and the
   largest contiguous block this part can allocate is about 110KB, so a
   whole-body buffer is a dead end. Streaming keeps memory proportional to the
   *filtered* document instead of the response.
3. **airplanes.live 403s a default or absent User-Agent.** `HTTP_USER_AGENT`
   is set explicitly for this reason.
4. **`HTTPClient::begin` takes `WiFiClient&`, not `Client&`.**
   `WiFiClientSecure` derives from `WiFiClient`, so cast to that.
5. **`TomThumb.h` will fool a naive parser.** Its comments contain text like
   `// 0x20 ' '` which a byte regex reads as data, and it has an
   `#if TOMTHUMB_USE_EXTENDED` block that is not compiled. Strip comments and
   cut at the `#if`, or glyph offsets shift and everything renders garbled.
6. **`%-6.6s` silently truncated 7-char ICAO callsigns** — `UAL1389` rendered
   as `UAL138`, a different flight number.
7. **The building WiFi blocks client-to-client traffic**, so you cannot serve
   test data from the Mac to the board (matches the note about the apartment
   network in the homelab repo). Verification has to go through a public host.

## Open items

- **PocketBase collection not created** — needs superuser credentials.
- **Remote parse path unverified against a real 200.** The HTTP layer is proven
  (it handles the 404 correctly); applying `view`/`brightness`/geometry is not.
- **Touch does not work.** Implemented on T9/GPIO32; baseline reads 49 with no
  response to a finger, consistent with no pad actually wired to that pin.
  Send `t` over serial to dump raw T9 and T8 readings while touching — if
  neither moves, nothing is attached. Remote control makes this optional.
- **adsbdb's airline mapping is wrong for some regionals** (it resolved `ROU`
  to "Transportes Aereos I.R. Cru"). Only affects logo selection; falls back
  gracefully.
- **`YX` (Republic) and `OH` (PSA) have no logo artwork upstream** — 404 from
  the CDN. They use the text fallback.
- **Chevrons cluster into a blob at high density.** Mitigated by
  `radar_style: dot`; capping the radar to the nearest ~16 is the other option.
- **Rotate the FlightAware API key.**

## When you're new and asked to do something

1. Read this file, then `remote-state.md` if the task touches remote settings.
   Paths below are relative to the repo root, not to this directory.
2. **Verify on hardware.** The board is usually plugged in; a build that
   compiles proves very little here. Soak for a few minutes and count crashes —
   two separate reboot loops in this project's history looked fine for 30
   seconds.
3. **Preview layout changes** with `tools/preview_views.py` before flashing.
   The panel is 64×64 and everything collides with everything.
4. Don't add fields to a view without checking the pixel budget in the layout
   comment at the top of `ui.cpp`.
5. The user cannot see serial output and the assistant cannot see the panel.
   Say which of the two any given claim rests on.
