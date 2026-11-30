# remoteflash_flutter

Requires Android 10 (API 29) or newer.

## x86_64 Android emulator

From this directory in PowerShell, with `VCPKG_ROOT` and `ANDROID_NDK_HOME` pointing to the vcpkg checkout and Flutter's Android NDK respectively:

```powershell
$installRoot = Join-Path (Resolve-Path ..) 'vcpkg_installed'
& "$env:VCPKG_ROOT/vcpkg.exe" install --classic libsodium libuv --triplet x64-android "--x-install-root=$installRoot"
flutter build apk --debug --target-platform android-x64
```

The emulator APK is `build/app/outputs/flutter-apk/app-debug.apk`. For an ARM64 device use the `arm64-android` triplet and `--target-platform android-arm64`.

## Getting Started

This project is a starting point for a Flutter application.

A few resources to get you started if this is your first Flutter project:

- [Learn Flutter](https://docs.flutter.dev/get-started/learn-flutter)
- [Write your first Flutter app](https://docs.flutter.dev/get-started/codelab)
- [Flutter learning resources](https://docs.flutter.dev/reference/learning-resources)

For help getting started with Flutter development, view the
[online documentation](https://docs.flutter.dev/), which offers tutorials,
samples, guidance on mobile development, and a full API reference.
