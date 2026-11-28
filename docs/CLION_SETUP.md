# CLion setup & flashing — step by step

This guide gets you from a fresh checkout to the departure board running on the Waveshare ESP32-P4 board, using CLion.

**You need:**
- CLion (already installed)
- ESP-IDF v5.5.5, installed with the Espressif Installation Manager (EIM) at `C:\esp\v5.5.5`. This is already done on this PC.
- The board and a USB-C data cable

---

## Part 1 — One-time CLion setup

### Step 1: Open the project

1. Start CLion → **File → Open…**
2. Select the folder **`D:\GIT\esp-intercom\firmware`**. Pick `firmware`, *not* the repo root, because that's where `CMakeLists.txt` lives.
3. If CLion asks, click **Trust Project**.
4. A "Open Project Wizard" / CMake settings window may pop up. Close it for now, since we set everything up in the next steps.

### Step 2: Create an ESP-IDF toolchain

1. **File → Settings** (`Ctrl+Alt+S`) → **Build, Execution, Deployment → Toolchains**
2. Click **+** → **MinGW**, and name it **`ESP-IDF`**.
3. Click **Add environment → From file**, then choose
   **`D:\GIT\esp-intercom\firmware\tools\idf_env.bat`**.
   This script puts the ESP-IDF compiler, Python, ninja and `idf.py` on the PATH.
4. Set these fields:

   | Field | Value |
   |---|---|
   | CMake | `C:\Espressif\tools\cmake\3.30.2\bin\cmake.exe` |
   | Build Tool | `C:\Espressif\tools\ninja\1.12.1\ninja.exe` |
   | C / C++ Compiler | leave as detected (the real ESP32 compiler is chosen by ESP-IDF itself) |

5. Use the **▲ arrow** to move `ESP-IDF` to the top of the list (makes it the default), then click **Apply**.

### Step 3: Create the CMake profile

