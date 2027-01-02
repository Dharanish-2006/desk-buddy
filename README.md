# Desk Buddy

A small Wi‑Fi desktop companion built from the Momo feature set and the Desk Buddy message service. It has animated mood eyes, a clock, local weather, a phone-based setup portal, offline recovery, a focus timer, 45-minute water reminders, Telegram tap alerts, and private notes that stay in the website history.

## Parts and case

| Part | Notes |
|---|---|
| ESP32-C3 SuperMini / Mini | Check the exact board pin labels |
| 1.3" IPS colour screen, ST7789, 240×240, SPI | The 7-pin type (GND VCC SCL SDA RES DC BLK), 3.3V only. About ₹600 ([Probots](https://probots.co.in/1-3-inch-240x240-ips-tft-lcd-module-st7789-spi.html), Dec 2026) |
| TTP223 capacitive touch sensor | 3 pins |
| USB-C data cable and 5V charger | Powers the bot |
| Thin wires, soldering iron, hot glue | For assembly |
| 3D printed case | Editable OpenSCAD and STL files in `case/` |

USB power is used for this version. A battery needs a suitable regulator and charger board, so add it only as a later upgrade.

The case is about 41 × 49 × 34 mm (plus the back plate) and has not been test printed. Measure your screen, touch board and ESP32 first, then adjust the numbers at the top of `case/desk_buddy_case.scad`. `win_top` (top edge of the screen board to the top of the lit picture) is an estimate, so check it: light the screen up and measure.

- Print PLA at 0.2 mm layers. Check the slicer preview for supports and fit.
- Seat the screen glass in the front pocket, header at the top, with the board resting on the ledge. Fix it with a little hot glue or tape.
- Place the touch pad under the roof and test it before gluing.
- Put the ESP32 between the floor rails, with its USB port facing back.

## Wiring

| Part pin | ESP32-C3 |
|---|---|
| Screen VCC / GND | 3V3 / GND (never 5V) |
| Screen SCL | GPIO 6 |
| Screen SDA | GPIO 7 |
| Screen DC | GPIO 3 |
| Screen RES | GPIO 10 |
| Screen BLK (backlight) | 3V3 |
| TTP223 VCC / GND | 3V3 / GND |
| TTP223 I/O | GPIO 4 |

If your screen module also has a CS pin, connect it to GND. If the picture is upside down or the screen stays blank, see the two screen settings in `config.example.h`.

The website has three tabs: **Write** (send and see notes), **Preview** (simulator) and **Build** (setup, case, wiring, firmware).

## 1. Run the website and server

For local development:

```sh
cd server
cp .env.example .env
# Fill in SENDER_KEY and DEVICE_KEY in server/.env
npm start
```

Open http://localhost:3000. The sender key is saved only in that browser. Notes are stored in Neon on Render and remain in the history. Set the pooled Neon connection string as `DATABASE_URL`. Keep `SENDER_KEY`, `DEVICE_KEY`, `TELEGRAM_BOT_TOKEN`, and `TELEGRAM_CHAT_ID` secret.

The server also serves the Desk Buddy case preview and STL files for the interactive model viewer.

Use **Preview draft** to check the words, animated drawing and unlock time before sending. This preview stays in your browser. In **Sent notes**, combine a search with the Scheduled, Unopened, Opened or Drawings filter. Scheduled notes move to Unopened after their unlock time on the next sync.

## 2. Telegram phone alert

On the real device, choosing a reply in the menu sends a Telegram message. In the Render service environment set:

- `TELEGRAM_BOT_TOKEN`
- `TELEGRAM_CHAT_ID`

The bot must already have been started in Telegram. A failed Telegram request does not block device messages or the screen.

You also get an alert the first time she opens a note (without its text). Gestures tried in the website simulator arrive marked **(test)** and are not saved as her replies.

To let a free database sleep, the server saves the device's last check-in at most once an hour.

## 3. Firmware upload

1. Install Arduino IDE and the Espressif ESP32 board package.
2. Install **Adafruit ST7735 and ST7789 Library** (accept its Adafruit GFX and BusIO dependencies), **WiFiManager** by tzapu, and **ArduinoJson 7**. For the Wokwi simulator also install **Adafruit ILI9341**.
3. Copy `firmware/desk_buddy/config.example.h` to `config.h`; set the Render URL and device key.
4. Select **ESP32C3 Dev Module**, enable **USB CDC On Boot**, and choose **Tools → Partition Scheme → Minimal SPIFFS (1.9MB APP with OTA/128KB SPIFFS)** on the 4 MB board. The colour firmware exceeds the standard 1.25 MiB app partition. Then upload.
5. If upload fails, hold BOOT while plugging the board in and retry.

For Arduino CLI, run `arduino-cli compile firmware/desk_buddy` from the project root. The included `sketch.yaml` selects the board and partition scheme. Omit `--fqbn` so the CLI uses these settings.

