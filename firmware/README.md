# esp-intercom firmware

ESP-IDF v5.5 project for the Waveshare ESP32-P4-WIFI6-Touch-LCD-5. See [../docs/PLAN.md](../docs/PLAN.md) for the full design.

## Layout

| Path | Purpose |
|---|---|
| `main/` | `app_main`: start-up order (safe I/O, NVS, display, network) |
| `components/fermax_io/` | Fermax 4+N interface: door opener, buzzer mute, hook, call detect |
| `components/net/` | Wi-Fi through the ESP32-C6 (esp_hosted / esp_wifi_remote), SNTP, timezone |
| `components/transit/` | Wiener Linien + ÖBB fetching, parsers, board model, station config (`src/board_config.c`) |
| `components/ui/` | LVGL screens: clock, departure board (tap a row = opposite direction), status |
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

## Intercom controls (home screen)

- **Open door** (door icon): one tap sends a door-opener pulse (`FERMAX_DOOR_PULSE_DEFAULT_MS`, hard cap `FERMAX_DOOR_PULSE_MAX_MS`); the button is green for 2 s.
- **Doorbell** (bell / crossed-out bell): tap to mute or unmute the Fermax buzzer; blue = on, red = muted. The setting is saved in NVS.
- Settings → Info → **Helligkeit testen**: sweeps the backlight 0 → 100 → 0 % for 20 s (tap again to stop), then back to 100 %.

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
