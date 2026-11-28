# esp-intercom firmware

ESP-IDF v5.5 project for the Waveshare ESP32-P4-WIFI6-Touch-LCD-5. See [../docs/PLAN.md](../docs/PLAN.md) for the full design.

## Layout

| Path | Purpose |
|---|---|
| `main/` | `app_main`: start-up order (safe I/O, NVS, display, network) |
| `components/fermax_io/` | Fermax 4+N interface: door opener, buzzer mute, hook, call detect |
| `components/net/` | Wi-Fi through the ESP32-C6 (esp_hosted / esp_wifi_remote), SNTP, timezone |
| `components/ui/` | LVGL screens (currently clock + status) |

## Build and flash (PowerShell)

Activate ESP-IDF (installed by EIM at `C:\esp\v5.5.2`):

```powershell
. 'C:\Espressif\tools\Microsoft.v5.5.2.PowerShell_profile.ps1'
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

The default build targets **rev3.x** silicon (the Waveshare default). If the boot log shows a rev1.x chip (e.g. `chip revision: v1.3`), build the rev1 profile in its own build directory:

```powershell
idf.py -DP4_SILICON=rev1_3 -B build-rev1_3 build
```

## Pin map (Fermax interface)

Configurable under **Fermax 4+N interface** in menuconfig.

| Signal | GPIO | Header pin |
|---|---|---|
| OC1 door opener | 47 | 37 |
| OC2 buzzer mute | 48 | 39 |
| OC3 call detect (in) | 46 | 35 |
| OC4 hook / audio | 32 | 31 |
