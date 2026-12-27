// Copy this file to config.h and fill it in. Never commit config.h.
#pragma once

#define SERVER_URL   "https://your-app.onrender.com"   // no slash at the end
#define DEVICE_KEY   "same-as-DEVICE_KEY-on-server"

#define ANNIV_YEAR   0      // year you got together, e.g. 2024 (0 hides the day count)
#define ANNIV_MONTH  1
#define ANNIV_DAY    1
#define BDAY_MONTH   1
#define BDAY_DAY     1

#define WATER_EVERY_MIN 45

// Screen: only change these if the picture is wrong.
// #define SCREEN_ROTATION 2         // picture upside down
// #define SCREEN_SPI_MODE SPI_MODE0 // screen stays blank and yours has a CS pin tied to GND

// Uncomment only when running in the Wokwi simulator (skips the Wi-Fi setup hotspot).
// #define WOKWI_SIM
