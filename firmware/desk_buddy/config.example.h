// Copy this file to config.h and fill it in. Never commit config.h.
#pragma once

#define SERVER_URL   "https://your-app.onrender.com"   // no slash at the end
#define DEVICE_KEY   "same-as-DEVICE_KEY-on-server"

#define ANNIV_YEAR   0      // year you got together, e.g. 2024 (0 hides the day count)
#define ANNIV_MONTH  1
#define ANNIV_DAY    1
#define BDAY_MONTH   1
#define BDAY_DAY     1

// Secret pattern to show a message. S = short tap, L = hold about 1 second.
#define SECRET_PATTERN "SSL"

#define WATER_EVERY_MIN 45

// Uncomment only when running in the Wokwi simulator (skips the Wi-Fi setup hotspot).
// #define WOKWI_SIM
