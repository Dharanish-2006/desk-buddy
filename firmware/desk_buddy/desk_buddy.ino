#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <U8g2lib.h>
#include <Preferences.h>
#include <time.h>
#include "config.h"
#ifndef ANNIV_YEAR
#define ANNIV_YEAR 0            // 0 = no days-together count, only countdowns
#endif

const int PIN_SDA = 5, PIN_SCL = 6, PIN_TOUCH = 4;
const unsigned long HOLD_MS = 600, QUICK_TAP_MS = 700, MENU_IDLE_MS = 10000;
const unsigned long REVEAL_MS = 15000, REMIND_MS = 20000, TIMER_MS = 25UL * 60 * 1000;
const unsigned long WEATHER_EVERY_MS = 10UL * 60 * 1000;

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, PIN_SCL, PIN_SDA);

enum Screen { EYES, CLOCK, WEATHER, TIMER, SECRET, DAYS, MENU };
// The one menu: hold to open, tap for the next item, hold to choose it.
enum Item { M_NOTE, M_MISS, M_CALL, M_NOCALL, M_DAYS, M_CLOCK, M_WEATHER, M_FOCUS, M_CLOSE, M_COUNT };
int menuIndex = 0;
enum Mood { NORMAL, HAPPY, ANGRY, SAD };
Screen screen = EYES;
Mood mood = NORMAL;

// Shared with the network task, guarded by lock
SemaphoreHandle_t lock;
String message = "";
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
  http.addHeader("x-key", DEVICE_KEY);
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
void centre(const char* s, int y) {
  oled.drawStr((128 - oled.getStrWidth(s)) / 2, y, s);
}

void heart(int x, int y, int r) {
  oled.drawDisc(x - r, y, r);
  oled.drawDisc(x + r, y, r);
  oled.drawTriangle(x - 2 * r, y + 1, x + 2 * r + 1, y + 1, x, y + 2 * r + 2);
}

void drawEyes() {
  unsigned long now = millis();
  if (!nextBlinkAt) nextBlinkAt = now + 1800;
  if (now >= nextBlinkAt) {
    blinkUntil = now + 125;
    nextBlinkAt = now + 2600 + (esp_random() % 2600);
  }
  if (now >= nextGazeAt) {
    gazeX = (int)(esp_random() % 9) - 4;
    gazeY = (int)(esp_random() % 5) - 2;
    nextGazeAt = now + 1500 + (esp_random() % 2400);
  }
  oled.setFont(u8g2_font_6x10_tr);
  if (now < blinkUntil) {
    oled.drawLine(20, 31, 57, 31); oled.drawLine(71, 31, 108, 31);
  } else if (mood == HAPPY) {
    oled.drawLine(22, 32, 38, 22); oled.drawLine(38, 22, 56, 32);
    oled.drawLine(72, 32, 90, 22); oled.drawLine(90, 22, 106, 32);
  } else {
    int lid = mood == SAD ? 12 : mood == ANGRY ? 18 : 29;
    int y = mood == SAD ? 22 : 14;
    int pupilY = mood == SAD ? 37 : mood == ANGRY ? 29 : 30;
    int pupilX = mood == ANGRY ? 0 : gazeX;
    oled.drawRBox(17, y, 42, lid, 9); oled.drawRBox(69, y, 42, lid, 9);
    oled.setDrawColor(0);
    oled.drawDisc(38 + pupilX, pupilY + gazeY, 6); oled.drawDisc(90 + pupilX, pupilY + gazeY, 6);
    oled.setDrawColor(1);
    if (mood == ANGRY) {
      oled.drawLine(17, 12, 57, 23); oled.drawLine(111, 12, 71, 23);
    } else if (mood == SAD) {
      oled.drawLine(17, 18, 57, 27); oled.drawLine(111, 18, 71, 27);
    }
  }
  oled.setFont(u8g2_font_5x8_tr);
  const char* face = mood == HAPPY ? "Happy" : mood == ANGRY ? "Angry" : mood == SAD ? "Sad" : "Normal";
  String status = String(face) + "  " + (WiFi.status() == WL_CONNECTED ? "Online" : "Offline");
  centre(status.c_str(), 62);
}

void drawWeather() {
  oled.setFont(u8g2_font_6x10_tr);
  centre("WEATHER", 11);
  if (WiFi.status() != WL_CONNECTED) {
    oled.setFont(u8g2_font_7x14B_tr);
    centre("OFFLINE", 34);
    oled.setFont(u8g2_font_5x8_tr);
    centre("No internet connection", 53);
    return;
  }
  xSemaphoreTake(lock, portMAX_DELAY);   // the network task writes these
  bool ready = weatherReady;
  float t = temperature, h = humidity, w = windSpeed;
  String sky = weatherText;
  xSemaphoreGive(lock);
  if (!ready) {
    centre("Loading forecast...", 34);
    return;
  }
  char temp[16], humid[24], wind[24];
  snprintf(temp, sizeof(temp), "%.1f C", t);
  snprintf(humid, sizeof(humid), "Humidity %.0f%%", h);
  snprintf(wind, sizeof(wind), "Wind %.0f km/h", w);
  oled.setFont(u8g2_font_7x14B_tr);
  centre(temp, 30);
  oled.setFont(u8g2_font_6x10_tr);
  centre(sky.c_str(), 44);
  oled.setFont(u8g2_font_5x8_tr);
  centre(humid, 54);
  centre(wind, 63);
}

