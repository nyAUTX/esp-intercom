# esp-intercom — Project Plan

A wall-mounted departure monitor that **replaces the existing Fermax 4+N intercom handset**.

- **Departure board:** live departures from Wiener Linien (U-Bahn, tram, bus) and ÖBB (S-Bahn, REX, long-distance), merged into one list.
- **Intercom:** wired directly to the building's Fermax 4+N lines. It detects calls, opens the door, mutes or unmutes the bell, and later handles hands-free voice to the door panel. Everything on the intercom side is galvanically isolated (optocouplers / PhotoMOS / audio transformers).

Status: **planning** (updated 2026-11-28)

---

## 1. Hardware

### 1.1 Main board: Waveshare ESP32-P4-WIFI6-Touch-LCD-5

| Item | Detail |
|---|---|
| SoC | ESP32-P4 (RISC-V, dual-core HP + LP core), 32 MB PSRAM, 32 MB flash |
| Radio | ESP32-C6-MINI-1 co-processor over SDIO (Wi-Fi 6, BLE 5), using `esp_hosted` + `esp_wifi_remote` |
| Display | 5" IPS 720×1280 MIPI-DSI (HX8394), backlight PWM on GPIO26 |
| Touch | GT911 on I2C (SDA GPIO7, SCL GPIO8) |
| Audio | ES8311 (playback) + ES7210 (dual mic, AEC), NS4150B amp (EN = GPIO53), 8 Ω 2 W speaker on GH1.25 |
| Storage | microSD (SDMMC 4-bit, GPIO39–44) |
| Power | USB-C (UART/flash), USB-C OTG, 5 V on header pins 1/3, MX1.25 Li-ion connector, RTC battery header |
| Expansion | 40-pin 2.54 mm header (RPi layout), 3.3 V logic |

I2C addresses already in use: ES8311 `0x18`, ES7210 `0x40`, GT911 `0x5D`/`0x14`.

Docs: <https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-5> · Repo and examples: <https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-5>

### 1.2 Existing intercom: Fermax 3431 "Universal 4+N VEO" handset

Identified from photos (PCB `9242468-REV1`, label `REF 3431 V3`) and the Fermax manual *970176c Teléfono Universal VEO V05_25*.

**System:** Fermax 4+N analog. Four wires are shared by all flats, plus one call wire per flat. The handset is passive and has no separate power terminal. The power supply, door-panel amplifier and door-strike relay sit in the building's common equipment (12 V AC system).

**Terminal block (left → right: 6 4 3 2 1) and the wire colours in this flat:**

