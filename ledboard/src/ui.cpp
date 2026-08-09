#include "tracker.h"
#include "config.h"
#include <math.h>
#include <Fonts/TomThumb.h>   // 3x5 glyphs, 6px line pitch

// ----------------------------------------------------------------------------
// 64x64 layout
//
//   y  0..19   airline logo band (or brand-coloured IATA code)
//   y 22       flight ident        UA2235          B739  <- type, 3x5, right
//   y 31       route               SAN>SFO   (registration when route unknown)
//   y 40       altitude            34000'      compass: centre (53,44) r=9,
//   y 49       ground speed        480kt                 occupying x44..62
//   y 56       distance + elevation 14nm 8
//
// Text rows stay left of x=44 so they never collide with the compass.
// ----------------------------------------------------------------------------
static const int LOGO_BAND_H = 20;
static const int ROW_IDENT   = 22;
static const int ROW_ROUTE   = 31;
static const int ROW_ALT     = 40;
static const int ROW_SPEED   = 49;
static const int ROW_DIST    = 56;

static const int COMPASS_CX = 53;
static const int COMPASS_CY = 44;
static const int COMPASS_R  = 9;

static const int CHAR_W = 6;   // default GFX font, size 1
static const int CHAR_H = 8;

static MatrixPanel_I2S_DMA* gfx = nullptr;

#define RGB(r, g, b) \
  ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

static const uint16_t COL_IDENT = RGB(255, 255, 255);
static const uint16_t COL_ROUTE = RGB(  0, 220, 255);
static const uint16_t COL_ALT   = RGB(255, 180,  40);
static const uint16_t COL_SPEED = RGB(255, 120,  30);
static const uint16_t COL_DIST  = RGB( 60, 240, 110);
static const uint16_t COL_DIM   = RGB( 70,  70,  70);
static const uint16_t COL_CLIMB   = RGB( 60, 230,  90);  // departing
static const uint16_t COL_DESCEND = RGB(255, 110,  40);  // arriving

// Active brightness, remote-controllable. 0 means the panel stays dark.
static uint8_t activeBrightness = BRIGHTNESS_ACTIVE;

void uiBegin(MatrixPanel_I2S_DMA* panel) {
  gfx = panel;
  gfx->setTextSize(1);
  gfx->setTextWrap(false);
}

void uiSetBrightness(uint8_t brightness) { activeBrightness = brightness; }
uint8_t uiGetBrightness() { return activeBrightness; }

void uiBlank() {
  if (!gfx) return;
  gfx->setBrightness8(0);
  gfx->clearScreen();
}

// Stale keeps the same ratio the fixed constants used (1/4), so dimming at
// night dims the stale state too instead of it staying brighter than live.
static uint8_t staleBrightness() {
  if (activeBrightness == 0) return 0;
  uint8_t v = activeBrightness / 4;
  return v < 4 ? 4 : v;
}

// Every view starts here, so "off" is enforced in one place.
static bool beginFrame(bool stale) {
  if (!gfx) return false;
  if (activeBrightness == 0) { uiBlank(); return false; }
  gfx->setBrightness8(stale ? staleBrightness() : activeBrightness);
  gfx->clearScreen();
  return true;
}

static void drawText(int x, int y, const char* s, uint16_t color) {
  gfx->setTextSize(1);
  gfx->setTextColor(color);
  gfx->setCursor(x, y);
  gfx->print(s);
}

// TomThumb metrics: 3px glyphs on a 4px advance, 6px line pitch.
static const int TT_ADV = 4;

// Draw `s` in the 3x5 font ending at `rightEdge`. `y` is the baseline.
static void drawTinyRight(int rightEdge, int y, const char* s, uint16_t color) {
  gfx->setFont(&TomThumb);
  gfx->setTextColor(color);
  gfx->setCursor(rightEdge - (int)strlen(s) * TT_ADV, y);
  gfx->print(s);
  gfx->setFont(NULL);
}

