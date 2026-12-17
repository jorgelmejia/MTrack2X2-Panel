# M-Track 2X2 Control Panel

A lightweight, single-file C++20 / Win32 / Direct2D control panel for the **M-Audio M-Track 2X2** audio interface on Windows 11. It communicates directly with the official driver over Kernel Streaming (`IOCTL_KS_PROPERTY`) with zero external runtime dependencies.

## Screenshots

### Full Panel

![Full Panel](screenshots/full.png)

### MINI Mode

![MINI Mode](screenshots/mini.png)

### Full View (Wide)

![Full Panel Wide](screenshots/full%20wide.png)

## Download

- **Prerequisite:** Official **M-Audio M-Track 2X2 Windows driver (v1.0.13)** installed.
- Download `MTrackPanel.exe` from the [Latest Release](https://github.com/jorgelmejia/MTrack2X2-Panel/releases/latest).

> **Note:** Because `MTrackPanel.exe` is unsigned, Windows SmartScreen may show **"Windows protected your PC"** on first launch. Click **More info** -> **Run anyway** to proceed.

## Features

- **30 Hz dBFS Peak Meters** — Real-time input/output metering on a `-60` to `0 dB` scale with peak-hold ticks and clickable latching clip LEDs (`>= -0.3 dBFS`).
- **Live-Safe Buffer Switching** — Switch buffer sizes (`32`, `64`, `128`, `256`, `512`, `1024` samples) with a live round-trip latency readout in milliseconds and samples.
- **Sample Rate Switching** — Change between `44.1 kHz`, `48 kHz`, `88.2 kHz`, `96 kHz`, `176.4 kHz`, and `192 kHz`.
- **Ableton Live 12 Auto-128 Profile** — Detects Ableton Live 12 and optionally switches the interface to a `128`-sample buffer automatically.
- **Master Volume Control** — Master Windows endpoint volume slider, mute toggle, and mouse-wheel adjustment (`2%` step, hold `Shift` for `5%`).
- **Per-App Volume Mixer** — Live Windows Core Audio session mixer for controlling individual application volumes directly from the panel.
- **Borderless Draggable MINI Mode** — Compact meter-focused layout that can be dragged anywhere by its background.
- **PIN Always-on-Top** — Toggle always-on-top window pinning, remembered across sessions alongside window position and mode settings.
- **Hot-Plug & Sleep/Wake Reconnect** — Automatically reconnects if the interface is unplugged/replugged or after system sleep/wake.
- **Single-Instance Guard** — Prevents duplicate instances; re-launching brings the active panel window to the foreground.
- **System Tray & Windows Startup** — Tray icon with quick-access menu and a **Launch at Windows Startup** option using the `--tray` flag to start minimized.

## Requirements

- **Windows 11** (x64)
- **Official M-Audio M-Track 2X2 driver** installed
- **Visual Studio 2022 C++ Build Tools** (required only if building from source)

## Building from Source

1. Open the **x64 Native Tools Command Prompt for VS 2022**.
2. Change into the repository directory and run `build.bat`:

```bat
build.bat
```

The standalone executable will be built at `build\Release\MTrackPanel.exe`.

## License

Licensed under the [MIT License](LICENSE).

## Disclaimer

This is an unofficial community utility and is **not affiliated with, endorsed by, or supported by M-Audio or inMusic**. No vendor binaries, drivers, or proprietary assets are included in this repository.
