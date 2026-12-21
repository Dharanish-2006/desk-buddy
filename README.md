# Desk Buddy

A desk clock with water reminders and a 25-minute timer. It also has a hidden note mode.

## Parts
| Part | Notes |
|---|---|
| ESP32-C3 SuperMini / Mini | check your board's pin labels |
| 0.96" SSD1306 OLED, I2C, 128x64 | 4 pins |
| TTP223 touch sensor | 3 pins |
| USB-C cable (data) and 5V charger | powers the bot |
| Thin wires, soldering iron, hot glue | |
| 3D printed case | files in `case/` |

USB power is used on purpose. A battery needs a suitable regulator and charger board, so add it only as a later upgrade.
## Case
Original design, in `case/`: `shell.stl` and `back.stl`, about 41 x 41 x 36 mm.
It is sized from typical part dimensions and has **not been test printed**.
Measure your OLED, touch board and ESP32 first. If they differ, edit the numbers at the top of
`desk_buddy_case.scad` in OpenSCAD and export again.

- Print PLA, 0.2 mm layers, both parts flat as exported, no supports expected (check the slicer preview).
- OLED: glass into the front pocket, fix the board edges with hot glue.
- Touch sensor: flat under the roof, pad side touching the plastic. Test before gluing.
- ESP32: between the floor rails, USB port facing the back. A dab of glue stops it moving when you plug in.
- Solder thin wires; plug-in jumper wires may not fit.

## Wiring
| Part pin | ESP32-C3 |
|---|---|
| OLED VCC | 3V3 |
| OLED GND | GND |
| OLED SDA | GPIO 5 |
| OLED SCL | GPIO 6 |
| Touch VCC | 3V3 |
| Touch GND | GND |
| Touch I/O | GPIO 4 |

## 1. Server
Test on your laptop (Linux/macOS/Git Bash):

    cd server
    cp .env.example .env     # then edit .env
    npm start

The server reads `server/.env` by itself. `.env` is never committed.

For durable message history on Render, create a Neon Postgres database and set `DATABASE_URL`
in the Render service's Environment settings to Neon's pooled connection string. Keep it secret.
The server creates its message and status tables on startup and imports messages from local
`data.json` if the Neon messages table is empty. Without `DATABASE_URL`, it uses local
`data.json` storage, which is useful for the simulator but may be lost when a host restarts.
The sender and device keys remain separate from the database connection string.

Open http://localhost:3000.
To go online, deploy the `server` folder to Render or Railway with start command `npm start`,
and add the same variables in the host's Environment settings (your `.env` file is not uploaded).
Free hosting may sleep or erase data.json on restart, so a message can be lost or delayed.

### Phone alert for taps (optional)
1. In Telegram, message **@BotFather**, send `/newbot` and copy the token.
2. Open your new bot and send it any message.
3. Open `https://api.telegram.org/bot<TOKEN>/getUpdates` and copy the number in `"chat":{"id":...}`.
4. Set `TELEGRAM_BOT_TOKEN` and `TELEGRAM_CHAT_ID`. Keep the token secret.

## 2. Firmware
1. Install Arduino IDE, then add the **esp32 by Espressif** boards package, version **2.0.9** (the version this code was compiled with).
2. Library Manager: install **U8g2**, **WiFiManager** (tzapu), **ArduinoJson** (version 7).
3. Copy `firmware/desk_buddy/config.example.h` to `config.h` and fill it in.
4. Board: **ESP32C3 Dev Module**. Set **USB CDC On Boot: Enabled**. Upload.
5. If upload fails, hold BOOT while plugging in, then upload again.

## 3. Wi-Fi at her home
On first start, join the `DeskBuddy` network from a phone and pick the home Wi-Fi.
It needs 2.4 GHz. The password is stored on the bot.

## 4. Controls
| Touch | Action |
|---|---|
| 1 tap on eyes | Happy mood for 5 seconds |
| 2 quick taps | send a quiet Telegram "thinking of you" alert |
| 3 quick taps | Angry mood for 5 seconds |
| no touch for 60 seconds | Sad/tired eyes for 20 seconds, then Normal |
| hold on eyes for about 1 second | open the clock |
| tap on clock / timer | switch between clock and timer |
| hold on timer for about 1 second | start / stop the 25-minute timer |
| tap, tap, hold about 1 second | show the hidden note |
| any touch while a note shows | hide at once |

Mood returns to Normal after its display time. The eyes screen shows the current mood and Online/Offline Wi-Fi state.

The note also hides by itself after 15 seconds (the first 3 are a heart).
The only sign of a new note is one tiny dot in the bottom-right corner.

## How hidden is it?
- Nothing about love shows until the secret pattern is entered. Change the pattern in config.h.
- Anyone who learns the pattern, or has your sender key, can see or send notes.
- The connection is encrypted but the bot does not verify the server's certificate.
- Keep the GitHub repo private. Keep photos and names off the case.

## Test before gifting
- [ ] Clock shows the right time
- [ ] Single tap, double tap and the secret pattern all behave
- [ ] A note sent from your phone arrives within 30 seconds
- [ ] Touching the sensor hides it instantly
- [ ] Runs for two full days without freezing
