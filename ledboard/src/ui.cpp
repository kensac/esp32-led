#include "tracker.h"
#include "config.h"
#include <math.h>
#include <Fonts/TomThumb.h>   // 3x5 glyphs, 6px line pitch

// ----------------------------------------------------------------------------
// 64x64 layout
//
//   y  0..19   airline logo band (or brand-coloured IATA code)
//   y 22       flight ident        UA2235
//   y 31       route               SAN>SFO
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

  if (r.valid && (r.originIata[0] || r.destIata[0])) {
    snprintf(buf, sizeof(buf), "%s>%s",
             r.originIata[0] ? r.originIata : "?",
             r.destIata[0]   ? r.destIata   : "?");
  } else {
    snprintf(buf, sizeof(buf), "%s", f.icaoType[0] ? f.icaoType : "-");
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
static const int TT_ADVANCE = 4;
static const int TT_PITCH   = 6;
static const int LIST_ROWS  = 9;

static uint16_t phaseColor(const Flight& f, bool stale) {
  if (stale) return COL_DIM;
  if (f.verticalRateFpm >  VERT_RATE_THRESHOLD_FPM) return COL_CLIMB;
  if (f.verticalRateFpm < -VERT_RATE_THRESHOLD_FPM) return COL_DESCEND;
  return RGB(210, 210, 210);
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

  char buf[24];
  snprintf(buf, sizeof(buf), "IN VIEW %d", list.totalInView);
  gfx->setTextColor(stale ? COL_DIM : RGB(0, 200, 255));
  gfx->setCursor(0, 5);
  gfx->print(buf);
  gfx->drawFastHLine(0, 7, 64, stale ? COL_DIM : RGB(0, 70, 110));

  int rows = list.count < LIST_ROWS ? list.count : LIST_ROWS;
  for (int i = 0; i < rows; i++) {
    const Flight& f = list.items[i];
    int y = 14 + i * TT_PITCH;

    // Highlight whichever aircraft the detail view is showing.
    bool isSel = selected.valid && strcmp(selected.hex, f.hex) == 0;
    if (isSel && !stale) gfx->fillRect(0, y - 5, 64, TT_PITCH, RGB(0, 40, 70));

    // 15 columns: ident(6) alt-in-hundreds(3) distance(3) direction(1).
    snprintf(buf, sizeof(buf), "%-6.6s%3d%3.0f%c",
             f.callsign[0] ? f.callsign : f.registration,
             f.altitudeFt / 100,
             f.slantRangeNm,
             bearingChar(f.relBearingDeg));

    gfx->setTextColor(isSel && !stale ? RGB(255, 255, 255) : phaseColor(f, stale));
    gfx->setCursor(0, y);
    gfx->print(buf);
  }

  if (list.count == 0) {
    gfx->setTextColor(COL_DIM);
    gfx->setCursor(0, 30);
    gfx->print("NOTHING IN VIEW");
  }

  gfx->setFont(NULL);   // back to the built-in 6x8 for the other views
}

// ----------------------------------------------------------------------------
// Radar view: plan position, window heading pointing up. Range rings are
// scaled to SEARCH_RADIUS_NM and the shaded wedge is the window's arc.
// ----------------------------------------------------------------------------
void uiShowRadar(const FlightList& list, const Flight& selected, bool stale) {
  if (!gfx) return;

  if (!beginFrame(stale)) return;

  const int cx = 32, cy = 46, maxR = 40;   // observer near the bottom centre
  uint16_t grid = stale ? COL_DIM : RGB(0, 60, 90);

  // Range rings at a third and two thirds of the search radius.
  gfx->drawCircle(cx, cy, maxR / 3, grid);
  gfx->drawCircle(cx, cy, (maxR * 2) / 3, grid);
  gfx->drawCircle(cx, cy, maxR, grid);

  // Edges of the window's field of view.
  for (int s = -1; s <= 1; s += 2) {
    float a = radians(WINDOW_FOV_HALF_DEG * s);
    gfx->drawLine(cx, cy,
                  cx + (int)lroundf(sinf(a) * maxR),
                  cy - (int)lroundf(cosf(a) * maxR), grid);
  }
  gfx->drawPixel(cx, cy, stale ? COL_DIM : RGB(255, 255, 255));

  for (int i = 0; i < list.count; i++) {
    const Flight& f = list.items[i];
    float r = (f.slantRangeNm / (float)SEARCH_RADIUS_NM) * maxR;
    if (r > maxR) r = maxR;
    float a = radians(f.relBearingDeg);

    int x = cx + (int)lroundf(sinf(a) * r);
    int y = cy - (int)lroundf(cosf(a) * r);
    if (x < 0 || x > 63 || y < 0 || y > 63) continue;

    bool isSel = selected.valid && strcmp(selected.hex, f.hex) == 0;
    if (isSel && !stale) {
      // Ring the selected aircraft so it is findable among the dots.
      gfx->drawCircle(x, y, 2, RGB(255, 255, 255));
      gfx->drawPixel(x, y, RGB(255, 255, 255));
    } else {
      gfx->drawPixel(x, y, phaseColor(f, stale));
    }
  }

  gfx->setFont(&TomThumb);
  gfx->setTextColor(stale ? COL_DIM : RGB(0, 200, 255));
  gfx->setCursor(0, 5);
  char buf[20];
  snprintf(buf, sizeof(buf), "%dNM %d", SEARCH_RADIUS_NM, list.totalInView);
  gfx->print(buf);
  gfx->setFont(NULL);
}
