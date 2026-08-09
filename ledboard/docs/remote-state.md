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

| Field | Type | Notes |
|---|---|---|
| `view` | select (single) | options exactly: `detail`, `list`, `radar` |
| `brightness` | number | 0–255 integer. **0 blanks the panel** but the board keeps polling |

A `select` field is suggested over free text so the UI can render three
buttons and PocketBase rejects typos. A plain `text` field works identically
as far as the firmware is concerned.

**Create exactly one record.** The firmware requests `?perPage=1` and reads
`items[0]`; extra records are ignored, and which one wins is not defined.

Sensible starting values: `view = detail`, `brightness = 128`.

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

I have not created the collection — that needs superuser credentials I do not
have, and per the homelab repo's own guidance production changes go through you.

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
