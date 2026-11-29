# esp-intercom firmware

ESP-IDF v5.5 project for the Waveshare ESP32-P4-WIFI6-Touch-LCD-5. See [../docs/PLAN.md](../docs/PLAN.md) for the full design.

## Layout

| Path | Purpose |
|---|---|
| `main/` | `app_main`: start-up order (safe I/O, NVS, display, network) |
| `components/fermax_io/` | Fermax 4+N interface: door opener, buzzer mute, hook, call detect |
| `components/net/` | Wi-Fi through the ESP32-C6 (esp_hosted / esp_wifi_remote), SNTP, timezone |
| `components/transit/` | Wiener Linien + ÖBB fetching, parsers, board model, station config (`src/board_config.c`) |
| `components/ui/` | LVGL screens: clock, departure board, door/bell and Home Assistant buttons, settings |
| `components/ambient/` | VEML7700 light sensor driver and brightness curve |
| `components/ha_mqtt/` | MQTT client with Home Assistant discovery |
| `test/` | Host-side parser/model tests with captured API fixtures |

## Build and flash (PowerShell)

Activate ESP-IDF (installed by EIM at `C:\esp\v5.5.5`):

```powershell
. 'C:\Espressif\tools\Microsoft.v5.5.5.PowerShell_profile.ps1'
```

Set the Wi-Fi credentials under **esp-intercom**. They are stored only in the git-ignored `sdkconfig`:

```powershell
idf.py menuconfig
```

```powershell
idf.py build
```

```powershell
idf.py -p COM5 flash monitor
```

Use the "USB TO UART" USB-C port. Replace `COM5` with the port Windows assigns.

### ESP32-P4 silicon revision

**ESP-IDF ≥ 5.5.3 is required.** This board has chip revision **v3.2 (ECO7)**, which shows in the boot ROM banner as `esp32p4-eco7`. With ESP-IDF 5.5.2, flashing fails (`Unable to verify flash chip connection`), and the bootloader hangs in a `CHIP_LP_WDT_RESET` loop. Verified working with ESP-IDF 5.5.5.

The default build targets **rev3.x** silicon (the Waveshare default). If the boot log shows a rev1.x chip (e.g. `chip revision: v1.3`), build the rev1 profile in its own build directory:

```powershell
idf.py -DP4_SILICON=rev1_3 -B build-rev1_3 build
```

## Host tests

The parsers and board model are plain C. They run on the PC against real API responses in `test/fixtures/`, using Cygwin gcc and the cJSON source that ships with ESP-IDF:

```powershell
C:\cygwin64\bin\sh.exe -lc "cd /cygdrive/d/GIT/esp-intercom/firmware && sh test/run_tests.sh"
```

## Departure board

Configured in `components/transit/src/board_config.c`:

- Stop: Praterstern.
- Rows: U2, U1, O (Wiener Linien), S-Bahn + REX (ÖBB).
- Each row has a default direction and an opposite one; tapping a row switches direction for 30 min (or until tapped again). If the default direction has no departures, the other one is shown until it does.
- Row text: Wiener Linien rows show the next train's destination, in yellow if it ends before the terminus. The S-Bahn shows "Meidling" / "Floridsdorf"; airport trains (S7, REX 7) get an aeroplane icon.
- Under each time: line = accessible vehicle, dot = not (`foldingRamp` for U-Bahn, `barrierFree` otherwise). Not shown for tram O or ÖBB. Green icon = live time; `*` (alternating) = departing now.
- Holding a row opens an overview of the next 12 departures with destination (S-Bahn/REX also with the line), including ones under 5 min (grey).
- On the home screen, departures less than 5 minutes away are hidden.
- Hold the clock/date line to open the settings (Wi-Fi).
- Data: Wiener Linien in **one** request for all rows and both directions every 15 s; ÖBB one request per direction (2) every 40 s. Switching direction never triggers a request.
- ÖBB source: HAFAS `mgate` (JSON). A departure with a real-time time (`dTimeR`) is live (green icon), also when on time; without `dTimeR` it is timetable-only. Needs the client ID of ÖBB's web timetable (menuconfig → Departures (ÖBB)). If mgate fails, `stboard.exe` is used automatically (no key, but it only marks delayed trains as live).

