# WaxCam

Lightweight native otoscope camera viewer for **Windows** (C++20 + x86_64 Assembly) and **Android** (Kotlin + C++20 NDK), communicating directly with the camera over local Wi-Fi UDP (`192.168.0.10:8032` / `:50000`) — zero ads, zero tracking, zero emulator required.

## Ready-to-Use Downloads

* **Windows (`.exe`, ~355 KB):** [dist/WaxCam.exe](dist/WaxCam.exe) — standalone executable, no installer or DLLs required.
* **Android (`.apk`, ~1.15 MB):** [dist/WaxCam.apk](dist/WaxCam.apk) — universal signed APK (`arm64-v8a`, `armeabi-v7a`, `x86_64`, Android 7.0+).

### Quick Start
1. Power on your otoscope device.
2. Connect your Windows PC or Android phone Wi-Fi to the device's hotspot.
3. Open **WaxCam** — video and battery status appear automatically (no Bluetooth needed).

## Repository Structure

```text
dist/       Prebuilt WaxCam.exe (Windows) and WaxCam.apk (Android)
core/       Shared C++20 UDP stream & battery protocol client (Winsock2 + POSIX)
windows/    Windows desktop app (Win32 + GDI+ + x86_64 ASM)
android/    Android app (Kotlin + JNI/CMake)
assets/     Icon generator, multi-res waxcam.ico, and 512x512 PNG
```

## Building from Source

### Windows (`WaxCam.exe`)
Requires `w64devkit` (`g++`, `as`, `windres`, `strip`) or MinGW-w64:

```bat
cd windows
build.bat
```

### Android (`WaxCam.apk`)
Requires Android SDK (API 35), NDK 28 (`28.2.13676358`), CMake `3.31.6`, JDK 21, and Gradle 8.10+:

```bat
cd android
gradle assembleRelease
```
