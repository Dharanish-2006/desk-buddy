#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <Preferences.h>
#include <time.h>
#include "config.h"
#ifdef WOKWI_SIM
#include <Adafruit_ILI9341.h>   // the simulator has no ST7789, so it uses this bigger screen
#else
#include <Adafruit_ST7789.h>
#endif
#ifndef SCREEN_ROTATION
#define SCREEN_ROTATION 0       // 2 turns the picture upside down
#endif
#ifndef SCREEN_SPI_MODE
#define SCREEN_SPI_MODE SPI_MODE3   // 7-pin modules (no CS pin) need mode 3
#endif
#ifndef ANNIV_YEAR
#define ANNIV_YEAR 0            // 0 = no days-together count, only countdowns
#endif

// Screen: SCL -> GPIO6, SDA -> GPIO7, DC -> GPIO3, RES -> GPIO10. Touch -> GPIO4.
const int PIN_SCK = 6, PIN_MOSI = 7, PIN_DC = 3, PIN_TOUCH = 4;
const unsigned long HOLD_MS = 600, QUICK_TAP_MS = 700, MENU_IDLE_MS = 10000;
const unsigned long REVEAL_MS = 15000, REMIND_MS = 20000, TIMER_MS = 25UL * 60 * 1000;
const unsigned long WEATHER_EVERY_MS = 10UL * 60 * 1000;

#ifdef WOKWI_SIM
Adafruit_ILI9341 tft(10 /*CS*/, PIN_DC);
const int SCREEN_Y = 40;        // centre the square picture on the 240x320 panel
#else
Adafruit_ST7789 tft(-1 /*no CS pin*/, PIN_DC, 10 /*RES*/);
const int SCREEN_Y = 0;
#endif
// One byte per pixel (a palette number): 57 KB, half of what full colour would need.
GFXcanvas8 gfx(240, 240);

enum Colour : uint8_t { C_BLACK, C_TEXT, C_EYE, C_PINK, C_HEART, C_ANGRY, C_SAD, C_GREY, C_AMBER, C_PANEL, C_BLUSH, C_SMILE, C_STAR };
// 0xRRGGBB to the screen's 16-bit format. (A macro on purpose: a function up here
// would make the Arduino builder declare the others before their types exist.)
#define rgb(c) (uint16_t)((((c) >> 8) & 0xF800) | (((c) >> 5) & 0x07E0) | (((c) >> 3) & 0x001F))
const uint16_t PALETTE[] = { rgb(0x000000), rgb(0xFFE3EC), rgb(0x7FD8FF), rgb(0xFF8FB3), rgb(0xFF5C8A),
  rgb(0xFF6B4A), rgb(0x5B8DEF), rgb(0x8A8F98), rgb(0xFFC857), rgb(0x2A2F3A),
  rgb(0xFB7699), rgb(0xB83565), rgb(0xFFE09B) };

enum Screen { EYES, CLOCK, WEATHER, TIMER, SECRET, DAYS, MENU };
// The one menu: hold to open, tap for the next item, hold to choose it.
enum Item { M_NOTE, M_MISS, M_CALL, M_NOCALL, M_LOVE, M_DAYS, M_CLOCK, M_WEATHER, M_FOCUS, M_CLOSE, M_COUNT };
int menuIndex = 0;
enum Mood { NORMAL, HAPPY, ANGRY, SAD };
Screen screen = EYES;
Mood mood = NORMAL;

// Shared with the network task, guarded by lock
SemaphoreHandle_t lock;
String message = "";
String openText, openArt;  // Snapshot so a sync cannot change an open note.
String art = "";            // 16x16 drawing as hex, 64 characters per frame
long messageId = 0;
bool unread = false;
struct Reply { const char* kind; unsigned long at; };
QueueHandle_t replies;                  // waiting to be sent to the server
const unsigned long REPLY_STALE_MS = 5UL * 60 * 1000;   // too old to still mean anything
volatile long readId = 0;

bool wasDown = false, ignoreRelease = false;
unsigned long downAt = 0, lastTapAt = 0, menuAt = 0, secretAt = 0, remindAt = 0, lastWater = 0, focusStart = 0;
unsigned long lastTouchAt = 0, moodAt = 0, retryAt = 0, screenAt = 0, startupUntil = 0;
int tapCount = 0;
bool reminding = false, timerOn = false;
const char* remindText = "";
Preferences preferences;
struct WeatherCity { const char* name; float latitude; float longitude; };
const WeatherCity WEATHER_CITIES[] = {
  {"Chennai", 13.0827f, 80.2707f}, {"Bengaluru", 12.9716f, 77.5946f},
  {"Mumbai", 19.0760f, 72.8777f}, {"Delhi", 28.6139f, 77.2090f},
  {"Hyderabad", 17.3850f, 78.4867f}, {"Kolkata", 22.5726f, 88.3639f},
  {"Pune", 18.5204f, 73.8567f}, {"Coimbatore", 11.0168f, 76.9558f},
  {"Madurai", 9.9252f, 78.1198f}
};
const size_t WEATHER_CITY_COUNT = sizeof(WEATHER_CITIES) / sizeof(WEATHER_CITIES[0]);
String weatherCity = "Chennai";
String setupPassword;
float temperature = 0, humidity = 0, windSpeed = 0;
int weatherCode = -1;
String weatherText = "Waiting for Wi-Fi";
bool weatherReady = false;
unsigned long weatherUpdatedAt = 0, nextBlinkAt = 0, blinkUntil = 0, nextGazeAt = 0;
int gazeX = 0, gazeY = 0;

