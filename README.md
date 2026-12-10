# WaxCam

Lightweight native otoscope camera viewer for **Windows** (C++20 + x86_64 Assembly) and **Android** (Kotlin + C++20 NDK), communicating directly with the camera over local Wi-Fi UDP (`192.168.0.10:8032` / `:50000`) — zero ads, zero tracking, zero emulator required.

## Repository Structure

```text
core/       Shared C++20 UDP stream & battery protocol client (Winsock2 + POSIX)
windows/    Windows desktop app (Win32 + GDI+ + x86_64 ASM -> WaxCam.exe, ~355 KB)
android/    Play-Store-ready Android app (Kotlin + JNI/CMake -> APK & AAB)
assets/     Icon generator & multi-resolution waxcam.ico
```

## Build: Windows (`WaxCam.exe`)

Requires `w64devkit` (`g++`, `as`, `windres`, `strip`) or MinGW-w64:

```bat
cd windows
build.bat
```

## Build: Android (APK + Play Store AAB)

Requires Android SDK (API 35), NDK 28 (`28.2.13676358`), CMake `3.31.6`, JDK 21, and Gradle 8.10+:

```bat
cd android
gradle assembleDebug assembleRelease bundleRelease
```

Outputs:
* Debug APK: `android/app/build/outputs/apk/debug/app-debug.apk`
* Release APK: `android/app/build/outputs/apk/release/app-release.apk`
* Play Store Bundle: `android/app/build/outputs/bundle/release/app-release.aab`

## Publishing to Google Play Store (First-Time Checklist)

1. **Back up your upload keystore (`android/waxcam-upload.jks`)** and passwords (`android/keystore.properties`) in a safe place (never commit them to GitHub!).
2. Create an app in [Google Play Console](https://play.google.com/console) named **WaxCam** (`com.waxcam.app`).
3. Host [PRIVACY_POLICY.md](PRIVACY_POLICY.md) on GitHub Pages (or raw GitHub URL) and paste the link into **App content → Privacy policy**.
4. In **App content → Data safety**, declare that the app does **not** collect or share any user data.
5. Upload `android/app/build/outputs/bundle/release/app-release.aab` under **Testing / Production**, add screenshots + the 512×512 icon, and submit for review.
