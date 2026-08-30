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
    │   ├── health.cpp            watchdog, liveness + heap guards, phase marker
    │   ├── net_logs.cpp          logf() ring buffer, batched push to Loki
    │   ├── ota.cpp               pull-based firmware update from GitHub Releases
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

## The one network fact everything else follows from

**The apartment WiFi blocks client-to-client traffic.** Nothing can reach the
board: not this Mac, not the homelab, not a phone. The board can make outbound
connections to public hosts and nothing else.

This is not a detail, it is the constraint that shapes every remote feature in
this repo, and each one was designed around it rather than against it:

| Want | Why the obvious answer fails | What we do |
|---|---|---|
| change the view remotely | no inbound path for a web request | board POLLS PocketBase |
| get logs off the board | Loki/Prometheus are tailnet-only and would have to reach in | board PUSHES to Loki |
| update the firmware | ArduinoOTA/espota connect TO the board | board PULLS from GitHub Releases |
| restart a wedged board | a reset endpoint needs the board to answer, and a wedged board does not | board restarts ITSELF |

The homelab repo records the same fact independently, in
`rpi-vps-config/homeassistant/packages/roku_bulbs.yaml` ("apartment WiFi client
isolation kills any local path") and in the rpi being Tailscale-only. If you
find yourself designing something that connects to the board, stop.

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

> **Status: live.** The collection exists and the portfolio's `/ledboard` panel
> writes to it; the board has been observed applying `brightness`, `radar_style`
> and the full geometry block from a real 200 response. The parse path that this
> file previously flagged as unverified is now exercised every 5 seconds.
>
> The panel creates the collection itself on first visit (a one-time setup form
> that takes superuser credentials in the browser and never stores them), which
> is why this no longer needs a human with a password. See
> `personal-portfolio/docs/ledboard.md`.

## Self-heal

`health.cpp`. The board restarts itself, because nothing else can restart it.

Three guards, catching different failures — the distinction matters, because
the second one is the one that actually bites:

1. **Task watchdog** (60s, `panic=true`) — catches loop() not returning at all.
2. **Liveness rule** (10 min) — catches loop() running happily and feeding the
   watchdog while every poll fails. The watchdog cannot see this: the task is
   alive, just useless. From the window it looks identical to a hang.
3. **Heap floor** — catches slow fragmentation. Both free heap and *largest
   contiguous block* are checked, because with no PSRAM the second one is what
   kills a TLS handshake while total-free still looks healthy.

Thresholds are **measured, not guessed**. During a busy poll (86KB feed, ~110
aircraft) the board legitimately runs down to ~92KB free with a largest block of
~45KB. An early draft used a 60KB block floor — above that normal working low —
which would have restarted a healthy board every busy evening, manufacturing the
exact fault it exists to catch. If you retune these, soak against a busy sky
first.

`WATCHDOG_TIMEOUT_S` must clear the **worst**-case loop pass, not the typical
one: a single pass can do a settings poll, a flight poll and a route lookup back
to back, each with its own HTTP timeout on top of a TLS handshake.

### Knowing why it rebooted

Two facts survive the reset in RTC memory (`RTC_NOINIT_ATTR`, which is not
zeroed at startup — hence the magic number guarding against garbage on a cold
boot):

- the **reason**, if we restarted ourselves, and a running count
- the **phase**, i.e. what the board was about to do when the lights went out

So the boot after a hang says:

```
[health] boot: task watchdog
[health] hung during: flight-poll
```

Without the phase marker a watchdog reboot tells you only *that* loop() stopped,
never where — and the board is across the room with no cable in it. `esp_reset_reason()`
is also decoded on every boot; **`brownout` points at the PSU or cable, not at any
code in this repo**, which is worth ruling out first since a 64x64 HUB75 panel at
full white pulls several amps.

## Log shipping

`net_logs.cpp`. Use `logf()`, not `Serial.printf()`, for anything worth reading
after the fact — serial only exists while someone is standing at the board with
a USB cable, and the failure worth diagnosing never happens then.

`logf()` writes to serial *and* to a 48-line ring buffer, batched every 30s to
Loki at `ingest.kanishksachdev.com`. Labels are `{job="ledboard", host="trinity"}`.

Things that are load-bearing:

- **Loki indexes on wall-clock time**, and `millis()` is not one, so the board
  runs NTP and buffers rather than shipping until the clock is set. Lines
  captured before that are dropped rather than back-dated — Loki rejects samples
  outside `reject_old_samples_max_age` (168h), and one bad timestamp would take
  the whole batch with it.
- **Push failures are reported to serial ONLY**, never through `logf()`. Logging
  a push failure through the thing that pushes is a feedback loop.
- **Overflow drops the oldest lines** and ships the count, so a gap stays
  visible as a gap. The newest lines are the ones next to whatever just broke.
- The endpoint is **write-only by routing**: traefik matches `Path()`, not
  `PathPrefix()`, so the query API, `/metrics`, `/ready` and `/labels` all 404
  on that hostname. Verified by probe from outside, not assumed.
- The credential is device-scoped HTTP Basic, in gitignored `config.h`. Rotating
  it means `LEDBOARD_LOKI_PASSWORD` + `HETZNER_LOKI_INGEST_USERS` in Infisical
  and a hetzner deploy.
- Note the basicauth username (`ledboard-trinity`) is deliberately **not** the
  same string as the `host` label (`trinity`). Do not write anything that
  assumes they match.

## Over-the-air updates — DEFERRED, but the board is still watching

> **Status: deliberately not in use, and not safe to switch on as written.**
> The mechanism works and is compiled in; the *hosting* is the problem. See
> "Why it is deferred" below before publishing anything to Releases.
>
> **The running firmware polls the manifest URL every hour.** It is inert only
> because nothing is published there. Attach a `firmware.json` to a release on
> the public repo and any board in the field will download and install it
> unattended, with no prompt and no review. Do not publish one casually.

`ota.cpp`. Pull-based, hourly, against **GitHub Releases** — the repo is public,
so this costs nothing and puts no credential on a device sitting in a window.
The board fetches a small manifest, compares one integer against
`FIRMWARE_VERSION`, and only then spends bandwidth on a 1.3MB image.

```json
{ "version": 2, "url": "https://github.com/kensac/esp32-led/releases/download/v2/firmware.bin" }
```

Bump `FIRMWARE_VERSION` in `config.h`/`config.example.h` in the same change that
publishes a release, or the board will re-download forever.

Safety is the partition table, not this code: `min_spiffs.csv` gives two 1.875MB
app slots against a ~1.3MB image, so a failed or truncated download leaves the
running slot untouched. **That is why `platformio.ini` chose `min_spiffs` over
`huge_app`** — `huge_app` is bigger but drops the second OTA slot, which would
make a failed update a brick on a device nobody can reach.

The download blocks for far longer than the watchdog timeout, so the progress
callback feeds the watchdog. Same reasoning as `BlockingStream::wait()`.

### Why it is deferred

**`config.h` is compiled into the image, so the binary contains your secrets in
plaintext.** Verified, not assumed:

```
$ strings .pio/build/trinity/firmware.bin | grep -c "bGVkYm9hcmQtdHJpbml0eTo"
1                                    # the Loki basic-auth credential
$ strings .pio/build/trinity/firmware.bin | grep -qF "$WIFI_PASSWORD" && echo present
present                              # the apartment WiFi password
```

Publishing that `firmware.bin` to a **public** GitHub Release hands both to
anyone who downloads it. The very thing that made Releases attractive — a public
repo, free, no homelab dependency — is what makes it unusable for an artifact
built this way. A CI job that builds and publishes on tag was designed and then
abandoned for exactly this reason; do not rebuild it without reading this
paragraph.

Two ways to make OTA safe, neither done:

**A. Move secrets out of the image** into NVS (`Preferences`), provisioned once
over USB. The published binary then carries no secrets and public Releases work
as originally intended. This is the right fix: it also means rotating the Loki
credential or changing WiFi never needs a rebuild, which matters for a device
that is hard to reach. Costs one USB session.

**B. Host the binary privately** on hetzner behind the same basicauth as the
log ingest. Smaller change and safe today, but it puts updates back behind the
homelab and leaves secrets in the image, so a leaked binary is still a leaked
password.

Until one of them lands, **USB is the only way to change this firmware.**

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

**You usually do not need the cable any more.** The same log goes to Grafana
(the "Devices" dashboard, filtered on `{job="ledboard"}`), which is the only way
to see a fault that happens while nobody is standing there — which is all of the
interesting ones. Use serial for the boot sequence and for anything in the first
20 seconds, before NTP lands and shipping starts.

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
3. **A per-gap read timeout is not a total deadline.** `BlockingStream`'s
   `readBytes()` resets its idle timer on **every chunk received**, so a body
   that arrives slowly but never actually stops can hold the loop task for
   minutes without once tripping the gap timeout. On 2026-08-30 an 86KB feed on
   a weak signal did exactly that and the task watchdog rebooted the board
   mid-poll. Fixed with `BODY_TOTAL_TIMEOUT_MS` (a whole-body budget) *plus*
   feeding the watchdog from `wait()` while bytes are genuinely arriving —
   because a slow-but-progressing download means the task is alive and doing its
   job, and rebooting it would be a false positive. Both halves are needed:
   the deadline bounds the damage, the feeding prevents the false alarm.

4. **airplanes.live 403s a default or absent User-Agent.** `HTTP_USER_AGENT`
   is set explicitly for this reason.
5. **`HTTPClient::begin` takes `WiFiClient&`, not `Client&`.**
   `WiFiClientSecure` derives from `WiFiClient`, so cast to that.
6. **`TomThumb.h` will fool a naive parser.** Its comments contain text like
   `// 0x20 ' '` which a byte regex reads as data, and it has an
   `#if TOMTHUMB_USE_EXTENDED` block that is not compiled. Strip comments and
   cut at the `#if`, or glyph offsets shift and everything renders garbled.
7. **`%-6.6s` silently truncated 7-char ICAO callsigns** — `UAL1389` rendered
   as `UAL138`, a different flight number.
8. **The building WiFi blocks client-to-client traffic**, so you cannot serve
   test data from the Mac to the board (matches the note about the apartment
   network in the homelab repo). Verification has to go through a public host.

## Open items

- **INTERMITTENT HANG, NOT YET ROOT-CAUSED.** The board wedges hard enough to
  trip the task watchdog, reproducibly during a busy sky (86KB feed, repeated
  `[json] IncompleteInput`) and not at all during a quiet one. This is almost
  certainly the long-standing "panel stops updating, needs a power cycle" fault:
  before `health.cpp` existed there was no watchdog, so the same hang simply
  froze the display indefinitely with no reboot and no trace.
  **It is survivable and visible now, not fixed** — the board self-recovers in
  ~60s and says `[health] hung during: <phase>` on the way back up. The body
  total-deadline fix (gotcha 3) removed one contributor but demonstrably not all
  of them; the remaining suspect is a block inside the TLS handshake, which
  never yields back to our code. Watch the Grafana "Devices" reboot panel and
  grep `hung during` to find the phase.
- **OTA deferred on a secrets-in-binary problem.** The mechanism is written,
  compiled in and polling; the hosting is not solved. `firmware.bin` contains
  the WiFi password and the Loki credential as plaintext, so it cannot go to a
  public Release. See "Why it is deferred" for options A and B. Note the boards
  in the field are already watching the manifest URL.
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
   seconds. **Soak against a busy sky**: the known hang only reproduces when the
   feed is large (evenings, ~110 aircraft, 86KB), and a quiet-sky soak will
   happily run clean for five minutes and prove nothing. Count `[health] boot:`
   lines, not just "did it look alive".
3. **Preview layout changes** with `tools/preview_views.py` before flashing.
   The panel is 64×64 and everything collides with everything.
4. Don't add fields to a view without checking the pixel budget in the layout
   comment at the top of `ui.cpp`.
5. **Log with `logf()`, not `Serial.printf()`.** Serial-only lines are
   invisible in every situation this project actually needs debugging in. The
   exception is anything about log shipping itself, which must stay on serial to
   avoid a feedback loop.
6. The user cannot see serial output and the assistant cannot see the panel.
   Say which of the two any given claim rests on. Now that logs ship, "it is in
   Grafana" is a third kind of evidence and is usually the strongest — but it
   only covers what happened after NTP set the clock.