String weatherCodeToText(int code) {
  if (code == 0) return "Clear";
  if (code <= 3) return code == 3 ? "Overcast" : "Cloudy";
  if (code <= 48) return "Fog";
  if (code <= 57) return "Drizzle";
  if (code <= 67) return "Rain";
  if (code <= 77) return "Snow";
  if (code <= 82) return "Showers";
  if (code >= 95) return "Storm";
  return "Unknown";
}

int weatherCityIndex(String name) {
  name.toLowerCase();
  for (size_t i = 0; i < WEATHER_CITY_COUNT; ++i) {
    String candidate = WEATHER_CITIES[i].name;
    candidate.toLowerCase();
    if (candidate == name) return (int)i;
  }
  return 0;
}

// ---------- network (separate task, so touch never freezes) ----------
bool request(const char* path, const String* body, String& out) {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure tls;
  tls.setInsecure();   // hobby shortcut: encrypted, but server is not verified
  WiFiClient plain;
  HTTPClient http;
  String url = String(SERVER_URL) + path;
  bool ok = url.startsWith("https") ? http.begin(tls, url) : http.begin(plain, url);
  if (!ok) return false;
  http.setTimeout(8000);
  http.addHeader("Content-Type", "application/json");
  int code = body ? http.POST(*body) : http.GET();
  if (code == 200) out = http.getString();
  http.end();
  return code == 200;
}

void fetchWeather() {
  if (WiFi.status() != WL_CONNECTED) return;
  const WeatherCity& city = WEATHER_CITIES[weatherCityIndex(weatherCity)];
  WiFiClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + String(city.latitude, 4) +
    "&longitude=" + String(city.longitude, 4) +
    "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m";
  if (!http.begin(tls, url)) return;
  http.setTimeout(7000);
  int code = http.GET();
  if (code == HTTP_CODE_OK) {
    JsonDocument doc;
    if (!deserializeJson(doc, http.getString())) {
      JsonObject current = doc["current"];
      xSemaphoreTake(lock, portMAX_DELAY);
      temperature = current["temperature_2m"] | 0.0f;
      humidity = current["relative_humidity_2m"] | 0.0f;
      windSpeed = current["wind_speed_10m"] | 0.0f;
      weatherCode = current["weather_code"] | -1;
      weatherText = weatherCodeToText(weatherCode);
      weatherReady = weatherCode >= 0;
      weatherUpdatedAt = millis();
      xSemaphoreGive(lock);
    }
  }
  http.end();
}

void networkTask(void*) {
  unsigned long lastPoll = 0;
  unsigned long lastWeather = 0;
  for (;;) {
    String res;
    Reply next;
    if (xQueuePeek(replies, &next, 0) == pdTRUE) {
      String b = String("{\"kind\":\"") + next.kind + "\"}";
      if (millis() - next.at > REPLY_STALE_MS || request("/api/device/tap", &b, res)) xQueueReceive(replies, &next, 0);
    }
    if (readId) {
      long id = readId;
      String b = "{\"id\":" + String(id) + "}";
      if (request("/api/device/read", &b, res) && readId == id) readId = 0;
    }
    if (millis() - lastPoll > 15000 || lastPoll == 0) {
      lastPoll = millis();
      JsonDocument doc;
      if (request("/api/device/inbox", nullptr, res) && !deserializeJson(doc, res)) {
        xSemaphoreTake(lock, portMAX_DELAY);
        long id = doc["id"] | 0L;
        if (id != messageId) {
          messageId = id;
          message = String((const char*)(doc["text"] | ""));
          art = String((const char*)(doc["art"] | ""));
          unread = doc["unread"] | false;
        } else if (!(doc["unread"] | false)) {
          unread = false;              // opened on the phone version
        }
        xSemaphoreGive(lock);
      }
    }
    if (WiFi.status() == WL_CONNECTED && (lastWeather == 0 || millis() - lastWeather >= WEATHER_EVERY_MS)) {
      lastWeather = millis();
      fetchWeather();
    }
    vTaskDelay(pdMS_TO_TICKS(200));
  }
}

