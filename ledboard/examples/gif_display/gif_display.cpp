// ----------------------------------------------------------------------------
// Previous firmware: fetches a GIF encoded as "0xXX, 0xXX, ..." hex text from
// GitHub and plays it on the HUB75 panel.
//
// Kept for reference after the panel was repurposed as a flight tracker. This
// file is outside src/ so PlatformIO does not compile it. To go back to it,
// move it to src/main.cpp, restore the AnimatedGIF dependency in
// platformio.ini, and remove the tracker sources.
// ----------------------------------------------------------------------------

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <AnimatedGIF.h>

// ----------------------------
// WiFi credentials
// ----------------------------
const char* WIFI_SSID = "your-ssid";
const char* WIFI_PASSWORD = "your-password";

const char* FILE_URL = "https://raw.githubusercontent.com/kensac/esp32-images/refs/heads/main/test.txt";

// --------------------------------
// -------   Matrix Config   ------
// --------------------------------
const int panelResX = 64;
const int panelResY = 64;
const int panel_chain = 1;

MatrixPanel_I2S_DMA *dma_display = nullptr;
AnimatedGIF gif;

uint8_t* gifBuffer = nullptr;
size_t gifSize = 0;
size_t gifCapacity = 0;
const size_t GIF_BUFFER_BYTES = 120 * 1024;  // pre-allocate before TLS fragments heap

void displaySetup() {
  HUB75_I2S_CFG mxconfig(panelResX, panelResY, panel_chain);
  mxconfig.gpio.e = 18;
  mxconfig.clkphase = false;

  dma_display = new MatrixPanel_I2S_DMA(mxconfig);
  dma_display->begin();
  dma_display->setBrightness8(128);
  dma_display->clearScreen();
}

void showStatus(const char* msg, uint16_t color) {
  dma_display->clearScreen();
  dma_display->setTextSize(1);
  dma_display->setTextWrap(true);
  dma_display->setTextColor(color);
  dma_display->setCursor(0, 0);
  dma_display->print(msg);
}

void connectWiFi() {
  showStatus("WiFi...", dma_display->color565(255, 255, 0));

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("Connected: ");
  Serial.println(WiFi.localIP());
}

static inline int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Parse stream of "0xXX, 0xXX, ..." bytes into gifBuffer.
enum ParseState { SEEK_ZERO, SEEK_X, READ_DIGITS };