| Terminal | Fermax function | Wire colour (here) | Our use |
|---|---|---|---|
| **1** | Door opener + microphone supply | red | door-open output (short 1 ↔ 3), mic-path DC source |
| **2** | Telephone microphone (to door panel) | brown | audio **out** to door (inject) |
| **3** | Common earth / ground | green | reference for everything |
| **4** | Call wire (this flat's "N") | blue | **call detect** input |
| **6** | Telephone speaker (from door panel) | black | audio **in** from door (tap) |

**Electrical specs (from the manual):**

| Parameter | Value |
|---|---|
| Buzzer call (SW2 = Z) | 9–12 V AC |
| Electronic call (SW2 = E) | 8–12 V peak-to-peak |
| Handset speaker | 16 Ω |
| Handset microphone | dynamic, 50 Ω |
| System supply | 12 V AC (audio) |

**Handset switches:**

- **SW1 (U− / F+):** common ground vs. separate grounds
- **SW2 (Z / E):** buzzer call vs. electronic call
- **SW3:** hook switch (blue)
- **SW4:** door-open button
- **P1 / P2:** mic / speaker volume

The mechanical buzzer is the metal coil assembly on the right.

**Door-open principle:** the button connects terminal 1 to ground (3). The building's power supply detects this and fires the door strike, so the handset never switches the strike current itself. The manual says the button works *"while talking to the outdoor panel"*. We need to check whether door-open also works with no call active.

### 1.3 Interface board (ESP ↔ Fermax), fully isolated

> **Current build (decided 2026-12-01):** only **OC1 (door opener)** and **OC2 (buzzer mute)** are built. The original handset stays connected and keeps handling calls and talking, so OC3, OC4 and the audio path below are not built for now. KiCad schematic of what is built (OC1, OC2 and the VEML7700): [`hardware/interface`](../hardware/interface/esp-intercom-interface.kicad_sch). There, OC2 sits in series with the buzzer coil inside the handset (one buzzer lead cut and taken out to J3).
>
> **Parts (decided 2026-12-05):** OC1 and OC2 are two **Seeed Grove Optocoupler Relay (M281)** modules: SSR 1 Form A (normally open), 60 V / 1 A, AC and DC, LED driver on the module, powered from 3.3 V, CTR high = relay closed. Because OC2 is normally open too, Settings → Präferenzen → **Klingelrelais** must be set to Schließer (NO): GPIO48 high = relay closed = bell rings, low = muted. Each module has its own 10 kΩ pull-down on CTR, so no extra resistors are needed. Trade-off: while the ESP board is in reset, booting or without power, the bell stays silent (the form-B design below would keep ringing). The descriptions below are the original plan.

```
                 ESP side (3.3 V, USB-powered)  ┆  Fermax side (4+N lines)
                                                ┆
 GPIO47 ─330Ω─► [OC1 PhotoMOS, form A, NO]  ────┼──── 1 ──┐  door open = short 1↔3
                                                ┆         └── 3
 GPIO48 ─330Ω─► [OC2 PhotoMOS, form B, NC]  ────┼──── in series with the buzzer coil on 4↔3
                                                ┆          (de-energised = buzzer rings → fail-safe)
 GPIO46 ◄─pull-up── [OC3 AC-input opto] ◄──R────┼──── 4 (call) / 3
                                                ┆
 GPIO32 ─330Ω─► [OC4 PhotoMOS, form A]  ────────┼──── "hook": connects the audio transformers to 2/6
                                                ┆
 I2S codec ─ LINE IN  ◄── T1 (1:1 600 Ω) ◄──────┼──── 6 / 3 (door → us), 16–22 Ω dummy load
 I2S codec ─ LINE OUT ──► attenuator → T2 ──────┼──── 1 / 2 (us → door), emulating the 50 Ω dynamic mic
```

The four channels:

- **OC1, door opener (form A, normally open):** PhotoMOS across terminals 1 ↔ 3, mirroring SW4.
  - Candidates: TLP241A (40 V / 2 A), AQY212EH.
  - Choose the final part after measuring the short-circuit current 1 → 3 (target: rating ≥ 2× the measured current).
- **OC2, buzzer mute (form B, normally closed):** we keep the original Fermax mechanical buzzer, wired straight to the call line 4 ↔ 3. The normally-closed PhotoMOS sits in series with it.
  - While the ESP is off, crashed or rebooting, the opto is de-energised and the bell still rings, so this is **fail-safe**.
  - The ESP energises the opto to mute the bell (night mode, "do not disturb", or when it plays its own chime instead).
  - Candidates: CPC1117N, AQY412EH, TLP4227G.
  - A **normally-open** relay (form A, e.g. Grove M281) also works: set Settings → Präferenzen → **Klingelrelais** to Schließer (NO), and the firmware inverts the output. It is **not fail-safe**: the bell is silent while the ESP is off, crashed or booting.
  - This is the "toggle the buzzer" channel from the original idea.
- **OC3, call detect (input):** AC-input opto (LTV-814 / PC814) across 4 ↔ 3 with a series resistor.
  - 9–12 V AC buzzer call: about 1.2 kΩ ½ W, giving roughly 10–15 mA.
  - 8–12 Vpp electronic call: about 270 Ω.
  - Size the resistor after measuring which call type the building uses.
  - The output on GPIO46 is a 50 Hz (or tone-frequency) pulse train. Firmware turns it into a call event with a ≥ 50 ms envelope and debounce.
- **OC4, hook / audio connect (form A):** connects the audio interface to lines 2 and 6 only during an answered call. This is the job SW3 does in the handset. Without it the door panel would hear our audio path permanently. Candidate: TLP241A / AQY212EH.

**Audio interface (needed for voice, see 1.5):**

- **Door → flat:** line 6 is a speaker-level signal meant for a 16 Ω earpiece. We tap it across a 16–22 Ω dummy load through a 1:1 600 Ω audio isolation transformer (e.g. Triad TY-250P / any 600:600 line transformer) into the line input of an external I2S codec.
- **Flat → door:** the codec's line output goes through a resistive attenuator (down to a few mV, like a dynamic mic) and a second isolation transformer. The transformer secondary sits in the 1 → 2 path where the 50 Ω dynamic mic used to be. The secondary's DC resistance has to pass the "mic supply" current like the original mic did, so measure the original mic's DC resistance and match it.
- **External I2S codec module:** WM8960 (I2C `0x1A`), with line in and line out, on a second I2S controller (the P4 has three). Not ES8388: its address `0x10` is taken by the VEML7700 light sensor.
- **In the room**, the board's own ES8311 speaker and ES7210 dual mics give hands-free audio. The ESP bridges the two digitally, with echo cancellation from esp-sr AFE. The first version is **push-to-talk** (half duplex) to avoid echo and feedback. Full duplex comes later.

General rules:

- Every LED drive gets a 100 kΩ pull-down, so outputs stay off during boot/reset (OC2's off state means the bell rings, which is fine; with a normally-open relay it means silent). The Grove M281 modules have a 10 kΩ pull-down on board and need no extra one.
- No connection between ESP ground and Fermax ground (terminal 3). The ESP gets its own USB power supply.

### 1.4 GPIO allocation

Header pins chosen to avoid the P4 strapping pins (GPIO34–38) and anything the board uses.

| Function | GPIO | Header pin | Direction |
|---|---|---|---|
| OC1 door opener | GPIO47 | 37 | out, active high |
| OC2 buzzer mute (built: M281, normally open) | GPIO48 | 39 | out, normally-open relay: high = bell rings, low = muted; normally-closed relay: high = muted |
| OC3 call detect | GPIO46 | 35 | in, active low, pull-up |
| OC4 hook / audio connect | GPIO32 | 31 | out, active high |
| I2S2 MCLK | GPIO21 | 15 | out |
| I2S2 BCLK | GPIO22 | 17 | out |
| I2S2 WS | GPIO28 | 16 | out |
| I2S2 DOUT (→ ext. codec DAC) | GPIO29 | 20 | out |
| I2S2 DIN (← ext. codec ADC) | GPIO30 | 22 | in |
| Ext. codec I2C | GPIO7 / GPIO8 | 4 / 6 | shared bus |
| 3V3 | — | 2, 18 | — |
| GND | — | 5, 10, 13, 19, 26, 29, 33, 40 | — |

> Before building the board, check the Waveshare schematic to confirm none of these are routed to the C6 SDIO link.

### 1.5 Measurements to take before building the board

Use a multimeter (and a USB oscilloscope if available). Leave the old handset connected and hung up, and measure everything against terminal 3.

1. **SW1 / SW2 positions** on the current handset (U− or F+, Z or E). This tells us the call type.
2. **DC voltage 1→3 and 2→3**, with the handset on-hook and off-hook.
3. **Door-open current:** ammeter (mA range) from 1 to 3. This opens the door. Also check: does it open with no call active?
4. **Call signal 4→3** while someone rings: AC V reading, ideally a scope trace (frequency, amplitude, duration).
5. **Speaker signal 6→3** while someone speaks at the panel (AC mV).
6. **DC resistance** of the handset mic (between the wires that go to terminals 1/2) and of the buzzer coil.

These numbers fix the OC1/OC4 ratings, the OC3 resistor, the audio attenuator and the transformer choice.

### 1.6 BOM (draft)

| Qty | Part | Note |
|---|---|---|
| 1 | Waveshare ESP32-P4-WIFI6-Touch-LCD-5 | |
| 2 | Seeed Grove Optocoupler Relay (M281) | OC1 door, OC2 bell (built) |
| 1 | TLP241A or AQY212EH (PhotoMOS, form A) | OC4 hook (later) |
| 1 | LTV-814 / PC814 (AC-input opto) | OC3 call detect |
| 1 | Original Fermax buzzer coil (reused from the old handset) | fail-safe bell |
| 2 | 600:600 Ω audio isolation transformer | door audio in/out |
| 1 | WM8960 I2S codec breakout (line in + line out) | intercom audio |
| 1 | Adafruit VEML7700 light sensor (STEMMA QT, I2C `0x10`) | automatic brightness, lux for Home Assistant |
| — | Resistors (330 Ω ×3, 100 kΩ ×3, 10 kΩ, 1.2 kΩ ½ W / 270 Ω, 18 Ω 1 W dummy load, attenuator), 1 µF film caps | |
| 1 | 5-way screw terminal (Fermax 1/2/3/4/6), perfboard or small PCB on the 40-pin header | |
| 1 | 5 V ≥ 2 A USB supply (separate, isolated) | |
| 1 | 3D-printed enclosure covering the old flush box | |

---

## 2. Data sources

### 2.1 Wiener Linien — OGD real-time monitor (official)

- **Endpoint:** `GET https://www.wienerlinien.at/ogd_realtime/monitor?stopId=<RBL>&stopId=<RBL>…`
- No API key needed (tested 2026-11-28 ✔). Optional `&activateTrafficInfo=stoerungkurz&activateTrafficInfo=aufzugsinfo` adds disruption notices.
- **Stop IDs (RBL):** one per platform/direction. Look them up in `wienerlinien-ogd-haltepunkte.csv` (Open Data) or with <https://till.mabe.at/rbl/>.
- **Fields used:** `data.monitors[].lines[].{name, towards, platform, barrierFree, trafficjam}` and `departures.departure[].departureTime.{countdown, timePlanned, timeReal}`, plus `vehicle.{type, foldingRamp}`.
- **Polling:** every 30 s at most. Wiener Linien asks clients not to poll aggressively.
- **License:** CC BY 4.0. Show "Datenquelle: Wiener Linien / data.wien.gv.at" on screen.
- Docs: <https://www.wienerlinien.at/de/open-data>

### 2.2 ÖBB — classic HAFAS endpoints on fahrplan.oebb.at (no key, tested ✔ 2026-11-28)

ÖBB's timetable backend (HAFAS, the same one behind Scotty) still serves the old web-widget endpoints. They need **no API key, no auth block and no registration**. They are unofficial and undocumented, but they have been stable for years and are used by many liveticker widgets.

| Purpose | Request | Response |
|---|---|---|
| **Departures** | `GET https://fahrplan.oebb.at/bin/stboard.exe/dn?L=vs_scotty.vs_liveticker&evaId=<extId>&boardType=dep&productsFilter=<mask>&start=yes&showJourneys=20&additionalTime=0&outputMode=tickerDataOnly` | `journeysObj = { … }` |
| **Stops near a coordinate** (replaces the `locations/nearby` call from macistry) | `GET https://fahrplan.oebb.at/bin/query.exe/dny?performLocating=2&tpl=stop2json&look_maxno=10&look_maxdist=1000&look_x=<lon×1e6>&look_y=<lat×1e6>` | `{ "stops": [ { name, extId, dist, prodclass, x, y } ] }` |
| **Stop search by name** | `GET https://fahrplan.oebb.at/bin/ajax-getstop.exe/dn?REQ0JourneyStopsS0A=1&REQ0JourneyStopsS0G=<name>?&js=true` | `SLs.sls={ "suggestions": [ { value, extId, … } ] }` |

**Departure fields (`journey[]`):**

| Field | Meaning |
|---|---|
| `ti` / `da` | planned time `HH:MM` / date `DD.MM.YYYY` |
| `pr` | product + line, e.g. `"RJX 65"`, `"S 45"`, `"Tram 18"` |
| `st` | destination (HTML-escaped) |
| `lastStop` | final stop |
| `tr` / `trChg` | track / track changed |
| `rt` | real-time: `null` = no data, otherwise `{ status, dlm (delay minutes), dlt (real time HH:MM), dld (real date) }`. `status` should be `"Ausfall"` for cancelled trains, still to verify. |

**Parsing on the ESP:**

1. Strip the JS prefix (`journeysObj = ` / `SLs.sls=`) and any trailing `;`.
2. Convert ISO-8859-1 to UTF-8. The bodies are Latin-1, e.g. "Amstetten N\xD6 Bahnhof".
3. Decode HTML entities (`&#252;` → ü).
4. Parse with cJSON.

All of this goes in one small module with host-side tests against captured fixtures.

**Product filter:** WL already covers U-Bahn, tram and bus, so ÖBB should only supply trains and S-Bahn. HAFAS returns WL lines too, so filter with `productsFilter` (bitmask string), or drop `pr` values starting with `Tram`, `Bus`, `U`.

**Example IDs:** Wien Hbf (Bahnsteige 3-12) = 8103000, Wien Mitte-Landstraße = 1290302, Amstetten NÖ Bahnhof = 8100012.

**Polling:** every 60 s at most.

**Not used:**

- **`oebb.macistry.com`** (a third-party `hafas-rest-api` instance). It is currently **suspended by its owner** (HTTP 503 on 2026-11-28). This is exactly the risk of relying on someone's hobby proxy.
- **`fahrplan.oebb.at/bin/mgate.exe`** (JSON POST). It has cleaner JSON, but it requires an `auth` block with the client ID from ÖBB's web app and rejects requests without it. Keep it only as a fallback behind the same interface.
- **VAO / Mobilitätsverbünde Österreich API.** Official, but needs a registered key. Last resort if ÖBB ever shuts the old endpoints.

Keep the ÖBB client behind an interface (`oebb_backend_t`) so the backend can be swapped without touching the merge or UI code.

### 2.3 Merged model

```c
typedef struct {
    source_t    source;        // SRC_WL | SRC_OEBB
    product_t   product;       // METRO, TRAM, BUS, SBAHN, REGIO, LONG_DIST, …
    char        line[8];       // "U1", "S45", "REX 7", "13A"
    char        destination[48];
    char        platform[8];
    time_t      planned;
    time_t      estimated;     // = planned if no real-time
    int16_t     delay_min;
    bool        cancelled, realtime, barrier_free;
} departure_t;
```

- Each configured stop has a **walking time**. Departures you can't catch any more (`estimated − now < walk_time`) are hidden or greyed out.
- Sort by `estimated` and group optionally by direction ("stadteinwärts / stadtauswärts").
- Countdown is computed locally from `estimated − now` (SNTP-synced, TZ `CET-1CEST,M3.5.0,M10.5.0/3`). The display updates every second without new requests.

### 2.4 Board configuration: Praterstern (implemented in `firmware/components/transit/src/board_config.c`)

One row per line. The row shows the default direction; tapping it switches to the other direction for 30 minutes (configurable in the settings: 5–120 minutes or never) or until tapped again. Each row shows the next 3 departures that are **≥ 5 min** away (closer ones can't be reached on foot). Format: `[U2] Karlsplatz   6  10  14  min`, with the badge in the line colour.

| Row | Source | Default direction | Opposite (tap) |
|---|---|---|---|
| U2 | WL | RBL 4260 → Karlsplatz | RBL 4263 → Seestadt / Aspernstraße |
| U1 | WL | RBL 4112 → Oberlaa / Alaudagasse | RBL 4117 → Leopoldau |
| O | WL | RBL 3450 → Raxstraße (via Wien Mitte) | RBL 311 → Bruno-Marek-Allee |
| S | ÖBB | evaId 8100349, `dirInput=8101433` (Rennweg) | `dirInput=1292101` (Floridsdorf) |

- Directions are matched by **stop / platform** (WL RBL) or **direction filter** (ÖBB `dirInput`), never by end stop. Short-turn trains therefore stay in the right row.
- ÖBB returns WL lines too. Only products starting with `S ` are used for the S row (REX excluded).
- **S-Bahn Stammstrecke closure:** Praterstern – Hauptbahnhof is closed from 2026-09-07 until end of October 2027. While a row's default direction has no reachable departures but the opposite has, the row shows the opposite by default (S-Bahn: Floridsdorf instead of Rennweg). A tap switches to the empty direction. It switches back automatically as soon as the default direction has departures again.
- **Press and hold** a row: overlay with the next 7 departures (line, e.g. S3, and the actual per-train destination, e.g. U1 Oberlaa / Alaudagasse) in the direction currently shown, including ones under 5 min (grey).
- The S-Bahn row uses the S-Bahn logo (`firmware/components/ui/assets/S-Bahn_Austria.svg`, rasterised by `firmware/tools/svg_to_lvgl.py`).
- Fonts: Montserrat Medium (OFL), embedded as TTF and rendered with LVGL TinyTTF, so ä/ö/ü/ß render at every size.
- Icons for the Home Assistant buttons: Material Design Icons webfont (@mdi/font 7.4.47, Pictogrammers Free License / Apache 2.0), also via TinyTTF; names map to code points through `components/ui/mdi_icons.c` (generated by `tools/mdi_table.py`).

---

## 3. Firmware architecture

**Framework:** ESP-IDF **v5.5.x** with LVGL 9 and the Waveshare BSP (`waveshare/esp32_p4_wifi6_touch_lcd_5`). Arduino support for the P4 is limited, so we use ESP-IDF.

```
firmware/
├── main/                    app_main: init order, task startup
├── components/
│   ├── net/                 Wi-Fi (esp_wifi_remote/esp_hosted), SNTP, reconnect, provisioning
│   ├── config/              NVS-backed settings (stops, walk times, Wi-Fi, PIN, brightness schedule)
│   ├── transit_wl/          WL client: HTTP GET + cJSON → departure_t[]
│   ├── transit_oebb/        ÖBB client: keyless stboard.exe GET, Latin-1/entity decode, cJSON → departure_t[]
│   ├── departures/          merge, filter (walk time, product), sort, staleness tracking
│   ├── fermax_io/           OC1 door, OC2 buzzer mute, OC3 call detect, OC4 hook; safety timers
│   ├── door_audio/          ext. I2S codec driver, door↔room audio bridge, PTT, later AEC (esp-sr)
│   ├── audio/               onboard ES8311/ES7210: chime playback, mic capture
│   ├── ui/                  LVGL screens + theme
│   ├── ota/                 self-update from GitHub releases (CI: .github/workflows/firmware.yml), rollback
│   └── webcfg/ (later)      esp_http_server config page
└── test/                    host-side parser tests against captured JSON fixtures
```

### 3.1 Tasks

| Task | Period | Notes |
|---|---|---|
| `transit_wl` | 30 s | `esp_http_client` + `esp_crt_bundle`, response buffer in PSRAM |
| `transit_oebb` | 60 s | same; responses are about 10–100 KB, which PSRAM handles easily |
| `departures` | on new data | publishes a snapshot under a mutex, notifies the UI |
| `ui` (LVGL) | 1 s tick for countdowns | the only task that touches LVGL (BSP lock) |
| `fermax_io` | event-driven | OC3 edge ISR → envelope/debounce → `CALL_START` / `CALL_END` events |
| `door_audio` | streaming, 16 kHz mono | only runs while the hook (OC4) is closed |

### 3.2 Call flow (state machine)

```
IDLE ──(OC3 call detected)──► RINGING ──(tap "Answer")──► TALKING ──(tap "Hang up" / 90 s timeout)──► IDLE
  │                              │                          │
  │                              │ (no answer 60 s)         ├─ OC4 hook closed, audio bridge on
  │                              ▼                          ├─ PTT button or full duplex
  │                            IDLE (log "missed call")      └─ "Open door" → OC1 pulse
  └─ "Open door" outside a call: allowed only if measurement 1.5/3 confirms it works (config flag)
```

- **RINGING:** wake the screen, show the overlay, play the onboard chime (and mute the Fermax buzzer through OC2 if the user prefers the ESP chime). Optional push notification.
- **Door pulse:** default 1.5 s, hard max 5 s in the driver, never latched. Opening the door needs a slide or long press, with an optional PIN.

### 3.3 Intercom I/O and safety

- All outputs are configured before Wi-Fi and the display start. The hardware pull-downs keep OC1 and OC4 open during reset.
- OC2 as planned is form B: if the ESP is dead, the building bell still rings through the original buzzer. With a normally-open relay (setting **Klingelrelais**, as built with the M281) it doesn't: the bell stays silent without power on the ESP board, during reset and in the bootloader, and until the firmware has loaded the relay type from NVS (right after start-up, before the saved bell state is restored).
- A watchdog releases OC1 and OC4 if the state machine stalls.
- Every call and door opening is logged (timestamp, source) in an NVS/SD ring buffer.

### 3.4 UI screens (720×1280 portrait)

1. **Departures (home):** clock, date, weather (optional later), then the merged list (line badge in WL/ÖBB colours, destination, platform, countdown, delay in red, ♿ icon, "Ausfall"), and a disruption ticker at the bottom.
2. **Call overlay:** appears on ring. It has "Annehmen" (answer), "Tür öffnen" (slide), a PTT "Sprechen" button while talking, and "Auflegen" (hang up).
3. **Settings:** Wi-Fi, stops (search via WL CSV / ÖBB LocMatch), walk times, brightness and night mode, bell mute schedule, chime choice, door pulse length, PIN, volumes.
4. **Idle / night:** dimmed backlight on a schedule. Wakes on touch or call. Optional auto-mute of the bell at night (OC2).

---

## 4. Milestones

| # | Milestone | Done when |
|---|---|---|
| M0 | Toolchain + board bring-up | ESP-IDF 5.5 installed. Waveshare `08_lvgl_demo_v9` and `04_wifistation` run on the board. |
| M1 | Project skeleton | `firmware/` builds with BSP, LVGL, Wi-Fi, SNTP. Clock shows the correct Vienna time. |
| M2 | Transit clients | WL and ÖBB parsers pass host tests on captured fixtures, and live data is logged on the device. |
| M3 | Departure board UI | Merged and sorted list with countdowns, staleness badge, attribution. |
| M4 | Fermax measurements | All values in 1.5 recorded in `docs/fermax-measurements.md`. Parts chosen. |
| M5 | Interface board v1 (no audio) | OC1–OC3 built. Call detection and door open work in parallel with the old handset. Buzzer mute works and fails safe. |
| M6 | Call UI | Ring → wake + chime + overlay, door-open slider, call log. **At this point the old handset can be removed if voice isn't needed yet.** |
| M7 | Door audio v1 | OC4 + transformers + ext. codec. Push-to-talk conversation with the door panel works. |
| M8 | Configuration | Settings screen and/or web config, NVS persistence, OTA updates. |
| M9 | Polish | Full-duplex audio with AEC, night mode, enclosure, MQTT / Home Assistant, push notification on ring, weather. |

---

## 5. Open questions

1. **SW1 / SW2 positions** on the current handset, and the measurement values in 1.5.
2. **Door open outside a call:** does the Fermax power supply accept it? (This decides whether the "open door" button is always available or only during a call.)
3. **Bell behaviour:** keep the original Fermax buzzer as a fail-safe bell, muted by the ESP on demand (current plan), or rely only on the ESP chime?
4. **Which stops?** WL RBL numbers and ÖBB station(s), plus walking time for each.
5. **Remote control?** Should the door be openable from a phone (Home Assistant/MQTT, Telegram bot)? This affects the security design (auth, TLS, no open ports).
6. **Mounting:** surface-mount over the old Fermax backplate (which needs a 5 V supply routed there), or somewhere else with the 5 Fermax wires extended?
