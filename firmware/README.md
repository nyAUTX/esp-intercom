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
| `components/ota/` | Self-update from the latest GitHub release, with rollback |
| `test/` | Host-side parser/model tests with captured API fixtures |
| `sim/` | PC simulator: the UI and departure logic in an SDL2 window (see "Simulator") |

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

## Releases and automatic updates

`main` is protected: changes go in through pull requests. `.github/workflows/firmware.yml` runs two jobs on every pull request to `main` and on every push to `main`: **Host tests**, then **Firmware build**. Both must pass before a pull request can be merged.

A tag `vX.Y.Z` on a commit on `main` also creates a GitHub release. A tag on any other branch fails the run, so nothing reaches the boards that hasn't been merged. The release has two files:

- `esp_intercom.bin`: the app, downloaded by the boards.
- `esp_intercom_full.bin`: bootloader, partition table and app, for flashing a new board over USB with `esptool.py --chip esp32p4 write_flash 0x0 esp_intercom_full.bin`.

Create a release after the pull request is merged, by tagging `main`:

```powershell
git checkout main
```

```powershell
git pull
```

```powershell
git tag v0.2.0
```

```powershell
git push origin v0.2.0
```

The board checks one minute after it gets online, then every hour. It opens `github.com/nyAUTX/esp-intercom/releases/latest/download/esp_intercom.bin`, GitHub's stable link to the latest release, and reads only the image header with the version (the same pattern as ESP-IDF's `advanced_https_ota` example). If the version is newer than the running one, it keeps downloading into the other OTA slot and restarts. Otherwise it aborts after a few KB, before anything is written to flash. It doesn't use the GitHub API, which allows only 60 requests per hour per public IP.