static void drawCentered(int y, const char* s, uint16_t color, uint8_t size) {
  int w = (int)strlen(s) * CHAR_W * size;
  gfx->setTextSize(size);
  gfx->setTextColor(color);
  gfx->setCursor((64 - w) / 2, y);
  gfx->print(s);
  gfx->setTextSize(1);
}

void uiClear() {
  if (gfx) gfx->clearScreen();
}

void uiShowMessage(const char* line1, const char* line2, uint16_t color) {
  if (!gfx) return;
  if (!beginFrame(false)) return;
  drawCentered(24, line1, color, 1);
  if (line2 && line2[0]) drawCentered(36, line2, COL_DIM, 1);
}

// Airline identity across the top: bitmap if we have one, otherwise the IATA
// code large in the carrier's brand colour.
static void drawLogoBand(const Route& r, const Flight& f) {
  const AirlineLogo* logo = r.valid ? findLogo(r.airlineIata) : nullptr;

  if (logo && logo->pixels) {
    int x = (64 - logo->width) / 2;
    int y = (LOGO_BAND_H - logo->height) / 2;
    if (y < 0) y = 0;
    gfx->drawRGBBitmap(x, y, (uint16_t*)logo->pixels, logo->width, logo->height);
    return;
  }

  uint16_t color = airlineColor(r.valid ? r.airlineIata : "");

  if (r.valid && r.airlineIata[0]) {
    // "UA" at size 2 -> 12px per char, vertically centred in the band.
    drawCentered((LOGO_BAND_H - 16) / 2, r.airlineIata, color, 2);
  } else if (f.icaoType[0]) {
    // No airline (private/cargo/unknown callsign) - show the airframe instead.
    drawCentered((LOGO_BAND_H - CHAR_H) / 2, f.icaoType, color, 1);
  } else if (f.registration[0]) {
    drawCentered((LOGO_BAND_H - CHAR_H) / 2, f.registration, color, 1);
  }
}

// Needle points where to look, with "straight out the window" as up. A tick at
// the top marks the window heading so the needle reads as left-of / right-of it.
static void drawCompass(float relBearingDeg, bool stale) {
  uint16_t ring   = stale ? COL_DIM : RGB(60, 60, 90);
  uint16_t needle = stale ? COL_DIM : RGB(255, 60, 60);
  uint16_t ahead  = stale ? COL_DIM : RGB(160, 160, 160);

  gfx->drawCircle(COMPASS_CX, COMPASS_CY, COMPASS_R, ring);

  // Tick marking the window heading (up).
  gfx->drawPixel(COMPASS_CX, COMPASS_CY - COMPASS_R, ahead);
  gfx->drawPixel(COMPASS_CX, COMPASS_CY - COMPASS_R + 1, ahead);

  float rad = radians(relBearingDeg);
  int tipX = COMPASS_CX + (int)lroundf(sinf(rad) * (COMPASS_R - 1));
  int tipY = COMPASS_CY - (int)lroundf(cosf(rad) * (COMPASS_R - 1));

  gfx->drawLine(COMPASS_CX, COMPASS_CY, tipX, tipY, needle);
  gfx->drawPixel(tipX, tipY, RGB(255, 255, 255));
  gfx->drawPixel(COMPASS_CX, COMPASS_CY, ahead);
}