bool fetchGif() {
  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(20000);

  HTTPClient http;
  http.setTimeout(20000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  Serial.printf("GET %s\n", FILE_URL);
  if (!http.begin(client, FILE_URL)) {
    Serial.println("http.begin failed");
    return false;
  }

  int code = http.GET();
  Serial.printf("HTTP %d\n", code);
  if (code != HTTP_CODE_OK) {
    Serial.printf("Error: %s\n", http.errorToString(code).c_str());
    http.end();
    return false;
  }

  int contentLen = http.getSize();
  Serial.printf("Content-Length: %d\n", contentLen);
  Serial.printf("Free heap: %u, max block: %u\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap());

  if (!gifBuffer) {
    Serial.println("GIF buffer not pre-allocated");
    http.end();
    return false;
  }
  size_t capacity = gifCapacity;

  WiFiClient* stream = http.getStreamPtr();

  ParseState state = SEEK_ZERO;
  uint32_t value = 0;
  int digits = 0;
  gifSize = 0;
  unsigned long lastData = millis();

  uint8_t buf[512];
  while (true) {
    size_t avail = stream->available();
    if (avail == 0) {
      if (!http.connected()) break;
      if (millis() - lastData > 15000) {
        Serial.println("Stream timeout");
        break;
      }
      delay(1);
      continue;
    }
    lastData = millis();

    int toRead = avail > sizeof(buf) ? sizeof(buf) : avail;
    int n = stream->readBytes(buf, toRead);
    for (int i = 0; i < n; i++) {
      char c = (char)buf[i];
      switch (state) {
        case SEEK_ZERO:
          if (c == '0') state = SEEK_X;
          break;
        case SEEK_X:
          if (c == 'x' || c == 'X') {
            state = READ_DIGITS;
            value = 0;
            digits = 0;
          } else if (c != '0') {
            state = SEEK_ZERO;
          }
          break;
        case READ_DIGITS: {
          int h = hexVal(c);
          if (h >= 0 && digits < 2) {
            value = (value << 4) | h;
            digits++;
          } else {
            if (digits > 0 && gifSize < capacity) {
              gifBuffer[gifSize++] = (uint8_t)(value & 0xFF);
            }
            state = (c == '0') ? SEEK_X : SEEK_ZERO;
          }
          break;
        }
      }
    }
  }
  if (state == READ_DIGITS && digits > 0) {
    if (gifSize < capacity) gifBuffer[gifSize++] = (uint8_t)(value & 0xFF);
  }

  http.end();
  Serial.printf("Parsed %u bytes of GIF data\n", (unsigned)gifSize);
  return gifSize > 0;
}

// --- GIF draw callback (from bitbank2/AnimatedGIF example) ---
void GIFDraw(GIFDRAW *pDraw) {
  uint8_t *s;
  uint16_t *d, *usPalette, usTemp[320];
  int x, y;

  usPalette = pDraw->pPalette;
  y = pDraw->iY + pDraw->y;

  s = pDraw->pPixels;
  if (pDraw->ucDisposalMethod == 2) {
    for (x = 0; x < pDraw->iWidth; x++) {
      if (s[x] == pDraw->ucTransparent) s[x] = pDraw->ucBackground;
    }
    pDraw->ucHasTransparency = 0;
  }

  if (pDraw->ucHasTransparency) {
    uint8_t *pEnd, c, ucTransparent = pDraw->ucTransparent;
    int iCount;
    pEnd = s + pDraw->iWidth;
    x = 0;
    iCount = 0;
    while (x < pDraw->iWidth) {
      c = ucTransparent - 1;
      d = usTemp;
      while (c != ucTransparent && s < pEnd) {
        c = *s++;
        if (c == ucTransparent) {
          s--;
        } else {
          *d++ = usPalette[c];
          iCount++;
        }
      }
      if (iCount) {
        for (int xo = 0; xo < iCount; xo++) {
          dma_display->drawPixel(x + xo, y, usTemp[xo]);
        }
        x += iCount;
        iCount = 0;
      }
      c = ucTransparent;
      while (c == ucTransparent && s < pEnd) {
        c = *s++;
        if (c == ucTransparent) iCount++;
        else s--;
      }
      if (iCount) {
        x += iCount;
        iCount = 0;
      }
    }
  } else {
    s = pDraw->pPixels;
    for (x = 0; x < pDraw->iWidth; x++) {
      dma_display->drawPixel(x, y, usPalette[*s++]);
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);

  // Allocate GIF buffer BEFORE WiFi/TLS to avoid heap fragmentation.
  gifBuffer = (uint8_t*)malloc(GIF_BUFFER_BYTES);
  if (!gifBuffer) {
    Serial.printf("Pre-alloc of %u bytes failed (free=%u, max block=%u)\n",
                  (unsigned)GIF_BUFFER_BYTES, ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  } else {
    gifCapacity = GIF_BUFFER_BYTES;
    Serial.printf("Pre-allocated %u bytes for GIF\n", (unsigned)GIF_BUFFER_BYTES);
  }

  displaySetup();
  connectWiFi();

  if (!fetchGif()) {
    showStatus("Fetch failed", dma_display->color565(255, 0, 0));
    return;
  }

  gif.begin(LITTLE_ENDIAN_PIXELS);
}

void loop() {
  if (!gifBuffer || gifSize == 0) {
    delay(1000);
    return;
  }

  if (gif.open(gifBuffer, gifSize, GIFDraw)) {
    Serial.printf("GIF opened: %d x %d\n", gif.getCanvasWidth(), gif.getCanvasHeight());
    while (gif.playFrame(true, NULL)) {
    }
    gif.close();
  } else {
    Serial.printf("gif.open failed: %d\n", gif.getLastError());
    delay(2000);
  }
}