## Intercom controls (home screen)

- **Open door** (door icon): one tap sends a door-opener pulse (`FERMAX_DOOR_PULSE_DEFAULT_MS`, hard cap `FERMAX_DOOR_PULSE_MAX_MS`); the button is green for 2 s.
- **Doorbell** (bell / crossed-out bell): tap to mute or unmute the Fermax buzzer; blue = on, red = muted. The setting is saved in NVS.
- Settings → **Helligkeit**: slider 5–100 % (0 % would be PWM duty 0), saved in NVS and applied at start-up.

## Light sensor (optional)

Adafruit VEML7700 breakout on the board's I2C bus (address `0x10`), which it shares with touch and audio:

| VEML7700 | Board (40-pin header) |
|---|---|
| VIN | 3V3 (pin 2 or 18) |
| GND | GND (e.g. pin 5) |
| SDA | GPIO7 (pin 4) |
| SCL | GPIO8 (pin 6) |

The sensor is detected at start-up (log: `ambient: VEML7700 found`). It is read every second with automatic range switching (~0–2000 lx fine, up to ~35000 lx coarse). With the sensor, Settings shows the lux value and an **Automatisch** switch; the backlight then follows a log curve (dark room 1–3 %, living room 20–40 %, daylight 100 %), changing at most 3 % per second. Without a sensor everything else works as before.

## Home Assistant (MQTT)

Set the broker on the device: hold the clock → Settings → **Home Assistant → Einrichten** (broker e.g. `192.168.1.10`, which becomes `mqtt://192.168.1.10`; user; password, where an empty field keeps the stored one; an empty broker turns MQTT off). Stored in NVS. Alternatively in `idf.py menuconfig` → **Home Assistant (MQTT)** (used until something is saved on the device). The device then appears automatically through MQTT discovery as **Intercom**:

| Entity | Type | Notes |
|---|---|---|
| Tür öffnen | button | sends one door-opener pulse; can be disabled in menuconfig (`HA_MQTT_DOOR_ENABLE`) |
| Klingel | switch | mute/unmute the bell, synced with the button on the screen |
| Helligkeit | number 1–100 % | sets the brightness manually (switches automatic off) |
| Automatische Helligkeit | switch | only with light sensor |
| Umgebungslicht | sensor (lx) | only with light sensor; sent on >10 % change, at least every minute |
| Taste 1–3 Beschriftung | text | label of the three buttons on the home screen (max. 16 characters, saved on the device) |
| Taste 1–3 | device trigger | "Taste N gedrückt": use it as an automation trigger |

Topics live under `esp-intercom/intercom_<mac>/…`, availability under `…/status` (last will `offline`). When Home Assistant restarts, the device announces itself again.

**Security:** anyone who can publish to the broker can open the door. Use broker authentication (the Mosquitto add-on requires it by default) or turn `HA_MQTT_DOOR_ENABLE` off.

On the home screen, the three buttons flash green when the press reached Home Assistant and red when MQTT is not connected.

## Memory

Internal RAM is scarce and needed by Wi-Fi (SDIO to the C6) and DMA. Therefore:
- All LVGL memory is in PSRAM (`components/ui/lv_mem_psram.c`, `CONFIG_LV_USE_CUSTOM_MALLOC`).
- cJSON (API responses) and mbedTLS allocate in PSRAM; TLS uses software AES/SHA.
- `esp-intercom → Log heap usage` prints the free internal/DMA/PSRAM memory (typically ~220 KB internal free, ~176 KB largest DMA block).

## Pin map (Fermax interface)

Configurable under **Fermax 4+N interface** in menuconfig.

| Signal | GPIO | Header pin |
|---|---|---|
| OC1 door opener | 47 | 37 |
| OC2 buzzer mute | 48 | 39 |
| OC3 call detect (in) | 46 | 35 |
| OC4 hook / audio | 32 | 31 |