- **Image check:** the image must have the project name `esp_intercom`, and its version must equal the release tag. Anything else is rejected.
- **Rollback:** the bootloader starts a new image once. The image stays only after it has reached GitHub over the network, which proves Wi-Fi and TLS still work. If it crashes first, or isn't online after 15 minutes, the board goes back to the previous firmware.
- **Development builds:** a build flashed over USB gets its version from `git describe` (e.g. `v0.2.0-3-gabc1234-dirty`). Such builds are never replaced automatically, so a release doesn't overwrite a build you're testing. In **Settings → Info**, the Firmware section shows the version and state, and **Jetzt aktualisieren** installs the latest release anyway (unless it is older than the build's base tag). To get a board onto the release track, flash a release or tap **Jetzt aktualisieren** once.

**Automatische Updates** in **Settings → Info** switches automatic installs off. The board still checks and shows a new release as available; **Jetzt aktualisieren** installs it. To change the repository or check interval, go to **esp-intercom** in menuconfig, or switch updates off completely there. The rollback setting lives in the bootloader, which an OTA update can't change. A board flashed before this feature therefore needs one USB flash of a current build.

## Host tests

The parsers and board model are plain C. They run on the PC against real API responses in `test/fixtures/`, using Cygwin gcc and the cJSON source that ships with ESP-IDF:

```powershell
C:\cygwin64\bin\sh.exe -lc "cd /cygdrive/d/GIT/esp-intercom/firmware && sh test/run_tests.sh"
```

## Simulator (PC)

`sim/` runs the real UI (`components/ui`) and departure logic (`components/transit`, including `transit_fetch.c`) in a 720×1280 window on Windows, without the board. The mouse is the touchscreen: click to tap, hold the button for a long press. The ESP-IDF and board parts are stand-ins in `sim/shim/`:

- Wi-Fi shows as connected, and the clock is the PC clock in Vienna time.
- Door opener, doorbell, Home Assistant and brightness only print to the console.
- Settings are saved to `build-sim\sim_nvs.txt`.

The window starts as large as fits the screen. It can be resized: the UI stays 720×1280 and is scaled, and the window snaps back to the 9:16 ratio.

A second window, **controls**, opens next to it. Closing it only hides it; F2 in the simulator window brings it back. It has switches for:

- **Mock data:** each mock of `CONFIG_TRANSIT_MOCK_DISRUPTIONS` on its own: the U2 disruption, the single O departure towards Bruno-Marek-Allee, the cancelled 2nd S-Bahn train and the 3rd train 4 minutes late. A switch takes effect with the next update (Wiener Linien every 15 s, ÖBB every 40 s). In `transit_fetch.c` each mock asks `TRANSIT_MOCK_ENABLED(...)`, which is always 1 on the board. The "MOCK" note in the log appears on every ÖBB update, whatever the switches are set to.
- **Data sources:** Wiener Linien or ÖBB offline, to see the "Keine aktuellen Daten" status line and the greyed-out rows.
- **Board:** the Wi-Fi state, the Home Assistant connection and the light sensor's lux.

Build it from `firmware/` (needs CMake, Ninja and a MinGW-w64 gcc, for example from Strawberry Perl `C:\Strawberry\c` or MSYS2; the script finds one):

```powershell
.\sim\build.ps1
```

Run it with live data (the same Wiener Linien and ÖBB requests as the board, through WinHTTP):

```powershell
.\build-sim\esp_intercom_sim.exe
```

Or run it with the recorded responses in `test/fixtures/`. Their times are shifted so the first departure is about now:

```powershell
.\build-sim\esp_intercom_sim.exe --fixtures
```

More options (`--help` lists them all):

- `--mock`: start with all mock data switched on.
- `--no-controls`: start with the control window hidden.
- `--wifi off` or `--wifi connecting`: the start-up states.
- `--lux N` or `--no-light-sensor`: the light sensor.
- `--zoom F`: the window scale. By default the window is scaled to fit the screen height.
- `--script "..."`: scripted input with screenshots, for example `--script "wait 3000; hold 360 240 1000; wait 500; shot detail.bmp; quit"`. Coordinates are display pixels.

The first build downloads SDL2 2.32.10 (MinGW development package from the SDL GitHub release, pinned by SHA-256) and links it statically, so the `.exe` runs on its own. LVGL comes from `managed_components/lvgl__lvgl`, the same 9.5.0 the board uses. It is downloaded only if `idf.py` hasn't fetched it yet. cJSON comes from ESP-IDF. `sim/lv_conf.h` mirrors the firmware's LVGL settings (RGB565, fonts, TinyTTF). The rendering is single-threaded, so the simulator says nothing about the board's frame rate.

## Departure board

Configured in `components/transit/src/board_config.c`:

- Stop: Praterstern.
- Rows: U2, U1, O (Wiener Linien), S-Bahn + REX (ÖBB).
- Each row has a default direction and an opposite one; tapping a row switches direction for 30 min (or until tapped again). Settings → Präferenzen → **Gegenrichtung zurücksetzen** changes the time (5–120 min in steps of 5, saved in NVS); with **Automatisch** off, the tapped direction stays until the row is tapped again (or the board restarts). If the default direction has no departures, the other one is shown until it does.
- Row text: Wiener Linien rows show the next train's destination (also when it ends before the terminus, e.g. Aspernstraße). The S-Bahn shows "Meidling" / "Floridsdorf"; airport trains (S7, REX 7) get an aeroplane icon.
- Under each time: line = accessible vehicle, dot = not (`foldingRamp` for U-Bahn, `barrierFree` otherwise). Not shown for tram O or ÖBB. Green icon = live time; `*` (alternating) = departing now.
- Holding a row opens an overview of the next 15 departures with destination (S-Bahn/REX also with the line), including ones under 5 min (grey). It updates live and closes on a tap or after 30 minutes.
- In the long-press detail view a train icon shows the vehicle type. S-Bahn: double-deck Cityjet if the ÖBB remarks list a "Ruhezone" (code `HD`), otherwise Cityjet Desiro ML. U1/U2: type X for step-free departures (`_` under the time), type U for the others (`.`); timetable entries without that flag get no icon. S-Bahn and U-Bahn icons can be switched off separately in Settings → Präferenzen. When mgate fails and the board falls back to stboard.exe (no remarks), each train keeps the type from the previous update: same line, same planned departure. Cancelled ÖBB trains (mgate `dCncl`, stboard status "Ausfall") don't appear among the three times on the home screen. The detail view lists them with the planned time ("16:25") in grey and the train icon dimmed, with one red line through both. Wiener Linien data has no cancellations. To test the display, menuconfig → Departures (ÖBB) → "Mock: fake a cancellation and a delay" marks the 2nd departure in every ÖBB direction as cancelled and the 3rd as 4 minutes late, and gives the O tram towards Bruno-Marek-Allee a single departure 60 minutes after the start (off by default). It lives in the git-ignored `sdkconfig`, so local USB flashes keep it, while CI builds releases from `sdkconfig.defaults` without it. A release build (`FW_VERSION` set) with the mock on stops with an error, so a mock never reaches the boards via OTA. Late ÖBB trains (real-time later than planned) show their time in red; in the overview the icon is dimmed and the delay ("+4", red) sits on top of it, or the delay shows on its own when the train type is unknown. With the icons off, the minutes move to the right edge and a delay shows only as the red time. Images: `components/ui/assets/cityjet_*.png` and `wien_type_*.png` (1x pixel art, unscaled), converted with `tools/png_to_lvgl.py`.
- The long-press detail view fills the screen below the clock, lists the next 15 departures and shows when the data was last updated (red when older than 5 minutes). Its title is the direction name alone.
- Disruptions (Wiener Linien "Störungen", requested together with the departures): a yellow warning triangle sits on the line badge (U1, U2, O). The detail view shows the text in a yellow banner at the bottom, in one line that scrolls; it takes the place of the last departure. Elevator notices are left out. The mock adds a test disruption on U2.
- S-Bahn towards Meidling: while that direction has no departures at all (Stammstrecke closure), the row and detail view show "Nächste Abfahrt: Oktober 2027" (`next_service` in `board_config.c`; fixed text for now).
- The U1/U2 badges use the official lettering (white, from `assets/wien_u1.svg`/`wien_u2.svg`) on the usual rounded badge in the line colour. The O badge uses a bold round O drawn in the same style (`assets/wien_o.svg`). The detail view shows the operator logo at the top right (ÖBB or Wiener Linien). SVGs are converted with `tools/svg_to_lvgl.py` (`--height --crop`, `--only FFFFFF` for the lettering). The ÖBB logo comes from the vector PDF via `tools/pdf_logo_to_svg.py`, with the colour set to the official red `#E2002A`.
- On the home screen, departures less than 5 minutes away are hidden.
- The home screen rows show minutes only, for departures up to 50 minutes away. Later ones are left out, so a row may show only one or two times. If nothing goes within 50 minutes, the row shows "Nächste Abfahrt" (small, grey) with the time below it in the minutes font ("22:31"). In the detail view, departures more than 45 minutes away show their clock time ("16:25"), with the live icon.
- U1/U2/O overview: after the live departures from the realtime monitor (~70 minutes), scheduled times from the Wiener Linien timetable (open data routing service, EFA `XML_DM_REQUEST`, stop 60201040, U-Bahn + tram, one request every 10 minutes starting 50 minutes ahead) fill the list up to 16. Directions come from the timetable's H/R flag (`wl_tt_dir` in `board_config.c`). Scheduled times have no live icon and no accessibility marker.
- Hold the clock/date line to open the settings: brightness, direction reset, train icons, "Verbindungen" (Wi-Fi, Home Assistant), info.
- Data: Wiener Linien in **one** request for all rows and both directions every 15 s; ÖBB one request per direction (2) every 40 s. Switching direction never triggers a request.
- ÖBB source: HAFAS `mgate` (JSON). A departure with a real-time time (`dTimeR`) is live (green icon), also when on time; without `dTimeR` it is timetable-only. Needs the client ID of ÖBB's web timetable (menuconfig → Departures (ÖBB)). If mgate fails, `stboard.exe` is used automatically (no key, but it only marks delayed trains as live).

## Intercom controls (home screen)

- **Open door** (door icon): one tap sends a door-opener pulse (`FERMAX_DOOR_PULSE_DEFAULT_MS`, hard cap `FERMAX_DOOR_PULSE_MAX_MS`); the button is green for 2 s.
- **Bell button** (alarm-bell icon = Fermax buzzer, bell icon = Zigbee doorbell; crossed out and dimmed while muted): tap mutes both, or switches both on again if both are muted; blue = at least one rings, red = both muted. Hold it for two icon buttons above it, one for each (blue = rings, red = muted; tap beside them to close). The settings are saved in NVS.
- Settings → **Helligkeit**: slider 0–100 % (0 % = backlight off), saved in NVS and applied at start-up.

## Light sensor (optional)

Adafruit VEML7700 breakout on the board's I2C bus (address `0x10`), which it shares with touch and audio:

| VEML7700 | Board (40-pin header) |
|---|---|
| VIN | 3V3 (pin 2 or 18) |
| GND | GND (e.g. pin 5) |
| SDA | GPIO7 (pin 4) |
| SCL | GPIO8 (pin 6) |

The sensor is detected at start-up (log: `ambient: VEML7700 found`). It is read every second with automatic range switching (~0–2000 lx fine, up to ~35000 lx coarse). With the sensor, Settings shows the lux value and an **Automatisch** switch; the backlight then follows a log curve (dark room 1–3 %, living room 20–40 %, daylight 100 %). It glides to a new value: fast while far away, slower near the end (60 % → 5 % in about 3 s). Without a sensor everything else works as before.

Automatic brightness learns from the slider, similar to adaptive brightness on Android phones (`components/ambient/src/ambient_adapt.c`):

- Moving the slider while **Automatisch** is on keeps automatic on. The chosen value is held as long as the light stays within a factor of about 1.6 of the light at that moment, however long that is.
- The curve learns the value at that light level: the correction is stored for five light ranges (about 0, 10, 100, 1000 and 10000 lx) and only the two ranges around the current light are changed, so an evening adjustment doesn't change daylight. More light never gives a darker screen.
- A new brightness is only chosen after the light has changed by more than about 20 %: after 2 s when it gets brighter, after 10 s when it gets darker, so shadows don't make it flicker. If the light drops to less than a quarter (lights switched off), it reacts after 2 s as well.
- **Anpassung zurücksetzen** in Settings → Präferenzen goes back to the built-in curve. The learned curve is saved in NVS (`ui/bcurve`).

## Home Assistant (MQTT)

Set the broker on the device: hold the clock → Settings → **Home Assistant → Einrichten** (broker e.g. `192.168.1.10`, which becomes `mqtt://192.168.1.10`; user; password, where an empty field keeps the stored one; an empty broker turns MQTT off). Stored in NVS. Alternatively in `idf.py menuconfig` → **Home Assistant (MQTT)** (used until something is saved on the device). The device then appears automatically through MQTT discovery as **Intercom**:

| Entity | Type | Notes |
|---|---|---|
| Tür öffnen | button | sends one door-opener pulse; can be disabled in menuconfig (`HA_MQTT_DOOR_ENABLE`) |
| Klingel | switch | the bell button: on while the buzzer or the doorbell is on; switching it sets both |
| Summer Gegensprechanlage | switch | the Fermax buzzer (OC2) |
| Türklingel | switch | state of the Zigbee doorbell; the device itself is switched by a Home Assistant automation (below) |
| Helligkeit | number 0–100 % | with automatic off: sets the brightness. With automatic on: works like the slider (held while the light stays, learned); shows the automatic target |
| Automatische Helligkeit | switch | only with light sensor |
| Umgebungslicht | sensor (lx) | only with light sensor; sent on >10 % change, at least every minute |
| Taste 1–3 Beschriftung | text (configuration) | label of the three buttons on the home screen (max. 16 characters, saved on the device; empty = icon only) |
| Taste 1–3 Symbol | text (configuration) | icon of the button, as in Home Assistant: `mdi:lightbulb`, `mdi:garage`, `mdi:blinds` … (all ~7400 [Material Design Icons](https://pictogrammers.com/library/mdi/); empty = no icon; unknown name = question mark) |
| Taste 1–3 Symbol (aus) | text (configuration) | second icon, shown while the state of the button is off, e.g. `mdi:lightbulb-off`; empty = the normal icon, dimmed |
| Taste 1–3 Zustand | switch (configuration) | optional on/off state shown on the button (below). It only changes the tile; pressing the button doesn't change it |
| Chip-Temperatur | sensor (°C, diagnostic) | ESP32-P4 internal sensor, every minute. Measures the chip, which runs warmer than the room |
| WLAN-Signal | sensor (dBm, diagnostic) | every minute |
| Taste 1–3 | device trigger | "Taste N gedrückt": use it as an automation trigger |

Topics live under `esp-intercom/intercom_<mac>/…`, availability under `…/status` (last will `offline`). When Home Assistant restarts, the device announces itself again.

**Zigbee doorbell:** the device only stores the state of the "Türklingel" switch; an automation in Home Assistant switches the doorbell itself, in both directions. Replace `switch.zigbee_doorbell` with the doorbell's entity (if it mutes through a volume or melody entity, use that service instead):

```yaml
automation:
  - alias: "Türklingel: intercom -> Zigbee"
    triggers:
      - trigger: state
        entity_id: switch.intercom_<mac>_doorbell
        to: ["on", "off"]
    actions:
      - action: "switch.turn_{{ trigger.to_state.state }}"
        target:
          entity_id: switch.zigbee_doorbell
  - alias: "Türklingel: Zigbee -> intercom"
    triggers:
      - trigger: state
        entity_id: switch.zigbee_doorbell
        to: ["on", "off"]
    actions:
      - action: "switch.turn_{{ trigger.to_state.state }}"
        target:
          entity_id: switch.intercom_<mac>_doorbell
```

Neither loops: a switch that is already in the requested state publishes nothing new, so the second automation doesn't fire again.

**Button state:** set "Taste N Zustand" to show on the button whether something is on or off. As on the bell button, blue = on and red with a dimmed icon = off; with "Taste N Symbol (aus)" the icon changes too. The state is saved on the device. A button whose state was never set looks and works as before.

Example: button 1 toggles a light and shows its state. Replace `light.living_room` with your light and `switch.intercom_<mac>_state_1` with the entity of "Taste 1 Zustand":

```yaml
automation:
  - alias: "Taste 1: toggle the light"
    triggers:
      - trigger: mqtt
        topic: esp-intercom/intercom_<mac>/button/1
        payload: "press"
    actions:
      - action: light.toggle
        target:
          entity_id: light.living_room
  - alias: "Taste 1: show the light's state"
    triggers:
      - trigger: state
        entity_id: light.living_room
        to: ["on", "off"]
      - trigger: state  # intercom is back online: catch up
        entity_id: switch.intercom_<mac>_state_1
        from: "unavailable"
    conditions:
      - condition: state
        entity_id: light.living_room
        state: ["on", "off"]
    actions:
      - action: "switch.turn_{{ states('light.living_room') }}"
        target:
          entity_id: switch.intercom_<mac>_state_1
```

Instead of the MQTT trigger you can pick the device trigger "Taste 1" in the automation editor. To remove the state again, publish `None` to `esp-intercom/intercom_<mac>/state/1/set` (action `mqtt.publish`); Home Assistant then shows it as unknown.

**Security:** anyone who can publish to the broker can open the door. Use broker authentication (the Mosquitto add-on requires it by default) or turn `HA_MQTT_DOOR_ENABLE` off.

On the home screen, the three buttons are square tiles: icon above the label, a bigger icon without label, or only the label. They flash green when the press was sent to Home Assistant and red when MQTT is not connected (a button that is already red because its state is off flashes dark instead).

State changes made on the device (bell, brightness, labels, button states) are sent right away by a small sender task, so the LVGL task never waits for the network.

## Wi-Fi notes

- The ESP32-C6 is **2.4 GHz only**. It runs without power saving, on 802.11b/g/n with 20 MHz channels (`esp-intercom → Connect without Wi-Fi 6`, default on).
- The log shows the access point on connect (`channel, RSSI, 11n, power save off`); each network search in Settings logs all access points with their channel (searches time out after 10 s). Settings shows the signal strength; Home Assistant gets it every minute.
- If departures and MQTT keep timing out despite a good signal, the 2.4 GHz network itself is the problem: e.g. a repeater with a weak link to the main router, or a crowded channel. Check with a phone on the same 2.4 GHz network.
- **Time:** SNTP asks `pool.ntp.org` (menuconfig: esp-intercom → NTP server), `time.cloudflare.com` and `time.google.com`, and the first answer wins. Until the clock is set for the first time, the board tries again every 15 s. After 30 s online without an NTP answer, it takes the time from the `Date` header of an HTTPS request to wienerlinien.at; NTP corrects it later. The board keeps its clock in UTC. Local time, including the switch to and from summer time, comes from the time zone rule (esp-intercom → POSIX timezone, `CET-1CEST,M3.5.0,M10.5.0/3`). The clock survives software restarts such as OTA updates, but not a reset or power cut.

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

**Relay type of OC2:** set on the device under Settings → Präferenzen → **Klingelrelais** (saved in NVS, `fermax/relay_no`), so the release builds work with both types:

| Relay | Setting | GPIO48 high | ESP off or booting |
|---|---|---|---|
| Normally closed (Öffner, NC), e.g. CPC1117N | off (default) | muted | bell rings (fail-safe) |
| Normally open (Schließer, NO), e.g. Grove M281 | on | rings | **bell is silent** |

With the right setting, the bell button, the saved state and Home Assistant show the same thing for both types. With a normally-open relay the bell stays silent while the ESP is off, crashed, restarting (also during an update) or booting, until the setting is loaded early in the start-up. The setting has to match the hardware; with the wrong one the bell rings when it is shown as muted and the other way round. It isn't a Home Assistant entity, because it describes the wiring and changing it remotely would only invert the bell.

The original handset stays connected for calls and talking, so the ESP needs only these two outputs. As built, both are Seeed Grove Optocoupler Relay (M281) modules (normally open, CTR high = relay closed), powered from 3.3 V, with OC2 in series with the buzzer coil: **turn the Klingelrelais setting on**. No extra resistors are needed: each module has a 10 kΩ pull-down on CTR, which keeps both relays open (door opener off, bell silent) until the firmware drives them. Schematic (KiCad 10, together with the light sensor): [`hardware/interface`](../hardware/interface/esp-intercom-interface.kicad_sch).

![Interface schematic](../docs/images/interface-schematic.svg)

As PNG: [whole sheet](../docs/images/interface-schematic.png). Details:

| 40-pin header (J1) | Light sensor (U1) |
|---|---|
| ![40-pin header](../docs/images/interface-schematic-header.png) | ![Light sensor](../docs/images/interface-schematic-sensor.png) |

![Door opener and bell relays](../docs/images/interface-schematic-relays.png)
