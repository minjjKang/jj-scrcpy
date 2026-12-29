# jj-scrcpy

Ultra-lightweight native Windows Android screen mirroring app forked from [Genymobile/scrcpy](https://github.com/Genymobile/scrcpy) v5.2 and inspired by the persistent-window architecture of [Nexusov/scrcpy-seamless](https://github.com/Nexusov/scrcpy-seamless).

## Features

- **Ultra-lightweight & fast**: Pure C11 + Win32 + SDL3 + D3D11VA hardware decoding. No .NET, Electron, or Python runtime required (`jj-scrcpy.exe` ~435 KB; ~12–16 MB working set while waiting).
- **Zero console window**: GUI-only Windows subsystem (`win_subsystem: windows`) and `CREATE_NO_WINDOW` for all `adb.exe` child processes.
- **Windows 11 Fluent design** follows the Windows app theme and high contrast settings. The DPI-aware toolbar includes an ADB device selector, reconnect button, and command panel toggle. The bottom bar shows the connection state and command results.
- **Terminal** opens below the mirror. Select **CMD**, **PowerShell**, or **Serial**, then type directly at the prompt and press Enter. Use Up and Down to recall commands. Each tab keeps its own output, draft and history. **Clear** clears the log and **Reset** stops the current shell and its child processes. Changing the active ADB device resets both shells. For Serial, choose or enter a COM port, select the baud rate and click **Open**. Serial uses 8N1, UTF-8 and CRLF.
- **Commands** lets you add, edit, pin and reorder shortcuts and separators. Choose a **Target** when adding or editing a shortcut. Existing shortcuts default to CMD. Single-line CMD and PowerShell shortcuts use the same sessions as typed commands. The bundled ADB is on PATH and the active device is available as `%dev%` in CMD and `$env:dev` in PowerShell. Multi-line CMD shortcuts run as separate batch jobs and show a result preview in the CMD tab.
- **Panel layout** can be adjusted by dragging the left edge of Commands or the top edge of the terminal. Toggle either panel with its toolbar button. Window size, panel sizes and visibility are saved in `%APPDATA%\jj-scrcpy\settings.ini`.
- **Seamless waiting & auto-reconnect**: On disconnect, the mirror window stays open, shows connection instructions or the current connection status, releases decoder/texture memory, trims working set, and automatically resumes mirroring in the same window when the device comes back online via zero-polling `host:track-devices`.
- **System tray integration**: Closing the window hides it to the Windows system tray and frees streaming memory; right-click to switch devices, reconnect, check for updates, or exit.
- **GitHub Releases auto-updater**: Built-in HTTPS update check (`WinHTTP`) with SHA-256 verification (`BCrypt`) against GitHub Releases and silent in-place upgrades via the NSIS installer.

## Installation

Download the latest release from [GitHub Releases](https://github.com/minjjKang/jj-scrcpy/releases/latest):

- **Installer (recommended)**: `jj-scrcpy-Setup-vX.Y.Z-win64.exe`
  - Installs per-user under `%LOCALAPPDATA%\Programs\jj-scrcpy` (no administrator privileges required).
  - Automatically stops any running `adb.exe` server in the install directory during upgrade/uninstall.
  - Optional Start Menu shortcut, Desktop shortcut, and "Start with Windows (in tray)".
  - Supports clean uninstall via Windows Settings → Apps.
- **Portable**: `jj-scrcpy-vX.Y.Z-win64-portable.zip`
  - Extract anywhere and run `jj-scrcpy.exe`.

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

When publishing a stable release, tag it `vX.Y.Z` and attach the generated `SHA256SUMS.txt` alongside the installer and ZIP. The updater reads the installer version and SHA-256 hash directly from this file without calling the GitHub API.

## Attribution & License

- Based on [Genymobile/scrcpy](https://github.com/Genymobile/scrcpy) v5.2 (Apache-2.0 License).
- Architecture inspired by [Nexusov/scrcpy-seamless](https://github.com/Nexusov/scrcpy-seamless).
- Bundled third-party runtime components (`SDL3`, `FFmpeg`, `adb`, `scrcpy-server`) retain their respective upstream licenses.
