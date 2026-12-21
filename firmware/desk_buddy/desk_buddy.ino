#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <U8g2lib.h>
#include <time.h>
#include "config.h"

const int PIN_SDA = 5, PIN_SCL = 6, PIN_TOUCH = 4;
const unsigned long LONG_MS = 600, HIDE_HOLD_MS = 5000, GAP_MS = 700;
const unsigned long REVEAL_MS = 15000, REMIND_MS = 20000, TIMER_MS = 25UL * 60 * 1000;

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, PIN_SCL, PIN_SDA);

enum Screen { EYES, CLOCK, TIMER, SECRET };
enum Mood { NORMAL, HAPPY, ANGRY, SAD };
Screen screen = EYES;
Mood mood = NORMAL;

// Shared with the network task, guarded by lock
SemaphoreHandle_t lock;
String message = "";
long messageId = 0;
bool unread = false;
volatile bool sendTap = false;
volatile long readId = 0;

String pattern = "";
bool wasDown = false, ignoreRelease = false;
unsigned long downAt = 0, upAt = 0, secretAt = 0, remindAt = 0, lastWater = 0, focusStart = 0;
unsigned long lastTouchAt = 0, moodAt = 0, retryAt = 0;
bool reminding = false, timerOn = false;
const char* remindText = "";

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
  http.addHeader("x-key", DEVICE_KEY);
  http.addHeader("Content-Type", "application/json");
  int code = body ? http.POST(*body) : http.GET();
  if (code == 200) out = http.getString();
  http.end();
  return code == 200;
}

void networkTask(void*) {
  unsigned long lastPoll = 0;
  for (;;) {
    String res;
    if (sendTap) {
      String b = "{}";
      if (request("/api/device/tap", &b, res)) sendTap = false;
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
          unread = doc["unread"] | false;
        }
        xSemaphoreGive(lock);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(200));
  }
}

// ---------- touch ----------
void setMood(Mood next) {
  if (mood != next) { mood = next; moodAt = millis(); }
}

void hide() { screen = EYES; pattern = ""; }

void handlePattern(const String& p) {
  if (reminding) { reminding = false; return; }
  if (p == SECRET_PATTERN) {
    screen = SECRET;
    secretAt = millis();
    xSemaphoreTake(lock, portMAX_DELAY);
    if (unread) { unread = false; readId = messageId; }
    xSemaphoreGive(lock);
  } else if (p == "SS") {
    sendTap = true;                      // silent "thinking of you"
    if (screen == EYES) setMood(HAPPY);
  } else if (p == "SSS" && screen == EYES) {
    setMood(ANGRY);
  } else if (p == "S") {
    if (screen == EYES) setMood(HAPPY);
    else if (screen == CLOCK) screen = TIMER;
    else if (screen == TIMER) screen = CLOCK;
  } else if (p == "L" && screen == TIMER) {
    timerOn = !timerOn;
    focusStart = millis();
  } else if (p == "L" && screen == EYES) {
    screen = CLOCK;
    setMood(NORMAL);
  }
}

void readTouch() {
  bool down = digitalRead(PIN_TOUCH) == HIGH;
  unsigned long now = millis();
  if (down && !wasDown) {
    downAt = now;
    lastTouchAt = now;
    if (screen == SECRET) { hide(); ignoreRelease = true; }   // any touch hides
  }
  if (down && !ignoreRelease && now - downAt >= HIDE_HOLD_MS) {
    hide();
    ignoreRelease = true;
  }
  if (!down && wasDown) {
    if (!ignoreRelease && now - downAt > 30) {
      pattern += (now - downAt >= LONG_MS) ? 'L' : 'S';
      upAt = now;
    }
    ignoreRelease = false;
  }
  if (!down && pattern.length() && now - upAt > GAP_MS) {
    handlePattern(pattern);
    pattern = "";
  }
  wasDown = down;
}

// ---------- drawing ----------
void centre(const char* s, int y) {
  oled.drawStr((128 - oled.getStrWidth(s)) / 2, y, s);
}

void heart(int x, int y, int r) {
  oled.drawDisc(x - r, y, r);
  oled.drawDisc(x + r, y, r);
  oled.drawTriangle(x - 2 * r, y + 1, x + 2 * r + 1, y + 1, x, y + 2 * r + 2);
}