void uiShowFlight(const Flight& f, const Route& r, bool stale) {
  if (!gfx) return;

  if (!beginFrame(stale)) return;

  drawLogoBand(r, f);

  char buf[16];

  // Flight number: prefer the IATA form (UA2235) over the ICAO callsign (UAL2235).
  const char* ident = (r.valid && r.flightNumber[0]) ? r.flightNumber : f.callsign;
  drawText(0, ROW_IDENT, ident, stale ? COL_DIM : COL_IDENT);

  // Airframe (B739, A21N) in the 3x5 font at the end of the ident row: the
  // five 6x8 rows are full, and it reads as secondary next to the flight
  // number. Baseline +6 centres it against the taller ident glyphs.
  if (f.icaoType[0]) {
    drawTinyRight(63, ROW_IDENT + 6, f.icaoType,
                  stale ? COL_DIM : RGB(170, 140, 255));
  }

  if (r.valid && (r.originIata[0] || r.destIata[0])) {
    snprintf(buf, sizeof(buf), "%s>%s",
             r.originIata[0] ? r.originIata : "?",
             r.destIata[0]   ? r.destIata   : "?");
  } else {
    // No route known: the registration says more here than repeating the type
    // that now sits on the row above.
    snprintf(buf, sizeof(buf), "%s", f.registration[0] ? f.registration : "-");
  }
  drawText(0, ROW_ROUTE, buf, stale ? COL_DIM : COL_ROUTE);

  // Altitude, with a climb/descent arrow so a departure reads differently from
  // an arrival at a glance. \x18 and \x19 are the up/down arrows in the default
  // GFX font.
  uint16_t altColor = COL_ALT;
  char arrow = ' ';
  if (f.verticalRateFpm > VERT_RATE_THRESHOLD_FPM) {
    arrow = '\x18';
    altColor = COL_CLIMB;
  } else if (f.verticalRateFpm < -VERT_RATE_THRESHOLD_FPM) {
    arrow = '\x19';
    altColor = COL_DESCEND;
  }
  snprintf(buf, sizeof(buf), "%d'%c", f.altitudeFt, arrow);
  drawText(0, ROW_ALT, buf, stale ? COL_DIM : altColor);

  snprintf(buf, sizeof(buf), "%dkt", f.groundSpeedKt);
  drawText(0, ROW_SPEED, buf, stale ? COL_DIM : COL_SPEED);

  // Distance plus how far above the horizon to look. \xF8 is the degree glyph
  // in the default GFX font.
  snprintf(buf, sizeof(buf), "%.0fnm %.0f\xF8", f.slantRangeNm, f.elevationDeg);
  drawText(0, ROW_DIST, buf, stale ? COL_DIM : COL_DIST);

  drawCompass(f.relBearingDeg, stale);
}

// ----------------------------------------------------------------------------
// List view: everything in the window arc at once.
//
// TomThumb is 3px wide with a 4px advance and a 6px line pitch, so 64x64 holds
// 16 characters across and 10 lines down. One line goes to the header, leaving
// nine aircraft. Custom GFX fonts position by baseline, not by the top of the
// glyph, hence the +5 offsets.
// ----------------------------------------------------------------------------
static const int TT_PITCH   = 6;
static const int LIST_ROWS  = 9;

// Column geometry. Numbers are right-aligned to their edge so the digits line
// up down the table; the callsign is left-aligned from x=0. Gaps are 4px --
// a full character cell -- because at 3px per glyph anything tighter reads as
// one run-on string.
//
//   CODE      FL   NM D
//   0        32-44 50-58 59
static const int X_CODE  = 0;
static const int X_FL_R  = 44;   // right edge of the flight-level digits
static const int X_NM_R  = 58;   // right edge of the distance digits
static const int X_DIR   = 59;   // single glyph: < ^ >
static const int CODE_MAX = 7;   // ICAO callsigns run to 7 ("UAL444C")

static const int LIST_HDR_Y  = 5;
static const int LIST_ROW0_Y = 13;

// Draw `s` ending at `rightEdge`, assuming TomThumb is already selected.
static void drawRightAligned(int rightEdge, int y, const char* s, uint16_t color) {
  gfx->setTextColor(color);
  gfx->setCursor(rightEdge - (int)strlen(s) * TT_ADV, y);
  gfx->print(s);
}

static uint16_t phaseColor(const Flight& f, bool stale) {
  if (stale) return COL_DIM;
  if (f.verticalRateFpm >  VERT_RATE_THRESHOLD_FPM) return COL_CLIMB;
  if (f.verticalRateFpm < -VERT_RATE_THRESHOLD_FPM) return COL_DESCEND;
  return RGB(210, 210, 210);
}

