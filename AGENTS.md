# Repository Guidelines

## Project Structure

jj-scrcpy is a Windows x64 fork of scrcpy. The C11 client lives in `app/src/`. Start with `app_tray.c` for tray behavior, `sys/win/` for Windows integration, and `adb/` for device tracking. Runtime icons and images live in `app/data/`.

The Java Android server lives in `server/src/main/java/`. The Windows build bundles a prebuilt `scrcpy-server`, so changes under `server/` need separate Gradle validation. See `scripts/` for build automation and `installer/` for NSIS packaging.

## Build, Test, and Run

Run these commands in PowerShell from the repository root.

- `python scripts\bootstrap-toolchain.py` downloads the Windows toolchain and runtime and creates `.toolchain/build.local.json`.
- `.\scripts\build.ps1 -Tests` builds the client with Meson and Ninja, runs the C tests, and recreates `dist/`. Keep personal files outside that directory. Add `-Release` for a stripped release build.
- `.\dist\jj-scrcpy.exe` launches the staged client. Add `--smoke-test-ms 3000` to exercise the GUI and tray loop for three seconds.
- `.\gradlew.bat :server:testDebugUnitTest :server:checkstyle` runs JUnit 4 tests and Java style checks with the Android SDK configured. Review Checkstyle warnings even when Gradle succeeds.

## Coding Style and Naming

Use four spaces per indentation level in C and Java. In C, use snake_case, prefix shared symbols with `sc_`, and put function return types on their own line. Pair implementation and header files, such as `ui_settings.c` and `ui_settings.h`. Use PascalCase for Java classes and camelCase for methods. Follow `config/checkstyle/checkstyle.xml`.

## Testing Guidelines

Add assertion-based C tests in `app/tests/test_<feature>.c` and register each executable with its required sources in `app/meson.build`. Place Java tests under `server/src/test/java/`, mirroring the source package and naming classes `<ClassName>Test`. For reconnect changes, unplug and reconnect a device and verify that mirroring resumes in the same window.

## Commits and Pull Requests

Recent commits use `feat:` for features and `release:` for version bumps, such as `release: jj-scrcpy v1.0.3`. Keep subjects specific. In pull requests, describe the behavior change, link relevant issues, and list commands and device checks performed. Include screenshots for visible UI changes.