// ---------- touch ----------
void setMood(Mood next) {
  if (mood != next) { mood = next; moodAt = millis(); }
}

void hide() { screen = EYES; screenAt = millis(); }

void queueReply(const char* kind) {
  Reply r = { kind, millis() };
  xQueueSend(replies, &r, 0);            // drops it only if 4 are already waiting
  setMood(HAPPY);
}

void openNote() {
  screen = SECRET;
  secretAt = millis();
  xSemaphoreTake(lock, portMAX_DELAY);
  openText = message;
  openArt = art;
  if (unread) { unread = false; readId = messageId; }
  xSemaphoreGive(lock);
}

void choose(int item) {
  screen = EYES;
  screenAt = millis();
  switch (item) {
    case M_NOTE:    openNote(); break;
    case M_MISS:    queueReply("miss"); break;
    case M_CALL:    queueReply("call"); break;
    case M_LOVE:    queueReply("love"); break;
    case M_NOCALL:  queueReply("busy"); break;
    case M_DAYS:    screen = DAYS; break;
    case M_CLOCK:   screen = CLOCK; break;
    case M_WEATHER: screen = WEATHER; break;
    case M_FOCUS:
      timerOn = !timerOn;
      focusStart = millis();
      if (timerOn) screen = TIMER;
      break;
  }
}

void onTap() {
  unsigned long now = millis();
  if (reminding) { reminding = false; return; }
  if (screen == MENU) {
    menuIndex = (menuIndex + 1) % M_COUNT;
    menuAt = now;
  } else if (screen == EYES) {
    tapCount = now - lastTapAt < QUICK_TAP_MS ? tapCount + 1 : 1;
    lastTapAt = now;
    setMood(tapCount >= 3 ? ANGRY : HAPPY);
  } else {
    hide();                              // clock, weather and timer go back to the face
  }
}

void onHold() {
  if (reminding) { reminding = false; return; }
  if (screen == MENU) {
    choose(menuIndex);
  } else {
    screen = MENU;
    menuIndex = 0;
    menuAt = millis();
    setMood(NORMAL);
  }
}

void readTouch() {
  bool down = digitalRead(PIN_TOUCH) == HIGH;
  unsigned long now = millis();
  if (down && !wasDown) {
    downAt = now;
    lastTouchAt = now;
    if (screen == SECRET || screen == DAYS) { hide(); ignoreRelease = true; }   // any touch hides
  }
  if (down && !ignoreRelease && now - downAt >= HOLD_MS) {
    onHold();                            // acts while still held, so she knows when to let go
    ignoreRelease = true;
  }
  if (!down && wasDown) {
    if (!ignoreRelease && now - downAt > 30) onTap();
    ignoreRelease = false;
  }
  wasDown = down;
}

// ---------- drawing ----------
// Sends the picture to the screen, only when it changed, so nothing flickers.
void present() {
  static uint32_t shownHash = 0;
  const uint8_t* px = gfx.getBuffer();
  uint32_t hash = 2166136261u;
  for (int i = 0; i < 240 * 240; i++) hash = (hash ^ px[i]) * 16777619u;
  if (hash == shownHash) return;
  shownHash = hash;
  static uint16_t line[240];
  tft.startWrite();
  tft.setAddrWindow(0, SCREEN_Y, 240, 240);
  for (int y = 0; y < 240; y++) {
    for (int x = 0; x < 240; x++) line[x] = PALETTE[px[y * 240 + x]];
    tft.writePixels(line, 240);
  }
  tft.endWrite();
}

// Text centred on the screen; y is the baseline.
void centre(const char* s, int y, uint8_t colour = C_TEXT, const GFXfont* font = &FreeSans12pt7b) {
  int16_t x1, y1;
  uint16_t w, h;
  gfx.setFont(font);
  gfx.setTextColor(colour);
  gfx.getTextBounds(s, 0, y, &x1, &y1, &w, &h);
  gfx.setCursor((240 - (int)w) / 2 - x1, y);
  gfx.print(s);
}

int textWidth(const String& s) {
  int16_t x1, y1;
  uint16_t w, h;
  gfx.getTextBounds(s, 0, 100, &x1, &y1, &w, &h);
  return w;
}

void thickLine(int x0, int y0, int x1, int y1, int r, uint8_t colour) {
  int steps = max(abs(x1 - x0), abs(y1 - y0));
  for (int i = 0; i <= steps; i++)
    gfx.fillCircle(x0 + (x1 - x0) * i / max(steps, 1), y0 + (y1 - y0) * i / max(steps, 1), r, colour);
}