// ASCII text, 21 characters a line, 4 lines a page. Longer notes turn the page every 4 seconds.
void wrapped(const String& text, unsigned long elapsed) {
  String rest = text, lines[12];
  int count = 0;
  while (count < 12 && rest.length()) {
    int cut = rest.length();
    if (cut > 21) {
      cut = rest.lastIndexOf(' ', 21);
      if (cut <= 0) cut = 21;
    }
    lines[count++] = rest.substring(0, cut);
    rest = rest.substring(cut);
    rest.trim();
  }
  int pages = (count + 3) / 4;
  int first = pages > 1 ? (int)((elapsed / 4000) % pages) * 4 : 0;
  for (int i = 0; i < 4 && first + i < count; i++) oled.drawStr(0, 26 + i * 12, lines[first + i].c_str());
}

// Draws the current frame scaled 3x (48x48) in the middle of the screen.
void drawArt() {
  int frames = art.length() / 64;
  if (frames < 1) return;
  int start = ((millis() / 400) % frames) * 64;
  for (int y = 0; y < 16; y++) {
    uint16_t row = strtoul(art.substring(start + y * 4, start + y * 4 + 4).c_str(), nullptr, 16);
    for (int x = 0; x < 16; x++)
      if (row & (0x8000 >> x)) oled.drawBox(40 + x * 3, 8 + y * 3, 3, 3);
  }
}

void drawMenu() {
  const char* labels[M_COUNT] = { unread ? "Note *" : "Note", "Miss you", "Call me", "Don't call me",
    "Our days", "Clock", "Weather", timerOn ? "Stop focus" : "Focus", "Close" };
  char place[8];
  snprintf(place, sizeof place, "%d/%d", menuIndex + 1, (int)M_COUNT);
  oled.setFont(u8g2_font_5x8_tr);
  centre(place, 9);
  centre("tap: next   hold: ok", 62);
  oled.setFont(u8g2_font_7x14B_tr);
  centre(labels[menuIndex], 37);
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
  xSemaphoreTake(lock, portMAX_DELAY);
  if (art.length() && (!message.length() || shown < 7000)) {
    drawArt();                       // drawing first, then the words
  } else {
    heart(64, 4, 3 + beat);
    wrapped(message.length() ? message : String("Missing you"), shown - (art.length() ? 7000 : 3000));
  }
  xSemaphoreGive(lock);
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
  oled.setFont(u8g2_font_6x10_tr);
  if (!synced) { centre("Waiting for time", 36); return; }
  char line[24];
  if (ANNIV_YEAR > 0) {
    tm start = {}, today = {};
    start.tm_year = ANNIV_YEAR - 1900; start.tm_mon = ANNIV_MONTH - 1; start.tm_mday = ANNIV_DAY;
    today.tm_year = t.tm_year; today.tm_mon = t.tm_mon; today.tm_mday = t.tm_mday;
    start.tm_hour = today.tm_hour = 12;
    long days = (long)((mktime(&today) - mktime(&start)) / 86400);
    snprintf(line, sizeof line, "%ld days of us", days < 0 ? 0L : days);
    oled.setFont(u8g2_font_7x14B_tr);
    centre(line, 20);
    oled.setFont(u8g2_font_6x10_tr);
  }
  snprintf(line, sizeof line, "Anniversary in %dd", daysUntil(t, ANNIV_MONTH, ANNIV_DAY));
  centre(line, 40);
  snprintf(line, sizeof line, "Birthday in %dd", daysUntil(t, BDAY_MONTH, BDAY_DAY));
  centre(line, 54);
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

  oled.clearBuffer();
  if (screen == EYES && startupUntil && now < startupUntil) {
    oled.setFont(u8g2_font_7x14B_tr);
    centre("DESK BUDDY", 35);
    oled.setFont(u8g2_font_5x8_tr);
    centre("your little companion", 53);
  } else if (screen == SECRET) drawSecret(t, synced);
  else if (screen == DAYS) drawDays(t, synced);
  else if (screen == MENU && !reminding) drawMenu();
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
    centre(timerOn ? "focus" : "done", 60);
  } else if (screen == WEATHER) drawWeather();
  else drawClock(t, synced);
  oled.sendBuffer();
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
  oled.begin();
  oled.setFont(u8g2_font_6x10_tr);
  oled.clearBuffer();
  centre("SEARCHING...", 28);
  centre("saved Wi-Fi", 45);
  oled.sendBuffer();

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
    oled.clearBuffer();
    oled.setFont(u8g2_font_6x10_tr);
    centre("WI-FI SETUP", 12);
    centre("DeskBuddy-Setup", 30);
    oled.setFont(u8g2_font_5x8_tr);
    centre(setupPassword.c_str(), 45);
    centre("Open 192.168.4.1", 60);
    oled.sendBuffer();
  });
  if (!wm.getWiFiIsSaved()) {
    wm.autoConnect("DeskBuddy-Setup", setupPassword.c_str());
  } else {
    // A known network that is down must not hold the bot on the setup screen.
    wm.setEnableConfigPortal(false);
    if (!wm.autoConnect()) {
      oled.clearBuffer();
      oled.setFont(u8g2_font_6x10_tr);
      centre("NO WI-FI", 28);
      centre("touch for setup", 45);
      oled.sendBuffer();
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
  if (millis() - lastDraw > 100) { lastDraw = millis(); draw(); }
  delay(5);
}
