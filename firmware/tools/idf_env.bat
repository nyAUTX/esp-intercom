@echo off
rem ---------------------------------------------------------------------------
rem ESP-IDF environment for CLion (Settings > Toolchains > Add environment > From file).
rem Mirrors the activation script EIM created:
rem   C:\Espressif\tools\Microsoft.v5.5.5.PowerShell_profile.ps1
rem ESP-IDF >= 5.5.3 is required for ESP32-P4 chip revision v3.2 (ECO7), which
rem this board has. If ESP-IDF or its tools are updated, adjust the paths below
rem to match the new activation script.
rem ---------------------------------------------------------------------------

set "IDF_PATH=C:\esp\v5.5.5\esp-idf"
set "IDF_TOOLS_PATH=C:\Espressif\tools"
set "IDF_PYTHON_ENV_PATH=%IDF_TOOLS_PATH%\python\v5.5.5\venv"
set "ESP_IDF_VERSION=5.5"
set "ESP_ROM_ELF_DIR=%IDF_TOOLS_PATH%\esp-rom-elfs\20241011"
set "OPENOCD_SCRIPTS=%IDF_TOOLS_PATH%\openocd-esp32\v0.12.0-esp32-20260424\openocd-esp32\share\openocd\scripts"

set "T=%IDF_TOOLS_PATH%"
set "PATH=%IDF_PYTHON_ENV_PATH%\Scripts;%T%\cmake\3.30.2\bin;%T%\ninja\1.12.1;%T%\riscv32-esp-elf\esp-14.2.0_20260121\riscv32-esp-elf\bin;%T%\riscv32-esp-elf-gdb\17.1_20260402\riscv32-esp-elf-gdb\bin;%T%\openocd-esp32\v0.12.0-esp32-20260424\openocd-esp32\bin;%T%\idf-exe\1.0.3;%T%\esp-rom-elfs\20241011;%IDF_PATH%\tools;%PATH%"
set "T="