## Try it without hardware (Wokwi)

1. Open wokwi.com and start a new **ESP32-C3** Arduino project.
2. Copy in `desk_buddy.ino`, `diagram.json` and `libraries.txt` from `firmware/desk_buddy/`, then add `config.h` made from `config.example.h`.
3. In that `config.h`, uncomment `#define WOKWI_SIM`.
4. Press play. The green button (or the **T** key) is the touch sensor.

Wokwi has no ST7789, so the simulator uses its ILI9341 screen with the same 240×240 picture in the middle. It tests the code, not your real screen's wiring.

Wokwi projects can be public. Don't paste your real `DEVICE_KEY` into one; with the placeholder key the face, clock, weather and timer still work, but notes don't sync.

## 4. Wi‑Fi setup

On first use, Desk Buddy opens the **DeskBuddy-Setup** hotspot. Later, if the saved Wi‑Fi is not available, it shows **NO WI-FI** for 8 seconds: touch it then to open setup again, or wait and it carries on offline. Its unique 12-character password is shown on the screen:

- Password: read the code from the device screen
- Setup page: `192.168.4.1`
- Use a 2.4 GHz network.

Enter the home Wi‑Fi and choose a supported weather city. The setup page can use the phone location locally to pick the nearest city; the phone's exact coordinates are not sent to the device or weather service. Desk Buddy stores the city and Wi‑Fi on the ESP32. It syncs time with NTP and fetches temperature, humidity, wind and conditions for the selected city's public centre from Open‑Meteo. Weather refreshes every 10 minutes.

## 5. Touch controls

There are only two actions: **tap**, and **hold** for about 1 second.

| Action | What happens |
|---|---|
| Hold | Open the menu |
| Tap in the menu | Next item |
| Hold in the menu | Choose it |
| Tap on the face | Happy for 5 seconds (three quick taps: angry) |
| Tap on the clock, weather or timer | Back to the face |
| Any touch while a note is open | Hide it immediately |
| No touch for 60 seconds | Sad eyes for 20 seconds, then Normal |

Menu items, in order: **Note**, **Miss you**, **Call me**, **Don't call me**, **Our days**, **Clock**, **Weather**, **Focus**, **Close**. So hold, hold opens the note. The menu closes by itself after 10 seconds. **Our days** needs `ANNIV_YEAR` in `config.h` for the day count. **Focus** starts or stops a 25-minute timer.

## Phone version (no hardware needed)

Open `https://<your-app>.onrender.com/pocket` on her phone and add it to the home screen. It looks and works like a plain clock named "Clock".

1. Hold the screen for about 1 second, choose **Settings**, then enter the `DEVICE_KEY` and, optionally, your start date. Choosing Note or a reply before setup also opens Settings.
2. One tap shows blinking eyes for 10 seconds. Holding opens the menu: **Note**, **Miss you**, **Call me**, **Don't call me**, **Our days**. A faint dot means a new note.
3. A touch, leaving the app, or 15 seconds hides the note again. Notes are not saved on the phone.
4. **✓ Sent** means Telegram accepted the reply. **Reply saved · Alert unconfirmed** means the reply is in the website history, but Telegram acceptance could not be confirmed.

The key stays in that phone's browser, so share it only with her. The browser may show the site address during installation.

## 6. Offline behavior

The eyes and touch interactions keep working without internet. The clock keeps its last synced time, weather shows **OFFLINE**, and Wi‑Fi reconnects in the background about once a minute. Message sync and Telegram alerts resume when Wi‑Fi returns.

## 7. Private notes

Messages sent from the site stay in the Neon history with their opened status. The screen shows the newest note when it is chosen from the hidden menu, displays a heart for three seconds, and hides the note after 15 seconds. Touching the sensor hides it sooner. Long notes turn to a second page. Previewing in the website simulator does not mark a note as seen. The screen is English only, so emoji are rejected (use a drawing). The screen gives a tiny dot when there is an unread note.

Until she opens a note, you can **Edit** or **Delete** it from the list on the Write tab. The device picks up the change within about 15 seconds.

## Tests

GitHub runs them on every push (`.github/workflows/test.yml`); see the **Actions** tab.

```sh
cd server
npm install
npm test
```

The tests start their own server with temporary storage and ignore `.env`. Browser tests are skipped unless Playwright is installed (`npm install --no-save playwright && npx playwright install chromium`). To also test against Postgres, set `TEST_DATABASE_URL` to an **empty, throwaway** database. Firmware is not covered.

## Before gifting

- [ ] Clock and date are correct
- [ ] Setup hotspot accepts the home 2.4 GHz Wi‑Fi
- [ ] Weather shows the chosen location
- [ ] Tap and hold work, and the menu opens
- [ ] Hidden note arrives and can be hidden immediately
- [ ] Telegram alert arrives when a reply is chosen
- [ ] Test runs without freezing