// A tiny aircraft: nose plus two swept-back wing strokes, pointing along the
// direction of travel. A filled triangle this small just reads as a blob and a
// bare dot carries no heading at all, so the chevron is the compromise -- it
// fits in roughly 5px and the nose stays unambiguous.
static void drawPlaneGlyph(int cx, int cy, float relTrackDeg,
                           uint16_t body, uint16_t nose) {
  float a = radians(relTrackDeg);
  int nx = cx + (int)lroundf(sinf(a) * 2.2f);
  int ny = cy - (int)lroundf(cosf(a) * 2.2f);

  for (int s = -1; s <= 1; s += 2) {
    float w = radians(relTrackDeg + 150.0f * s);
    gfx->drawLine(nx, ny,
                  cx + (int)lroundf(sinf(w) * 2.6f),
                  cy - (int)lroundf(cosf(w) * 2.6f), body);
  }
  gfx->drawPixel(nx, ny, nose);
}

// Where to look, compressed to one character.
static char bearingChar(float rel) {
  if (rel < -25.0f) return '<';
  if (rel >  25.0f) return '>';
  return '^';
}

void uiShowList(const FlightList& list, const Flight& selected, bool stale) {
  if (!gfx) return;

  if (!beginFrame(stale)) return;
  gfx->setFont(&TomThumb);
  gfx->setTextSize(1);

  char buf[16];
  uint16_t hdr  = stale ? COL_DIM : RGB(0, 170, 220);
  uint16_t rule = stale ? COL_DIM : RGB(0, 70, 110);

  // Column headings.
  gfx->setTextColor(hdr);
  gfx->setCursor(X_CODE, LIST_HDR_Y);
  gfx->print("CODE");
  drawRightAligned(X_FL_R, LIST_HDR_Y, "FL", hdr);
  drawRightAligned(X_NM_R, LIST_HDR_Y, "NM", hdr);
  gfx->drawFastHLine(0, LIST_HDR_Y + 2, 64, rule);

  // The list is window-only even though the poll now keeps all bearings for
  // the radar, so out-of-window traffic is skipped here.
  int drawn = 0;
  for (int i = 0; i < list.count && drawn < LIST_ROWS; i++) {
    const Flight& f = list.items[i];
    if (!f.inWindow) continue;

    int y = LIST_ROW0_Y + drawn * TT_PITCH;
    drawn++;

    // Highlight whichever aircraft the detail view is showing.
    bool isSel = selected.valid && strcmp(selected.hex, f.hex) == 0;
    if (isSel && !stale) gfx->fillRect(0, y - 5, 64, TT_PITCH, RGB(0, 40, 70));

    // CODE
    snprintf(buf, sizeof(buf), "%.*s", CODE_MAX,
             f.callsign[0] ? f.callsign : f.registration);
    gfx->setTextColor(stale ? COL_DIM
                            : (isSel ? RGB(255, 255, 255) : RGB(200, 200, 200)));
    gfx->setCursor(X_CODE, y);
    gfx->print(buf);

    // FL, coloured by climb/descent so departures and arrivals separate at a
    // glance down the column.
    snprintf(buf, sizeof(buf), "%d", f.altitudeFt / 100);
    drawRightAligned(X_FL_R, y, buf, phaseColor(f, stale));

    // Distance, then where to look.
    snprintf(buf, sizeof(buf), "%.0f", f.slantRangeNm);
    drawRightAligned(X_NM_R, y, buf, stale ? COL_DIM : COL_DIST);

    buf[0] = bearingChar(f.relBearingDeg);
    buf[1] = '\0';
    gfx->setTextColor(stale ? COL_DIM : RGB(160, 160, 160));
    gfx->setCursor(X_DIR, y);
    gfx->print(buf);
  }

  if (drawn == 0) {
    gfx->setTextColor(COL_DIM);
    gfx->setCursor(X_CODE, 34);
    gfx->print("NOTHING IN VIEW");
  }

  gfx->setFont(NULL);   // back to the built-in 6x8 for the other views
}

