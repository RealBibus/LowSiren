# LowSiren

[![GitHub](https://img.shields.io/badge/GitHub-RealBibus%2FLowSiren-181717?logo=github)](https://github.com/RealBibus/LowSiren)
[![Maintained](https://img.shields.io/badge/Maintained-bug%20fixes%20%26%20critical%20patches-yellow)](https://github.com/RealBibus/LowSiren)
[![Windows / Native C++](https://img.shields.io/badge/Windows%20%2F%20Native%20C%2B%2B-00599C?logo=windows&logoColor=white)](https://github.com/RealBibus/LowSiren)

A tiny native Windows app for the **Upsiren Walrus Assassin 90 / 120** cooler. It shows the real
Intel CPU package temperature, drives the cooler's display over USB HID, and lives in the tray.

HID protocol based on the open-source project by **44stickers**:
`Upsiren-Walrus-Assassin-90-120-Lightweight-Software-Alternative-with-0-bloat`.

## What it does

- Reads the real **CPU Package** temperature from Intel's digital thermal sensor (MSR `0x1B1`
  via the bundled WinRing0 driver). If that is unavailable, it falls back to HWiNFO64's VSB
  registry (`HKCU\SOFTWARE\HWiNFO64\VSB`).
- Sends the same integer that is shown in the ring to the cooler, so the window and the cooler
  display always agree.
- One-time UAC on first launch: installs the elevated logon task `LowSiren` and starts the
  elevated instance. Later launches only wake the existing instance over a loopback socket
  (no UAC, no second process).
- The logon task is registered from XML, so Task Scheduler does not stop it when the PC becomes
  idle, when it switches to battery, or after a time limit. It survives the whole session.
- Borderless 340×520 acrylic-blur card with rounded corners, drag anywhere, animated ring/color
  and crossfading labels.
- Window ✕ hides to the tray; monitoring continues in the background. The tray menu has
  **Открыть LowSiren** and **Закрыть LowSiren** (full exit, blanks the cooler display first).
- **Start with Windows** toggle in the window installs/removes the `LowSiren` logon task.
- No telemetry, no web server, no background service.
- Working set stays well under 20 MB (about 4–10 MB visible, about 1–2 MB hidden after trimming).

## Usage

1. Close the official Upsiren software — only one program can own the HID device.
2. Run `publish\LowSiren.exe` and accept the single UAC prompt. The elevated logon task is created
   and the elevated instance starts minimized in the tray.
3. Left-click the tray icon (or run `LowSiren.exe` again) to show the card.
4. Drag the card to move it. Click **✕** to hide it to the tray.

If the built-in sensor is blocked (for example by Memory Integrity), run HWiNFO64 with
**Shared Memory Support** enabled and a CPU package/die temperature sensor active; LowSiren will
pick it up automatically.

The cooler blanking frame on exit is best-effort. If the firmware ignores it, unplugging the
internal USB header is the only hardware off switch.

## Build

Requirements: MinGW-w64 `g++`/`windres` (installed via WinGet) and PowerShell.

```powershell
cd C:\LowSiren\LowSiren\native
.\build.ps1
```

The script builds a statically linked `native\build\LowSiren.exe`, embeds the icon
(`icon.ico`, generated from `..\Assets\icon.png`) and the WinRing0 driver (RCDATA 102), and copies
the result to `..\publish\`.

`build.ps1 -NoPublish` builds without touching `publish`.

## Files

Current implementation (`native\`):

- `main.cpp` — startup order, `--setup-task`, `--minimized`, `--standalone`.
- `app.cpp` / `app.h` — windows, acrylic backplate + layered content, drawing, animations, tray,
  drag, toggle, close button, memory trimming.
- `sensors.cpp` — WinRing0/MSR reader and HWiNFO64 VSB fallback.
- `cooler.cpp` — HID device lookup (VID `0x5131`, PID `0x2007`) and 65-byte temperature packets.
- `system.cpp` — elevation, XML logon task, loopback IPC, paths, debug log.
- `resource.rc` / `app.manifest` — icon, embedded driver, asInvoker manifest.
- `build.ps1` / `make-icon.ps1` — build and icon generation.

The `.cs`/`.axaml` files in the project root are the earlier .NET/Avalonia prototype and are no
longer used. `publish\` contains only `LowSiren.exe` and `WinRing0x64.sys`.

Set `LOWSIREN_DEBUG=1` to write `%TEMP%\LowSiren-native.log`.

---

## License

Licensed under the [RealBibus Source-Available License 1.0](LICENSE). Non-commercial use requires attribution to RealBibus. Commercial use requires prior written agreement and a revenue share of 2–5%.

---

Maintained - bug fixes and critical patches only.
