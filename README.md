# scrcpy-tray

Ultra-lightweight native Windows Android screen mirroring app forked from [Genymobile/scrcpy](https://github.com/Genymobile/scrcpy) v5.2 and inspired by the persistent-window architecture of [Nexusov/scrcpy-seamless](https://github.com/Nexusov/scrcpy-seamless).

## Features

- **Ultra-lightweight & fast**: Pure C11 + Win32 + SDL3 + D3D11VA hardware decoding. No .NET, Electron, or Python runtime required (`scrcpy-tray.exe` ~360 KB; ~12–13 MB working set while waiting).
- **Zero console window**: GUI-only Windows subsystem (`win_subsystem: windows`) and `CREATE_NO_WINDOW` for all `adb.exe` child processes.
- **ADB device selector ComboBox**: Minimal DPI-aware top toolbar above the mirror canvas (`WS_CHILD` sibling windows prevent D3D11 flip-model overdraw) with status indicator and quick refresh/reconnect (`↻`).
- **Seamless waiting & auto-reconnect**: On disconnect, the mirror window stays open, releases decoder/texture memory, trims working set, and automatically resumes mirroring in the same window when the device comes back online via zero-polling `host:track-devices`.
- **System tray integration**: Closing the window hides it to the Windows system tray and frees streaming memory; right-click to switch devices, reconnect, check for updates, or exit.
- **GitHub Releases auto-updater**: Built-in HTTPS update check (`WinHTTP`) with SHA-256 verification (`BCrypt`) against GitHub Releases and silent in-place upgrades via the NSIS installer.

## Installation

Download the latest release from [GitHub Releases](https://github.com/minjjKang/scrcpy-tray/releases/latest):

- **Installer (recommended)**: `scrcpy-tray-Setup-vX.Y.Z-win64.exe`
  - Installs per-user under `%LOCALAPPDATA%\Programs\scrcpy-tray` (no administrator privileges required).
  - Optional Start Menu shortcut, Desktop shortcut, and "Start with Windows (in tray)".
  - Supports clean uninstall via Windows Settings → Apps.
- **Portable**: `scrcpy-tray-vX.Y.Z-win64-portable.zip`
  - Extract anywhere and run `scrcpy-tray.exe`.

## Usage

Standard `scrcpy` options (`-s <serial>`, `--max-size`, `--video-bit-rate`, `--no-audio`, `--always-on-top`, etc.) are supported, plus:

| Flag | Description |
| :--- | :--- |
| `--start-in-tray` | Start minimized in the Windows system tray |
| `--allow-multiple` | Allow multiple instances simultaneously |
| `--legacy` | Run upstream one-shot `scrcpy` mode |
| `--smoke-test-ms <ms>` | Run GUI/tray/waiting loop for `<ms>` ms and exit `0` |

Tray right-click menu:
- **Show Window / Hide to Tray**
- **Devices** (radio-selected active device + connected ADB devices)
- **Reconnect**
- **Check for Updates...** (changes to **Update to vX.Y.Z...** when an update is available)
- **Exit**

## Build & Package from Source (Windows x64)

```powershell
# 1. Bootstrap self-contained toolchain (w64devkit GCC, Meson, Ninja, SDL3, FFmpeg headers, scrcpy v5.2 runtime)
python scripts\bootstrap-toolchain.py

# 2. Build Release binary & run all unit tests
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1 -Release -Tests

# 3. Build NSIS installer, portable ZIP, and SHA256SUMS.txt into out\
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\package-installer.ps1 -Version 1.0.0
```

## Attribution & License

- Based on [Genymobile/scrcpy](https://github.com/Genymobile/scrcpy) v5.2 (Apache-2.0 License).
- Architecture inspired by [Nexusov/scrcpy-seamless](https://github.com/Nexusov/scrcpy-seamless).
- Bundled third-party runtime components (`SDL3`, `FFmpeg`, `adb`, `scrcpy-server`) retain their respective upstream licenses.