void drawEyes() {
  oled.setFont(u8g2_font_6x10_tr);
  if (mood == HAPPY) {
    oled.drawLine(27, 30, 43, 22); oled.drawLine(43, 22, 59, 30);
    oled.drawLine(69, 30, 85, 22); oled.drawLine(85, 22, 101, 30);
  } else {
    int y = mood == SAD ? 25 : 16;
    oled.drawRBox(18, y, 40, 28, 8); oled.drawRBox(70, y, 40, 28, 8);
    int pupilY = mood == SAD ? 38 : 30;
    oled.setDrawColor(0); oled.drawDisc(38, pupilY, 6); oled.drawDisc(90, pupilY, 6); oled.setDrawColor(1);
    if (mood == ANGRY) {
      oled.drawLine(18, 15, 55, 23); oled.drawLine(109, 15, 72, 23);
    } else if (mood == SAD) {
      oled.drawLine(18, 17, 55, 27); oled.drawLine(109, 17, 72, 27);
    }
  }
  oled.setFont(u8g2_font_5x8_tr);
  const char* face = mood == HAPPY ? "Happy" : mood == ANGRY ? "Angry" : mood == SAD ? "Sad" : "Normal";
  String status = String(face) + "  " + (WiFi.status() == WL_CONNECTED ? "Online" : "Offline");
  centre(status.c_str(), 62);
}

void wrapped(const String& text) {       // ASCII text, 21 characters a line
  String rest = text;
  for (int line = 0; line < 4 && rest.length(); line++) {
    int cut = rest.length();
    if (cut > 21) {
      cut = rest.lastIndexOf(' ', 21);
      if (cut <= 0) cut = 21;
    }
    oled.drawStr(0, 26 + line * 12, rest.substring(0, cut).c_str());
    rest = rest.substring(cut);
    rest.trim();
  }
}

void drawClock(const tm& t, bool synced) {
  char hm[6] = "--:--", date[20] = "connecting...";
  if (synced) {
    strftime(hm, sizeof hm, "%H:%M", &t);
    strftime(date, sizeof date, "%a %d %b", &t);
  }
  oled.setFont(u8g2_font_logisoso32_tn);
  centre(hm, 40);
  oled.setFont(u8g2_font_6x10_tr);
  centre(date, 58);
  if (unread) oled.drawPixel(127, 63);   // the only hint: one tiny dot
}

void drawSecret(const tm& t, bool synced) {
  oled.setFont(u8g2_font_6x10_tr);
  int beat = (millis() / 400) % 2;
  unsigned long shown = millis() - secretAt;
  bool anniv = synced && t.tm_mon + 1 == ANNIV_MONTH && t.tm_mday == ANNIV_DAY;
  bool bday  = synced && t.tm_mon + 1 == BDAY_MONTH && t.tm_mday == BDAY_DAY;
  if (shown < 3000) {
    heart(64, 24, 10 + beat * 2);
    if (anniv) centre("Happy anniversary", 62);
    else if (bday) centre("Happy birthday", 62);
    return;
  }
  heart(64, 4, 3 + beat);
  xSemaphoreTake(lock, portMAX_DELAY);
  wrapped(message.length() ? message : String("Missing you"));
  xSemaphoreGive(lock);
}

void draw() {
  tm t = {};
  bool synced = getLocalTime(&t, 0);
  unsigned long now = millis();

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
  if (screen == EYES) {
    if ((mood == HAPPY || mood == ANGRY) && now - moodAt >= 5000) setMood(NORMAL);
    else if (mood == SAD && now - moodAt >= 20000) setMood(NORMAL);
    else if (mood == NORMAL && now - lastTouchAt >= 60000) setMood(SAD);
  }

  oled.clearBuffer();
  if (screen == SECRET) drawSecret(t, synced);
  else if (reminding) {
    oled.setFont(u8g2_font_7x14B_tr);
    centre(remindText, 36);
  } else if (screen == EYES) drawEyes();
  else if (screen == TIMER) {
    unsigned long left = timerOn ? (TIMER_MS - (now - focusStart)) / 1000 : TIMER_MS / 1000;
    char s[8];
    snprintf(s, sizeof s, "%02lu:%02lu", left / 60, left % 60);
    oled.setFont(u8g2_font_logisoso32_tn);
    centre(s, 44);
    oled.setFont(u8g2_font_6x10_tr);
    centre(timerOn ? "focus" : "hold to start", 60);
  } else drawClock(t, synced);
  oled.sendBuffer();
}

void setup() {
  pinMode(PIN_TOUCH, INPUT);
  oled.begin();
  oled.setFont(u8g2_font_6x10_tr);
  oled.clearBuffer();
  centre("Wi-Fi setup:", 28);
  centre("join DeskBuddy", 44);
  oled.sendBuffer();

  WiFiManager wm;
  wm.setConfigPortalTimeout(180);
  wm.autoConnect("DeskBuddy");           // clock still works if this times out

  configTime(19800, 0, "pool.ntp.org", "time.google.com");   // IST
  lock = xSemaphoreCreateMutex();
  xTaskCreate(networkTask, "net", 8192, nullptr, 1, nullptr);
  lastTouchAt = millis();
}

void loop() {
  static unsigned long lastDraw = 0;
  readTouch();
  if (WiFi.status() != WL_CONNECTED && millis() - retryAt > 60000) {
    retryAt = millis();
    WiFi.reconnect();
  }
  if (millis() - lastDraw > 100) { lastDraw = millis(); draw(); }
  delay(5);
}