1. In the same Settings window → **Build, Execution, Deployment → CMake**
2. Select the existing profile (usually `Debug`), or click **+**, and set:

   | Field | Value |
   |---|---|
   | Name | `esp32p4` |
   | Build type | `Debug` (doesn't matter much; ESP-IDF uses its own settings) |
   | Toolchain | `ESP-IDF` |
   | Generator | `Ninja` |
   | CMake options | `-DIDF_TARGET=esp32p4` |
   | Build directory | `build-clion` |
   | Environment | `ESPPORT=COM7` (replace with your board's port, see Step 5) |

3. Click **OK**. CLion now runs CMake. The first run downloads the components and takes 1–2 minutes. Watch the **CMake** tab at the bottom; it should end with `Build files have been written to …`.

> **Rev1 chip?** If the boot log later shows `chip revision: v1.x`, add `-DP4_SILICON=rev1_3` to the CMake options and use a separate build directory (`build-clion-rev1`).

### Step 4: Make CLion's terminal ESP-IDF-ready

This lets you type `idf.py …` in CLion's own terminal.

1. **Settings → Tools → Terminal → Shell path**, then enter:
   ```
   cmd.exe /k "D:\GIT\esp-intercom\firmware\tools\idf_env.bat"
   ```
2. Click **OK**. Every new terminal tab (`Alt+F12`) now has ESP-IDF loaded. Check it with `idf.py --version`.

---

## Part 2 — Configure Wi-Fi (once)

The Wi-Fi name and password are stored only in your local `sdkconfig`. That file is git-ignored, so the password never gets committed.

1. Open the terminal in CLion (`Alt+F12`), go to the firmware folder and open the config menu:
   ```
   cd D:\GIT\esp-intercom\firmware
   idf.py menuconfig
   ```
2. Use the arrow keys to open **esp-intercom**, then:
   - **Wi-Fi SSID** → Enter → type your network name → Enter
   - **Wi-Fi password** → Enter → type the password → Enter
3. Press **S** (save) → Enter, then **Q** (quit).
4. In CLion: **Tools → CMake → Reload CMake Project**, so CLion picks up the change.

> The menu also has **Fermax 4+N interface** (GPIO pins, door pulse length). You don't need to change anything there now.

---

## Part 3 — Connect the board

### Step 5: Find the COM port

1. Plug the board into the PC using the USB-C port labelled **"USB TO UART"**, *not* the "USB OTG" port.
2. Open **Device Manager** (`Win+X` → Device Manager) → **Ports (COM & LPT)**.
3. A new entry appears, e.g. *USB-Enhanced-SERIAL CH343 (COM7)*. Note the **COM number**.
   - The Bluetooth ports (COM3–COM6 on this PC) are **not** the board.
   - If nothing new appears, try another cable (some are charge-only) or install the USB-serial driver that Waveshare links on the board's wiki page.
4. Put that port into the CMake profile's **Environment** (`ESPPORT=COM7`, Step 3).

---

## Part 4 — Build, flash, watch the log

### Step 6: Build

- In the toolbar's configuration dropdown (top right), pick **`esp_intercom.elf`** and click the **hammer** icon (`Ctrl+F9`).
- It should finish with *Build finished*. The first build takes a few minutes; later builds take seconds.

### Step 7: Flash

**Option A — from CLion's toolbar**
1. In the configuration dropdown, pick **`flash`**. CLion creates a configuration for every ESP-IDF target.
2. Click the **hammer** icon (Build), **not ▶ Run**. Run looks for a program to start on the PC and fails with "executable not specified". The hammer builds whatever changed and writes it to the board.
   - The port comes from `ESPPORT`, which must be in the **CMake profile's** Environment (Step 3). An `ESPPORT` entry on the run configuration is ignored by the build.
3. Success looks like: `Hash of data verified.` … `Hard resetting via RTS pin…`

**Option B — from the terminal**
```
cd D:\GIT\esp-intercom\firmware
idf.py -p COM7 flash
```

> **Flashing fails with "Failed to connect"?** Hold the **BOOT** button on the board, tap **RESET**, release BOOT, and flash again.

### Step 8: Watch the serial log

The monitor needs an interactive terminal, so use CLion's terminal (`Alt+F12`):
```
cd D:\GIT\esp-intercom\firmware
idf.py -p COM7 monitor
```
- Quit with **`Ctrl+]`**.
- Build, flash and monitor in one go: `idf.py -p COM7 flash monitor`

**What you should see in the log:**

| Log line | Meaning |
|---|---|
| `chip revision: v3.x` | Silicon revision. If it says `v1.x`, see the note in Step 3. |
| `fermax_io: safe state set …` | Intercom outputs are off |
| `net: connected, ip 192.168.x.x` | Wi-Fi works |
| `net: time synchronised` | Clock is set |
| `transit: WL: NN departures` / `transit: OEBB: updated` | Departure data arrives |

**On the screen:** the clock, the date, and the four Praterstern rows (U2, U1, O, S). Tap a row to see the opposite direction; it switches back after 30 s.

---

## Troubleshooting

| Problem | Fix |
|---|---|
| CMake error *"IDF_PATH not set"* / compiler not found | Toolchain is missing the environment file (Step 2.3), or the profile doesn't use the `ESP-IDF` toolchain (Step 3). |
| CMake hangs or fails while downloading components | Check your internet connection, then **Tools → CMake → Reset Cache and Reload Project**. |
| `fatal: bad config line 2 … micro-ecc` in the output | Harmless warning from the ESP-IDF install. To get rid of it, run `git submodule update --init` inside `C:\esp\v5.5.5\esp-idf`. |
| Screen shows *"WLAN nicht konfiguriert"* | Wi-Fi not set: do Part 2, then flash again. |
| Screen shows *"WLAN verbindet …"* forever | Wrong password, or the network is 5 GHz only. The board's Wi-Fi chip (ESP32-C6) only supports **2.4 GHz**. |
| Board doesn't boot after flashing, log mentions chip revision | You have rev1.x silicon: rebuild with `-DP4_SILICON=rev1_3` (Step 3 note). |
| *"keine Abfahrten"* in the S row | Expected: the S-Bahn Stammstrecke Praterstern – Hauptbahnhof is closed until end of October 2027. Tap the row for Floridsdorf. |
