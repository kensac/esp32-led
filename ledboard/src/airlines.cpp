#include "tracker.h"
#include "logos_generated.h"

// RGB565 packing, same layout the panel expects.
#define RGB(r, g, b) \
  ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

// Brand colours for the text fallback. Weighted toward carriers actually seen
// over Hoboken: Newark is a United hub and the Atlantic arrivals corridor runs
// through the window arc. Values are brightened from the official brand hex
// where the true colour is too dark to read on an LED panel.
struct BrandColor {
  const char* iata;
  uint16_t    color;
};

static const BrandColor kBrandColors[] = {
  { "UA", RGB(  0, 102, 220) },  // United
  { "AA", RGB(  0, 140, 220) },  // American
  { "DL", RGB(220,  30,  50) },  // Delta
  { "B6", RGB(  0, 120, 230) },  // JetBlue
  { "WN", RGB(255, 190,  20) },  // Southwest
  { "AS", RGB( 60, 130, 190) },  // Alaska
  { "NK", RGB(255, 235,   0) },  // Spirit
  { "F9", RGB(  0, 190,  90) },  // Frontier
  { "HA", RGB(150,  80, 200) },  // Hawaiian
  { "MX", RGB(  0, 170, 230) },  // Breeze
  { "TP", RGB(  0, 180, 110) },  // TAP Air Portugal
  { "EK", RGB(230,  30,  40) },  // Emirates
  { "AV", RGB(230,  45,  35) },  // Avianca
  { "PR", RGB(  0,  90, 210) },  // Philippine
  { "LH", RGB(255, 190,  30) },  // Lufthansa
  { "BA", RGB( 70, 120, 200) },  // British Airways
  { "AC", RGB(240,  40,  60) },  // Air Canada
  { "VS", RGB(230,  30,  30) },  // Virgin Atlantic
  { "FI", RGB( 40, 110, 190) },  // Icelandair
  { "AF", RGB( 40,  80, 190) },  // Air France
  { "KL", RGB(  0, 170, 225) },  // KLM
  { "QR", RGB(190,  40,  90) },  // Qatar
  { "TK", RGB(210,  30,  40) },  // Turkish
  { "EI", RGB(  0, 160, 150) },  // Aer Lingus
  { "SQ", RGB(250, 170,  40) },  // Singapore
  { "LX", RGB(230,  30,  40) },  // Swiss
  { "WK", RGB(220,  40,  40) },  // Edelweiss
  { "5X", RGB(255, 185,   0) },  // UPS
  { "FX", RGB(255, 110,  20) },  // FedEx
};

static const size_t kBrandColorCount =
    sizeof(kBrandColors) / sizeof(kBrandColors[0]);

const AirlineLogo* findLogo(const char* iata) {
  if (!iata || !iata[0]) return nullptr;
  for (size_t i = 0; i < kAirlineLogoCount; i++) {
    if (strcmp(kAirlineLogos[i].iata, iata) == 0) return &kAirlineLogos[i];
  }
  return nullptr;
}

uint16_t airlineColor(const char* iata) {
  if (iata && iata[0]) {
    for (size_t i = 0; i < kBrandColorCount; i++) {
      if (strcmp(kBrandColors[i].iata, iata) == 0) return kBrandColors[i].color;
    }
  }
  return RGB(220, 220, 220);  // unknown carrier / private aircraft
}
