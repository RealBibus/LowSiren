param(
    [switch]$NoPublish
)

$ErrorActionPreference = "Stop"

$nativeDir = $PSScriptRoot
$rootDir = Split-Path $nativeDir -Parent
$buildDir = Join-Path $nativeDir "build"
$publishDir = Join-Path $rootDir "publish"
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

$gcc = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Recurse -Filter "g++.exe" -ErrorAction SilentlyContinue |
    Select-Object -First 1
if (-not $gcc) { throw "g++.exe not found in WinGet packages" }
$toolDir = $gcc.DirectoryName
$windres = Join-Path $toolDir "windres.exe"
if (-not (Test-Path $windres)) { throw "windres.exe not found next to g++.exe" }

$driverSrc = Join-Path $publishDir "WinRing0x64.sys"
$driverNative = Join-Path $nativeDir "WinRing0x64.sys"
if (-not (Test-Path $driverNative)) {
    if (-not (Test-Path $driverSrc)) { throw "WinRing0x64.sys not found in publish or native" }
    Copy-Item $driverSrc $driverNative -Force
}

& (Join-Path $nativeDir "make-icon.ps1")

Push-Location $nativeDir
try {
    $resObj = Join-Path $buildDir "resource.o"
    & $windres "resource.rc" -O coff -o $resObj
    if ($LASTEXITCODE -ne 0) { throw "windres failed" }

    # MinGW links default-manifest.o automatically. Build our own under that name and put it
    # first on the search path with -B so the custom manifest is used instead of the default one.
    $manifestRc = Join-Path $buildDir "manifest.rc"
    $manifestPath = (Join-Path $nativeDir "app.manifest").Replace('\', '\\')
    Set-Content -Path $manifestRc -Value "1 24 `"$manifestPath`"" -Encoding ASCII
    $manifestObj = Join-Path $buildDir "default-manifest.o"
    & $windres $manifestRc -O coff -o $manifestObj
    if ($LASTEXITCODE -ne 0) { throw "windres manifest failed" }

    $outExe = Join-Path $buildDir "LowSiren.exe"
    $sources = @("main.cpp", "app.cpp", "sensors.cpp", "cooler.cpp", "system.cpp")
    & $gcc.FullName -O2 -std=c++17 -municode -mwindows -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
        "-B$buildDir" `
        -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type `
        @sources $resObj -o $outExe `
        -static -static-libgcc -static-libstdc++ `
        -lgdiplus -ldwmapi -luser32 -lgdi32 -lole32 -luuid -lshell32 -lmsimg32 `
        -ladvapi32 -lws2_32 -lsetupapi -lhid
    if ($LASTEXITCODE -ne 0) { throw "g++ failed" }
} finally {
    Pop-Location
}

Write-Host "Built $(Join-Path $buildDir 'LowSiren.exe')"

if (-not $NoPublish) {
    $running = Get-Process LowSiren -ErrorAction SilentlyContinue
    if ($running) {
        throw "LowSiren is still running (PID $($running.Id -join ', ')); stop it before publishing"
    }
    Copy-Item (Join-Path $buildDir "LowSiren.exe") (Join-Path $publishDir "LowSiren.exe") -Force
    Copy-Item $driverNative (Join-Path $publishDir "WinRing0x64.sys") -Force
    Write-Host "Published to $(Join-Path $publishDir 'LowSiren.exe')"
}
