# ESP32 GPS Field Logger

Arduino firmware for the ESP32-WROOM-32 development board, 1.3-inch I2C OLED,
NEO-6M GPS module, and three push buttons. It provides passive Wi-Fi/BLE
scanning of nearby devices, a local browser UI, browser storage and export,
and a live GPS/logger status screen on the OLED.

## Privacy and scan behavior

- Scanning starts at boot. Button B or the browser can stop and restart scans.
- Wi-Fi scanning is passive; the device does not connect to discovered
  networks. BLE scanning does not request scan responses, connect, pair, or
  access GATT services.
- Every nearby Wi-Fi access point and BLE advertiser is recorded. Wi-Fi client
  devices that are not access points are not part of this scan.
- Each record stores the advertised name (SSID or BLE name) and the device
  address, plus signal strength, time, and a fresh GPS fix when one exists.
  The same address is recorded at most once every 30 seconds.
- No cloud service or external map tiles are used. The browser map is an
  offline coordinate plot, not a street map.
- The browser stores observations in IndexedDB. The ESP32 retains only its
  latest 64 observations in RAM; export regularly if the browser may be
  disconnected for a long time.

## Hardware and wiring

| Module | Pin | ESP32 |
|---|---|---|
| I2C display | VDD | 3V3, if the display supports 3.3 V |
| I2C display | GND | GND |
| I2C display | SDA | GPIO 21 |
| I2C display | SCK/SCL | GPIO 22 |
| NEO-6M breakout | VCC | ESP32 3V3, if supported by the breakout |
| NEO-6M breakout | GND | GND |
| NEO-6M breakout | TX | GPIO 16 (ESP32 RX2) |
| NEO-6M breakout | RX | GPIO 17 (ESP32 TX2), optional for receive-only use |
| Button A | one side | GPIO 32 |
| Button B | one side | GPIO 33 |
| Button C | one side | GPIO 25 |
| All buttons | other side | GND |

Buttons use `INPUT_PULLUP`: a pressed button reads LOW. Confirm module power
ratings before wiring; do not apply 5 V to an ESP32 GPIO. The display is assumed
to be a 128x64 SH1106 I2C OLED at address `0x3C`; change the display constructor
or I2C address in the sketch if your module differs. GPS data uses 9600 baud.

See [wiring-diagram.svg](./wiring-diagram.svg).

## Arduino IDE setup

1. Install the **esp32** board package by **Espressif Systems** in Boards
   Manager.
2. Install these libraries in Library Manager:
   - **U8g2** by oliver
   - **TinyGPSPlus** by Mikal Hart (the separate `TinyGPS` library is not a
     substitute)
   - **NimBLE-Arduino** by h2zero, version 2.x
3. Open `03_GPS.ino` from this folder.
4. Select **Tools → Board → esp32 → ESP32 Dev Module** and the ESP32 serial
   port. Use the 4 MB flash setting and select **Tools → Partition Scheme →
   Huge APP (3MB No OTA/1MB SPIFFS)** to leave room for the web application.
5. Upload. Open Serial Monitor at 115200 baud. Each boot prints the generated
   Wi-Fi network name and the local URL.
6. Connect a phone or computer to that open Wi-Fi network (no password) and open
   `http://192.168.4.1`.

The access point is open and local-only; it has no Wi-Fi password. Anyone
within range can connect, view the logger's observations, start/stop scans, or
clear its temporary buffer. Use it only in a physically controlled place and
stop the logger when you are not actively using it.

## What gets recorded

Scanning starts automatically at boot and keeps every nearby Wi-Fi access point
and BLE advertiser. There is no firmware allowlist. The label shown in the UI
is the advertised name plus the address, or only the address when the device
does not advertise a name. BLE addresses often change, so one physical device
can appear as several records.

## Controls

### OLED

- The logger status screen appears directly after boot.
- **Button B / GPIO 33:** start/stop scanning.
- Buttons A and C are currently unused.
- GPS coordinates are shown only for a fresh fix (no more than 5 seconds old).
  Observations without a fresh fix are retained without coordinates and do not
  appear on the map plot.

### Browser UI

- Start/stop scanning.
- View GPS status, nearby-device observations, and an offline coordinate plot.
- Save records in this browser's IndexedDB.
- Export the saved data as JSON or CSV.
- Clear both browser records and the ESP32's temporary record buffer.

## Files

- `03_GPS.ino` — firmware, GPS, passive scanners, OLED UI, and buttons.
- `web_ui.h` — self-contained browser application served by the ESP32.
- `PLAN.md` — project plan and development/acceptance checklist.
- `wiring-diagram.svg` — proposed hardware wiring.

## Troubleshooting

- **`TinyGPS++.h` not found:** install **TinyGPSPlus** by Mikal Hart, not only
  the older **TinyGPS** library.
- **`NimBLEDevice.h` not found:** install **NimBLE-Arduino** by h2zero (2.x).
- **OLED blank:** verify I2C wiring/address and try the SSD1306 U8g2 constructor
  if the panel is not SH1106.
- **GPS says no data:** check GPS TX → GPIO 16, common GND, module power, and
  9600 baud.
- **GPS has data but no fix:** test outdoors with the antenna facing the sky;
  first fix can take several minutes.
- **No observations:** confirm scanning is running and that a Wi-Fi access point
  or BLE advertiser is powered nearby. Client devices that are not advertising
  and are not access points are not listed.
- **Browser cannot connect:** reconnect to the current logger Wi-Fi network,
  no password is required, and open `http://192.168.4.1`.

## Validation notes

Radio behavior and electrical connections require testing on the physical
prototype. Test GPS fix/no-fix, button debounce, scanner start/stop, browser
reconnect and export before field use.
