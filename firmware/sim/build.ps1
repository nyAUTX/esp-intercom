# Build the PC simulator (from anywhere):  .\sim\build.ps1   (in firmware/)
# Output: firmware\build-sim\esp_intercom_sim.exe
# Needs CMake, Ninja and a MinGW-w64 gcc. Plain "gcc" on PATH may be Cygwin's (unusable here),
# so this looks for a MinGW one: $env:SIM_CC, gcc on PATH if it targets mingw, Strawberry Perl,
# MSYS2.
param([string]$BuildType = "RelWithDebInfo")
$ErrorActionPreference = "Stop"
$fw = Split-Path -Parent $PSScriptRoot
$build = Join-Path $fw "build-sim"

function Test-MinGW([string]$cc) {
    if (-not $cc -or -not (Test-Path $cc)) { return $false }
    return (& $cc -dumpmachine 2>$null) -match "mingw"
}

$candidates = @($env:SIM_CC) + @(Get-Command gcc -All -ErrorAction SilentlyContinue | ForEach-Object Source) + @(
    "C:\Strawberry\c\bin\gcc.exe", "C:\msys64\ucrt64\bin\gcc.exe", "C:\msys64\mingw64\bin\gcc.exe")
$cc = $candidates | Where-Object { Test-MinGW $_ } | Select-Object -First 1
if (-not $cc) { throw "No MinGW-w64 gcc found. Install Strawberry Perl or MSYS2 (mingw64), or set SIM_CC." }
$ccDir = Split-Path -Parent $cc

# CMake and Ninja: next to the compiler if there (Strawberry ships both), else from PATH.
$cmake = if (Test-Path "$ccDir\cmake.exe") { "$ccDir\cmake.exe" } else { (Get-Command cmake).Source }
$ninja = if (Test-Path "$ccDir\ninja.exe") { "$ccDir\ninja.exe" } else { (Get-Command ninja).Source }
Write-Host "Compiler: $cc"

# The compiler's own directory first, so its as/ld and DLLs are used (not Cygwin's).
$env:PATH = "$ccDir;$env:PATH"
& $cmake -S $PSScriptRoot -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_C_COMPILER=$cc" `
    "-DCMAKE_ASM_COMPILER=$cc" "-DCMAKE_BUILD_TYPE=$BuildType"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& $cmake --build $build
if ($LASTEXITCODE) { exit $LASTEXITCODE }
Write-Host "Built $build\esp_intercom_sim.exe  (run it with --help for the options)"