// ----------------------------------------------------------------------------
// Radar view: plan position, window heading pointing up. Range rings are
// scaled to the configured radius and the shaded wedge is the window's arc.
// ----------------------------------------------------------------------------
void uiShowRadar(const FlightList& list, const Flight& selected, bool stale) {
  if (!gfx) return;

  if (!beginFrame(stale)) return;

  // Full 360, so the observer sits at the centre of the panel. Up is the
  // window heading (not north), which keeps it consistent with the compass
  // needle in the detail view. Radius 25 leaves the outer ring clear of the
  // labels on the top and bottom rows.
  const Settings& cfg = settings();
  const int cx = 32, cy = 32, maxR = 25;
  uint16_t grid   = stale ? COL_DIM : RGB(0, 50, 78);
  uint16_t wedge  = stale ? COL_DIM : RGB(0, 95, 135);

  // Range rings at a third, two thirds and the full search radius.
  gfx->drawCircle(cx, cy, maxR / 3, grid);
  gfx->drawCircle(cx, cy, (maxR * 2) / 3, grid);
  gfx->drawCircle(cx, cy, maxR, grid);

  // Cross hairs: ahead / behind / left / right of the window.
  gfx->drawFastHLine(cx - maxR, cy, maxR * 2 + 1, grid);
  gfx->drawFastVLine(cx, cy - maxR, maxR * 2 + 1, grid);

  // The window's arc, brighter than the rest of the grid so the sector you can
  // actually see out of stands out from the 240 degrees you cannot.
  for (int s = -1; s <= 1; s += 2) {
    float a = radians(cfg.fovHalfDeg * s);
    gfx->drawLine(cx, cy,
                  cx + (int)lroundf(sinf(a) * maxR),
                  cy - (int)lroundf(cosf(a) * maxR), wedge);
  }
  // Arc across the top joining those two edges.
  for (float d = -cfg.fovHalfDeg; d <= cfg.fovHalfDeg; d += 3.0f) {
    float a = radians(d);
    gfx->drawPixel(cx + (int)lroundf(sinf(a) * maxR),
                   cy - (int)lroundf(cosf(a) * maxR), wedge);
  }

  gfx->drawPixel(cx, cy, stale ? COL_DIM : RGB(255, 255, 255));

  // Farthest first, so nearer aircraft overwrite them rather than the reverse.
  for (int i = list.count - 1; i >= 0; i--) {
    const Flight& f = list.items[i];
    float r = (f.slantRangeNm / (float)cfg.radiusNm) * maxR;
    if (r > maxR) r = maxR;
    float a = radians(f.relBearingDeg);

    int x = cx + (int)lroundf(sinf(a) * r);
    int y = cy - (int)lroundf(cosf(a) * r);
    if (x < 0 || x > 63 || y < 0 || y > 63) continue;

    bool isSel = selected.valid && strcmp(selected.hex, f.hex) == 0;

    uint16_t body, nose;
    if (f.inWindow) {
      body = phaseColor(f, stale);                      // green up, orange down
      nose = stale ? COL_DIM : RGB(255, 255, 255);
    } else {
      // Out of the window: grey, so visible traffic reads first.
      body = stale ? COL_DIM : RGB(100, 100, 100);
      nose = stale ? COL_DIM : RGB(140, 140, 140);
    }

    if (cfg.radarGlyph == GLYPH_DOT) {
      // One pixel each: no heading, but it stays readable when the sky is busy
      // and chevrons would merge into a blob.
      gfx->drawPixel(x, y, body);
    } else {
      drawPlaneGlyph(x, y, f.relTrackDeg, body, nose);
    }
    if (isSel && !stale) gfx->drawCircle(x, y, 4, RGB(255, 255, 255));
  }

  gfx->setFont(&TomThumb);
  char buf[20];
  gfx->setTextColor(stale ? COL_DIM : RGB(0, 170, 220));
  gfx->setCursor(0, 5);
  snprintf(buf, sizeof(buf), "%dNM 360", cfg.radiusNm);
  gfx->print(buf);

  // Totals: how many are up there against how many you could actually see.
  gfx->setTextColor(stale ? COL_DIM : RGB(160, 160, 160));
  gfx->setCursor(0, 63);
  snprintf(buf, sizeof(buf), "%d AIR", list.count);
  gfx->print(buf);

  snprintf(buf, sizeof(buf), "%d VIS", list.totalInView);
  drawRightAligned(64, 63, buf, stale ? COL_DIM : RGB(0, 200, 255));
  gfx->setFont(NULL);
}
