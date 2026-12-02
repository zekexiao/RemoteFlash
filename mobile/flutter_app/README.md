# RemoteFlash Android 控制端

可通过 IP 或 9 位设备 ID 连接正在共享的 Windows 主机。最低系统版本为 Android 10（API 29）。构建目标包括 ARM64 真机和 x86-64 模拟器。使用设备 ID 时，在应用设置中填写与主机相同的中继地址。[主机与中继部署说明](../../README.md)

## 本地构建与测试

准备 Flutter 3.47.5、JDK 17 和 Android SDK，并安装 Android SDK Platform 36、NDK `28.2.13676358` 和 CMake `3.22.1`。将 `JAVA_HOME` 指向 JDK，将 `ANDROID_HOME` 指向 SDK，将 `ANDROID_NDK_HOME` 指向上述 NDK。将 `VCPKG_ROOT` 指向已初始化的 vcpkg 目录。在 Linux 上安装这两个库还需要系统提供 `autoconf`、`autoconf-archive`、`automake` 和 `libtool`，因为 libsodium 端口会执行 `autoreconf`。

根据设备选择构建目标。Gradle 和原生代码会按目标选择 ABI 及对应的 vcpkg 静态库。[Gradle 配置](android/app/build.gradle.kts) · [原生库配置](android/app/src/main/cpp/CMakeLists.txt)

| 设备 ABI | vcpkg triplet | Flutter 目标 |
|---|---|---|
| `x86_64` | `x64-android` | `android-x64` |
| `arm64-v8a` | `arm64-android` | `android-arm64` |

在本目录用 PowerShell 执行以下命令。以下示例构建 x86-64 模拟器 APK，构建 ARM64 版本时按上表替换两个变量。

```powershell
$triplet = 'x64-android'
$target = 'android-x64'
$installRoot = Join-Path (Resolve-Path ..) 'vcpkg_installed'
& "$env:VCPKG_ROOT\vcpkg.exe" install --classic libsodium libuv --triplet $triplet "--x-install-root=$installRoot"
flutter pub get
flutter test
flutter build apk --debug --target-platform $target
```

调试 APK 位于 `build/app/outputs/flutter-apk/app-debug.apk`。两种 ABI 使用同一个输出路径，分别构建时请先保存前一次的产物。连接设备或启动模拟器后，可运行 `adb install -r build/app/outputs/flutter-apk/app-debug.apk` 安装。模拟器使用 IP 连接同一台电脑上的 Windows 主机时，目标填 `10.0.2.2`。

## 持续集成

[Android 工作流](../../.github/workflows/build-android.yml)在 `main` 推送、拉取请求或手动触发时运行 Flutter 测试，构建 ARM64 release APK，上传 APK 和 SHA-256 校验文件，并在 `main` 推送时把这两个文件挂到与 Windows 安装包共用的 `alpha` 预发行版。当前 CI 产物使用调试签名，供测试使用。正式发布构建通过本地 `android/key.properties` 配置发布签名。x86-64 APK 构建和模拟器运行需在本地验收。

[开发指南](../../AGENTS.md) · [协议](../../PROTOCOL-v3.md) · [已知限制和验收](../../PROTOCOL-v3-implementation.md) · [待办](../../TODO.md) · [AGPL-3.0-only](../../LICENSE)