void heart(int x, int y, int r, uint8_t colour = C_HEART) {
  gfx.fillCircle(x - r, y, r, colour);
  gfx.fillCircle(x + r, y, r, colour);
  gfx.fillTriangle(x - 2 * r, y + r / 4, x + 2 * r, y + r / 4, x, y + 2 * r + r / 3, colour);
  gfx.fillRect(x - r, y, 2 * r + 1, r / 2, colour);
}

// Big rounded digits for the clock and timer: "12:45" style, 224 pixels wide.
void bigTime(const char* s, int y, uint8_t colour) {
  // segments a..g, one bit each
  static const uint8_t SEGMENTS[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
  const int W = 44, H = 84, T = 10, R = 4, M = (H - T) / 2;
  int x = 8;
  for (const char* c = s; *c; c++) {
    if (*c == ':') {
      gfx.fillCircle(x + 7, y + 26, 6, colour);
      gfx.fillCircle(x + 7, y + 58, 6, colour);
      x += 22;
      continue;
    }
    uint8_t on = (*c >= '0' && *c <= '9') ? SEGMENTS[*c - '0'] : 0x40;   // anything else is a dash
    if (on & 0x01) gfx.fillRoundRect(x, y, W, T, R, colour);
    if (on & 0x02) gfx.fillRoundRect(x + W - T, y, T, M + T, R, colour);
    if (on & 0x04) gfx.fillRoundRect(x + W - T, y + M, T, H - M, R, colour);
    if (on & 0x08) gfx.fillRoundRect(x, y + H - T, W, T, R, colour);
    if (on & 0x10) gfx.fillRoundRect(x, y + M, T, H - M, R, colour);
    if (on & 0x20) gfx.fillRoundRect(x, y, T, M + T, R, colour);
    if (on & 0x40) gfx.fillRoundRect(x, y + M, W, T, R, colour);
    x += W + 8;
  }
}

// A rounded parabolic stroke. Positive lift makes an arch, negative a smile.
// The face uses the existing indexed canvas, with no extra frame buffers.
void faceCurve(int x, int y, int halfWidth, int lift, int radius, uint8_t colour) {
  int square = halfWidth * halfWidth;
  for (int dx = -halfWidth; dx <= halfWidth; dx++) {
    int dy = (abs(lift) * (square - dx * dx) + square / 2) / square;
    gfx.fillCircle(x + dx, y + (lift > 0 ? -dy : dy), radius, colour);
  }
}

void blush(int x, int y) {
  gfx.fillEllipse(x, y, 19, 10, C_BLUSH);
  for (int i = -1; i <= 1; i++)
    thickLine(x + 8 * i - 2, y + 3, x + 8 * i + 2, y - 3, 1, C_TEXT);
}

void twinkle(int x, int y, int r) {
  for (int i = -r; i <= r; ++i) {
    int w = (r - abs(i)) * (r - abs(i)) * 3 / (4 * r);
    gfx.drawFastHLine(x - w, y + i, 2 * w + 1, C_STAR);
  }
}

void drawHappy(unsigned long age) {
  // The face springs up once on touch, then gently bobs with the heart.
  float phase = (age % 1600) * (2 * PI / 1600);
  int dy = lroundf(3 * cosf(phase));
  if (age < 400) dy -= lroundf(10 * sinf(PI * age / 400));
  for (int side : {-1, 1}) {
    faceCurve(120 + side * 56, 119 + dy, 25, 24, 7, C_TEXT);
    blush(120 + side * 75, 142 + dy);
    twinkle(120 + side * 85, 64 + dy, 10 + lroundf(side * 3 * sinf(phase)));
  }
  // Open smile with a curved tongue and a soft lip.
  gfx.fillEllipse(120, 140 + dy, 21, 22, C_SMILE);
  gfx.fillRect(98, 117 + dy, 45, 21, C_BLACK);
  gfx.fillEllipse(120, 154 + dy, 13, 7, C_PINK);
  faceCurve(120, 135 + dy, 21, -5, 3, C_TEXT);
  int r = 10 + lroundf(1.5f * sinf(2 * phase));
  heart(120, 43 - dy, r);
  gfx.fillCircle(120 - r, 40 - dy, 3, C_TEXT);
}

void drawEyes() {
  unsigned long now = millis();
  if (mood == HAPPY) {
    drawHappy(now - moodAt);
    return;
  }
  if (!nextBlinkAt) nextBlinkAt = now + 1800;
  if (now >= nextBlinkAt) {
    blinkUntil = now + 125;
    nextBlinkAt = now + 2600 + (esp_random() % 2600);
  }
  if (now >= nextGazeAt) {              // pick somewhere new to look: any of 9 directions
    gazeX = (int)(esp_random() % 3) - 1;
    gazeY = (int)(esp_random() % 3) - 1;
    nextGazeAt = now + 700 + (esp_random() % 1500);
  }
  // Glide there over a few frames. The whole eyes shift a little and the pupils go further.
  static float lookX = 0, lookY = 0;
  lookX += (gazeX - lookX) * 0.45f;
  lookY += (gazeY - lookY) * 0.45f;
  int ex = lroundf(lookX * 12), ey = lroundf(lookY * 10);
  bool moody = mood != NORMAL;
  uint8_t colour = mood == ANGRY ? C_ANGRY : mood == SAD ? C_SAD : C_EYE;
  int px = lroundf(lookX * (moody ? 6 : 12));
  int py = lroundf(lookY * (moody ? 4 : 14)) + (mood == SAD ? 12 : 0);
  for (int side : {-1, 1}) {
    int x = 120 + side * 53 + ex, y = 105 + ey;
    if (now < blinkUntil) {
      faceCurve(x, y, 28, -4, 4, colour);
      continue;
    }
    gfx.fillRoundRect(x - 34, y - 42, 69, 85, 31, colour);
    gfx.fillCircle(x + px, y + py, 19, C_BLACK);
    gfx.fillCircle(x + px - 6, y + py - 7, 6, C_TEXT);
    gfx.fillCircle(x + px + 7, y + py + 5, 3, C_TEXT);
    if (moody) {
      int tilt = (mood == ANGRY ? side : -side) * 34;
      gfx.fillTriangle(x - tilt, y - 43, x + tilt, y - 43, x - tilt, y, C_BLACK);
    }
  }
  if (!moody) {
    blush(45 + ex, 164 + ey);
    blush(195 + ex, 164 + ey);
    faceCurve(111 + ex, 153 + ey, 9, -7, 3, C_TEXT);
    faceCurve(129 + ex, 153 + ey, 9, -7, 3, C_TEXT);
  } else {
    faceCurve(120 + ex, 168 + ey, 14, 8, 3, colour);
  }
}

void weatherIcon(int code, int x, int y) {
  if (code <= 1) {                       // sun
    for (int i = 0; i < 8; i++) {
      float a = i * PI / 4;
      thickLine(x + cos(a) * 20, y + sin(a) * 20, x + cos(a) * 27, y + sin(a) * 27, 2, C_AMBER);
    }
    gfx.fillCircle(x, y, 14, C_AMBER);
    return;
  }
  gfx.fillCircle(x - 14, y + 4, 13, C_GREY);
  gfx.fillCircle(x + 3, y - 4, 19, C_GREY);
  gfx.fillCircle(x + 20, y + 5, 12, C_GREY);
  gfx.fillRect(x - 14, y + 5, 35, 13, C_GREY);
  if (code >= 51)                        // drizzle, rain, snow or storm
    for (int i = -1; i <= 1; i++) thickLine(x + i * 15 + 3, y + 23, x + i * 15 - 2, y + 31, 2, code >= 95 ? C_AMBER : C_EYE);
}

void drawWeather() {
  centre("WEATHER", 28, C_GREY, &FreeSans9pt7b);
  if (WiFi.status() != WL_CONNECTED) {
    centre("OFFLINE", 118, C_ANGRY, &FreeSansBold18pt7b);
    centre("No internet", 160, C_GREY);
    return;
  }
  xSemaphoreTake(lock, portMAX_DELAY);   // the network task writes these
  bool ready = weatherReady;
  float t = temperature, h = humidity, w = windSpeed;
  int code = weatherCode;
  String sky = weatherText;
  xSemaphoreGive(lock);
  if (!ready) {
    centre("Loading...", 124);
    return;
  }
  char temp[16], humid[24], wind[24];
  snprintf(temp, sizeof(temp), "%.1f C", t);
  snprintf(humid, sizeof(humid), "Humidity %.0f%%", h);
  snprintf(wind, sizeof(wind), "Wind %.0f km/h", w);
  weatherIcon(code, 120, 68);
  centre(temp, 138, C_TEXT, &FreeSansBold18pt7b);
  centre(sky.c_str(), 170, C_AMBER);
  centre(humid, 200, C_GREY, &FreeSans9pt7b);
  centre(wind, 224, C_GREY, &FreeSans9pt7b);
}

// Word-wraps to the screen width, 6 lines a page. Longer notes turn the page every 4 seconds.
void wrapped(const String& text, unsigned long elapsed) {
  const int MAX_LINES = 36, PER_PAGE = 6, WIDTH = 220;
  static String lines[MAX_LINES];
  gfx.setFont(&FreeSans12pt7b);
  String rest = text;
  int count = 0;
  while (count < MAX_LINES && rest.length()) {
    int fit = 1;                                      // characters that fit on this line
    while (fit < (int)rest.length() && textWidth(rest.substring(0, fit + 1)) <= WIDTH) fit++;
    int cut = fit;
    if (cut < (int)rest.length()) {
      int space = rest.lastIndexOf(' ', fit);
      if (space > 0) cut = space;
    }
    lines[count++] = rest.substring(0, cut);
    rest = rest.substring(cut);
    rest.trim();
  }
  int pages = (count + PER_PAGE - 1) / PER_PAGE;
  int first = pages > 1 ? (int)((elapsed / 4000) % pages) * PER_PAGE : 0;
  for (int i = 0; i < PER_PAGE && first + i < count; i++) centre(lines[first + i].c_str(), 78 + i * 29);
}

// Draws the current 16x16 frame scaled 11x in the middle of the screen.
void drawArt(const String& art) {
  int frames = art.length() / 64;
  if (frames < 1) return;
  int start = ((millis() / 400) % frames) * 64;
  for (int y = 0; y < 16; y++) {
    uint16_t row = strtoul(art.substring(start + y * 4, start + y * 4 + 4).c_str(), nullptr, 16);
    for (int x = 0; x < 16; x++)
      if (row & (0x8000 >> x)) gfx.fillRect(32 + x * 11, 32 + y * 11, 11, 11, C_HEART);
  }
}

// All items at once, the chosen one highlighted.
void drawMenu() {
  const char* labels[M_COUNT] = { unread ? "Note *" : "Note", "Miss you", "Call me", "Don't call me",
    "Love you", "Our days", "Clock", "Weather", timerOn ? "Stop focus" : "Focus", "Close" };
  for (int i = 0; i < M_COUNT; i++) {
    int top = 1 + i * 21;
    bool chosen = i == menuIndex;
    if (chosen) gfx.fillRoundRect(24, top, 192, 21, 8, C_PINK);
    centre(labels[i], top + 16, chosen ? C_BLACK : C_TEXT, &FreeSans9pt7b);
  }
  centre("tap: next   hold: ok", 235, C_GREY, &FreeSans9pt7b);
}

void drawClock(const tm& t, bool synced) {
  char hm[6] = "--:--", date[20] = "connecting...";
  if (synced) {
    strftime(hm, sizeof hm, "%H:%M", &t);
    strftime(date, sizeof date, "%a %d %b", &t);
  }
  if (WiFi.status() != WL_CONNECTED) centre("Offline", 32, C_GREY, &FreeSans9pt7b);
  bigTime(hm, 62, C_TEXT);
  centre(date, 190, C_EYE);
  if (unread) gfx.fillCircle(233, 233, 2, C_PINK);   // the only hint: one tiny dot
}

void drawSecret(const tm& t, bool synced) {
  int beat = (millis() / 400) % 2;
  unsigned long shown = millis() - secretAt;
  bool anniv = synced && ANNIV_YEAR > 0 && t.tm_mon + 1 == ANNIV_MONTH && t.tm_mday == ANNIV_DAY;
  bool bday  = synced && t.tm_mon + 1 == BDAY_MONTH && t.tm_mday == BDAY_DAY;
  if (shown < 3000) {
    heart(120, 80, 36 + beat * 6);
    if (anniv) centre("Happy anniversary", 218, C_PINK);
    else if (bday) centre("Happy birthday", 218, C_PINK);
    else if (synced && t.tm_mon == 1 && t.tm_mday == 14)
      centre("Happy Valentine's Day", 214, C_PINK, &FreeSans9pt7b);
    return;
  }
  if (openArt.length() && (!openText.length() || shown < 7000)) {
    drawArt(openArt);
  } else {
    heart(120, 24, 10 + beat * 2);
    wrapped(openText.length() ? openText : String("Missing you"), shown - (openArt.length() ? 7000 : 3000));
  }
}

// Whole days from today to the next month/day (0 = today).
int daysUntil(const tm& t, int month, int day) {
  tm from = {}, to = {};
  from.tm_year = to.tm_year = t.tm_year;
  from.tm_mon = t.tm_mon; from.tm_mday = t.tm_mday;
  to.tm_mon = month - 1; to.tm_mday = day;
  from.tm_hour = to.tm_hour = 12;
  time_t a = mktime(&from), b = mktime(&to);
  if (b < a) { to.tm_year++; to.tm_mon = month - 1; to.tm_mday = day; b = mktime(&to); }
  return (int)((b - a + 43200) / 86400);
}

void drawDays(const tm& t, bool synced) {
  if (!synced) { centre("Waiting for time", 124); return; }
  char line[24];
  heart(120, 34, 11);
  if (ANNIV_YEAR > 0) {
    tm start = {}, today = {};
    start.tm_year = ANNIV_YEAR - 1900; start.tm_mon = ANNIV_MONTH - 1; start.tm_mday = ANNIV_DAY;
    today.tm_year = t.tm_year; today.tm_mon = t.tm_mon; today.tm_mday = t.tm_mday;
    start.tm_hour = today.tm_hour = 12;
    long days = (long)((mktime(&today) - mktime(&start)) / 86400);
    snprintf(line, sizeof line, "%ld", days < 0 ? 0L : days);
    centre(line, 96, C_PINK, &FreeSansBold18pt7b);
    centre("days of us", 124, C_PINK);
  }
  snprintf(line, sizeof line, "Anniversary in %dd", daysUntil(t, ANNIV_MONTH, ANNIV_DAY));
  centre(line, 164);
  snprintf(line, sizeof line, "Birthday in %dd", daysUntil(t, BDAY_MONTH, BDAY_DAY));
  centre(line, 200, C_AMBER);
}

void draw() {
  tm t = {};
  bool synced = getLocalTime(&t, 0);
  unsigned long now = millis();
  if ((screen == CLOCK || screen == WEATHER) && now - screenAt >= 10000) {
    screen = EYES;
    screenAt = now;
    setMood(NORMAL);
  }

  if (now - lastWater >= WATER_EVERY_MIN * 60000UL) {
    lastWater = now;
    if (synced && t.tm_hour >= 9 && t.tm_hour < 21 && screen != SECRET) {
      reminding = true; remindAt = now; remindText = "Drink water";
    }
  }
  if (timerOn && now - focusStart >= TIMER_MS) {
    timerOn = false;
    reminding = true; remindAt = now; remindText = "Take a break";
    hide();
  }
  if (reminding && now - remindAt > REMIND_MS) reminding = false;
  if (screen == SECRET && now - secretAt > REVEAL_MS) hide();
  if (screen == DAYS && now - screenAt >= 10000) hide();
  if (screen == MENU && now - menuAt >= MENU_IDLE_MS) hide();
  if (screen == EYES) {
    if ((mood == HAPPY || mood == ANGRY) && now - moodAt >= 5000) setMood(NORMAL);
    else if (mood == SAD && now - moodAt >= 20000) { setMood(NORMAL); lastTouchAt = now; }
    else if (mood == NORMAL && now - lastTouchAt >= 60000) setMood(SAD);
  }

  gfx.fillScreen(C_BLACK);
  if (screen == EYES && startupUntil && now < startupUntil) {
    centre("DESK BUDDY", 118, C_EYE, &FreeSansBold18pt7b);
    centre("your little companion", 154, C_GREY, &FreeSans9pt7b);
  } else if (screen == SECRET) drawSecret(t, synced);
  else if (screen == DAYS) drawDays(t, synced);
  else if (screen == MENU && !reminding) drawMenu();
  else if (reminding) {
    gfx.fillCircle(120, 80, 22, C_AMBER);
    centre(remindText, 150, C_TEXT, &FreeSansBold18pt7b);
  } else if (screen == EYES) drawEyes();
  else if (screen == TIMER) {
    unsigned long left = timerOn ? (TIMER_MS - (now - focusStart)) / 1000 : TIMER_MS / 1000;
    char s[8];
    snprintf(s, sizeof s, "%02lu:%02lu", left / 60, left % 60);
    bigTime(s, 62, C_AMBER);
    centre(timerOn ? "focus" : "done", 190, C_GREY);
  } else if (screen == WEATHER) drawWeather();
  else drawClock(t, synced);
  present();
}

void setup() {
  pinMode(PIN_TOUCH, INPUT_PULLDOWN);   // pulldown lets a plain button stand in for the TTP223
  preferences.begin("desk-buddy", false);
  weatherCity = preferences.getString("city", "Chennai");
  setupPassword = preferences.getString("setupPass", "");
  if (setupPassword.length() != 12) {
    const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    setupPassword = "";
    for (int i = 0; i < 12; ++i) setupPassword += alphabet[esp_random() % (sizeof(alphabet) - 1)];
    preferences.putString("setupPass", setupPassword);
  }
  SPI.begin(PIN_SCK, -1, PIN_MOSI, -1);   // first, or the default pins would take the touch pin
#ifdef WOKWI_SIM
  tft.begin();
#else
  tft.init(240, 240, SCREEN_SPI_MODE);
  tft.setSPISpeed(40000000);
#endif
  tft.setRotation(SCREEN_ROTATION);
  tft.fillScreen(0);
  gfx.setTextWrap(false);
  gfx.fillScreen(C_BLACK);
  centre("SEARCHING...", 112);
  centre("saved Wi-Fi", 148, C_GREY);
  present();

#ifdef WOKWI_SIM
  WiFi.begin("Wokwi-GUEST", "", 6);   // the simulator cannot open the setup hotspot
#else
  WiFiManager wm;
  wm.setConfigPortalTimeout(180);
  wm.setConnectTimeout(20);
  WiFiManagerParameter cityParam("city", "Weather city", weatherCity.c_str(), 24);
  wm.addParameter(&cityParam);
  const char* locationUi = R"html(
<script>
document.addEventListener('DOMContentLoaded',function(){
  var input=document.querySelector('input[name="city"]');
  if(!input)return;
  var cities=[
    {name:'Chennai',lat:13.0827,lon:80.2707},{name:'Bengaluru',lat:12.9716,lon:77.5946},
    {name:'Mumbai',lat:19.0760,lon:72.8777},{name:'Delhi',lat:28.6139,lon:77.2090},
    {name:'Hyderabad',lat:17.3850,lon:78.4867},{name:'Kolkata',lat:22.5726,lon:88.3639},
    {name:'Pune',lat:18.5204,lon:73.8567},{name:'Coimbatore',lat:11.0168,lon:76.9558},
    {name:'Madurai',lat:9.9252,lon:78.1198}
  ];
  var select=document.createElement('select');select.name='city';
  cities.forEach(function(c){var option=document.createElement('option');option.value=c.name;option.textContent=c.name;select.appendChild(option);});
  select.value=input.value;input.removeAttribute('name');input.hidden=true;input.after(select);
  var button=document.createElement('button');
  button.type='button';button.textContent='Detect my location';
  button.style='display:block;width:100%;padding:12px;margin:8px 0;background:#526ee8;color:white;border:0;border-radius:8px;font-size:16px';
  var status=document.createElement('p');status.textContent='Choose your nearest city or detect it from this phone.';
  status.style='font-size:13px';
  select.parentNode.insertBefore(button,select);
  button.after(status);
  button.onclick=function(){
    if(!navigator.geolocation){status.textContent='Location is unavailable. Enter coordinates manually.';return;}
    status.textContent='Requesting location permission...';
    navigator.geolocation.getCurrentPosition(function(p){
      function distance(c){var rad=Math.PI/180,a=p.coords.latitude,b=p.coords.longitude;var dlat=(c.lat-a)*rad,dlon=(c.lon-b)*rad;var h=Math.sin(dlat/2)**2+Math.cos(a*rad)*Math.cos(c.lat*rad)*Math.sin(dlon/2)**2;return 6371*2*Math.atan2(Math.sqrt(h),Math.sqrt(1-h));}
      cities.sort(function(a,b){return distance(a)-distance(b);});select.value=cities[0].name;
      status.textContent='Nearest supported city selected: '+cities[0].name+'. Your exact location stays on this phone.';
    },function(){status.textContent='Could not detect location. Enter coordinates manually.';},{timeout:12000,maximumAge:300000});
  };
});
</script>
)html";
  wm.setCustomHeadElement(locationUi);
  wm.setAPCallback([](WiFiManager*) {
    gfx.fillScreen(C_BLACK);
    centre("WI-FI SETUP", 44, C_EYE, &FreeSansBold18pt7b);
    centre("DeskBuddy-Setup", 100);
    centre(setupPassword.c_str(), 140, C_AMBER);
    centre("Open 192.168.4.1", 196, C_GREY);
    present();
  });
  if (!wm.getWiFiIsSaved()) {
    wm.autoConnect("DeskBuddy-Setup", setupPassword.c_str());
  } else {
    // A known network that is down must not hold the bot on the setup screen.
    wm.setEnableConfigPortal(false);
    if (!wm.autoConnect()) {
      gfx.fillScreen(C_BLACK);
      centre("NO WI-FI", 112, C_ANGRY, &FreeSansBold18pt7b);
      centre("touch for setup", 156, C_GREY);
      present();
      bool wantSetup = false;
      for (unsigned long from = millis(); !wantSetup && millis() - from < 8000; delay(20))
        wantSetup = digitalRead(PIN_TOUCH) == HIGH;
      if (wantSetup) {
        wm.setEnableConfigPortal(true);
        wm.startConfigPortal("DeskBuddy-Setup", setupPassword.c_str());
      }
      if (WiFi.status() != WL_CONNECTED) WiFi.begin();   // keep trying the saved network
    }
  }
  if (cityParam.getValue()[0]) {
    weatherCity = WEATHER_CITIES[weatherCityIndex(cityParam.getValue())].name;
    preferences.putString("city", weatherCity);
  }

#endif

  configTime(19800, 0, "pool.ntp.org", "time.google.com");   // IST
  lock = xSemaphoreCreateMutex();
  replies = xQueueCreate(4, sizeof(Reply));
  xTaskCreate(networkTask, "net", 8192, nullptr, 1, nullptr);
  lastTouchAt = millis();
  startupUntil = millis() + 3000;
}

void loop() {
  static unsigned long lastDraw = 0;
  readTouch();
  if (WiFi.status() != WL_CONNECTED && millis() - retryAt > 60000) {
    retryAt = millis();
    WiFi.reconnect();
  }
  // Drawn twice as often while the eyes show, so they move smoothly.
  if (millis() - lastDraw > (screen == EYES ? 50 : 100)) { lastDraw = millis(); draw(); }
  delay(5);
}
