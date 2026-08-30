# Remote control via PocketBase

The board reads its view and brightness from the existing PocketBase on
hetzner rather than a purpose-built service. PocketBase was chosen over the
other candidates because its traefik router carries **no `authentik@file`
middleware** — it answers with its own API directly, which matters because an
ESP32 cannot complete an OAuth redirect.

Firmware polls every `REMOTE_STATE_POLL_MS` (5s), so a change lands within
about five seconds.

## Collection to create

**Name:** `ledboard_state` — a plain *base* collection.

| Field | Type | Range | Notes |
|---|---|---|---|
| `view` | select (single) | `detail` `list` `radar` | which page is shown |
| `brightness` | number | 0–255 | **0 blanks the panel**, board keeps polling |
| `heading` | number | 0–360 | compass heading the window faces, degrees true |
| `fov` | number | 5–180 | **half**-width of the visible arc; 60 gives a 120° window |
| `min_elev` | number | 0–80 | below this it is behind the building opposite |
| `max_elev` | number | 1–90 | above this the window frame cuts it off |
| `radius_nm` | number | 5–50 | search radius and the radar's outer ring |
| `radar_style` | select (single) | `chevron` `dot` | aircraft symbol on the radar |

`select` is suggested over free text for `view` and `radar_style` so the UI can
render buttons and PocketBase rejects typos; plain `text` works identically as
far as the firmware is concerned.

Every field is optional. A record carrying only `brightness` leaves everything
else alone, so the UI can PATCH one value at a time.

Starting values matching the current firmware defaults:

```json
{ "view": "detail", "brightness": 128, "heading": 210, "fov": 60,
  "min_elev": 7.5, "max_elev": 55, "radius_nm": 40, "radar_style": "chevron" }
```

**Create exactly one record.** The firmware requests `?perPage=1` and reads
`items[0]`; extra records are ignored, and which one wins is not defined.

## API rules — the part that matters

In PocketBase an **empty** rule means "anyone", and `null` (the default, shown
as a locked padlock) means "superusers only".

| Rule | Set to | Why |
|---|---|---|
| **List** | empty (public) | **Required.** The board sends no credentials. |
| **View** | empty (public) | Same. |
| Create | leave locked | One record is enough. |
| **Update** | your choice | This is the write path your UI uses — see below. |
| Delete | leave locked | |

Leaving List/View locked is the one failure that is easy to miss: the board
gets a 403, logs a single line, and silently keeps whatever it last had.

### About the write path

If Update is left public, anyone who finds the URL can change what the panel
shows. The blast radius is small — it is a desk display — but it is a public
write endpoint on your infrastructure, so it is worth a moment's thought.
Options, roughly in order of effort:

1. Gate Update behind a PocketBase user and have the portfolio's backend hold
   the credentials (it already has `portfolio-redis`, so it has a server side).
2. Keep Update public but rely on the field being a `select`, which bounds the
   damage to three valid views and a brightness number.
3. Put the write behind authentik on a separate hostname and leave only the
   read public.

**This is now live.** The collection exists and the portfolio's `/ledboard`
panel creates and writes it (a one-time in-browser setup form that takes
superuser credentials and never stores them), so this no longer needs anyone to
hold a password. The board has been observed applying real values from a 200
response. See `personal-portfolio/docs/ledboard.md` for the panel side.

## What the firmware requests

```
GET https://pocketbase.kanishksachdev.com/api/collections/ledboard_state/records?perPage=1
```

Expected response (standard PocketBase listing):

```json
{
  "page": 1, "perPage": 1, "totalItems": 1, "totalPages": 1,
  "items": [
    { "id": "abc123", "view": "list", "brightness": 128,
      "created": "...", "updated": "..." }
  ]
}
```

A bare object is also accepted, so any equivalent endpoint works:

```json
{ "view": "list", "brightness": 128 }
```

## Field semantics

**`view`** — which page is displayed.

| Value | Shows |
|---|---|
| `detail` or `0` | one aircraft: airline logo, flight number, route, altitude, speed, compass |
| `list` or `1` | every aircraft in the window arc, 3×5 font, up to 9 rows |
| `radar` or `2` | plan view, window heading up, range rings at 13/27/40nm |

**`brightness`** — panel brightness, 0–255.

| Value | Effect |
|---|---|
| `0` | **Off.** Panel blank; the board still polls and tracks, so it lights up instantly on change |
| `10`–`40` | night |
| `128` | default |
| `255` | maximum |

Out-of-range numbers are clamped. The stale-aircraft dim state scales to a
quarter of whatever brightness is set, so dimming at night dims that too.

**Window geometry** — `heading`, `fov`, `min_elev`, `max_elev`, `radius_nm`.

These decide which aircraft count as visible, and they are the ones worth
tuning by standing at the window and comparing what the panel claims against
what is actually up there.

- `heading` is degrees **true**, not magnetic — there is roughly 13° of
  westerly declination in this area, so a phone compass reading needs that
  added. Negative values and values over 360 are wrapped, so `-150` = `210`.
- `fov` is the **half**-width. 60 means a 120° arc.
- `min_elev` is the one doing the most work here: the building opposite is the
  same height, so it hides everything below roughly 7.5°. Raise it if the panel
  shows aircraft you cannot find above the opposite roofline; lower it if
  planes clear the roofline before the panel notices them.
- `radius_nm` is clamped to **50**. That is not arbitrary — the feed is about
  35KB at 40nm and grows with area, so beyond ~50nm the response would exceed
  the board's read buffer and every poll would fail. The clamp keeps a slider
  from breaking the display.

Changing any of these forces an immediate re-poll rather than waiting out the
6s cycle, because `inWindow`, relative bearing and relative track are all
computed during the poll.

Contradictory values are ignored rather than applied: `min_elev` at or above
`max_elev` is rejected, so the window can never be inverted into showing
nothing.

**`radar_style`** — the aircraft symbol on the radar view.

| Value | Effect |
|---|---|
| `chevron` | small aircraft pointing along its track. Shows heading, but merges into a blob when the sky is busy |
| `dot` | one pixel each. No heading, but stays legible at high density |

## Forward compatibility

- **Fields are independent.** A document with only `brightness` leaves the view
  alone, and vice versa. Your UI can PATCH one field.
- **Unknown fields are ignored**, so more settings can be added later without a
  reflash breaking on the new shape.
- **Every failure is non-destructive.** Unreachable host, 403, 404, malformed
  JSON, or an unrecognised value all leave the board running on its current
  settings. It logs once per state change rather than every poll.

## Verifying

Once the collection exists:

```bash
curl -s "https://pocketbase.kanishksachdev.com/api/collections/ledboard_state/records?perPage=1"
```

If that returns the record with no auth header, the board can read it. Then
watch the serial log — it prints on change only:

```
[view] radar (remote)
[bright] 40
[bright] 0 (off)
```
