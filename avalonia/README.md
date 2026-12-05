# Avalonia 客户端

Windows 和 Android 控制端统一使用 Avalonia 12 + .NET 10，共享同一套 C# UI，复用仓库的 C++ 会话层（`core/` + `session/`）。旧 Qt/Flutter 客户端已移除，桌面端入口是 `remoteflash.exe`。

## 目录

| 路径 | 职责 |
|---|---|
| `native/include/remoteflash/rf_ffi.h` | 两种平台共用的 C ABI 声明。 |
| `native/win/` | Windows 实现：`remoteflash_ffi.dll`，包含会话、D3D11VA 解码、D3D11 交换链、NV12/planar 着色器和低级键盘钩子。 |
| `native/android/` | Android 实现：`libremoteflash_ffi.so`，MediaCodec → `ANativeWindow`。 |
| `src/RemoteFlash.Native/` | P/Invoke 绑定、`SessionController`、统计和失败原因。 |
| `src/RemoteFlash.App/` | 共享 UI：控制中心（共享/设备/设置）、会话页、输入映射、HostManager、设置持久化。 |
| `src/RemoteFlash.Desktop/` | Windows head：`NativeControlHost` 子窗口、单实例、托盘。 |
| `src/RemoteFlash.Android/` | Android head：`SurfaceView` 视频层、生命周期和网络回调。 |

## 架构

```
Avalonia 共享 UI (RemoteFlash.App)
        │  SessionController / HostManager
        ▼
   rf_* C ABI
   ├─ Windows: remoteflash_ffi.dll  ── StreamClient + D3D11VA + D3D11 交换链 + 键盘钩子
   └─ Android: libremoteflash_ffi.so ── StreamClient + MediaCodec → ANativeWindow
```

- **控制中心**：`MainViewModel` 管理共享主机、设置、设备历史和最近连接。`HostManager` 启动 `remoteflash_host.exe`，解析 `@event password/device-id/host-fingerprint/relay/state`，异常退出按 1/2/4/8/16/30 秒退避重启；主机进程加入 kill-on-close Job，控制中心退出后不会残留。
- **单实例和托盘**：命名 Mutex + 命名管道转交激活；关闭窗口隐藏到托盘，托盘“退出”才结束进程。
- **视频不走 CPU 拷贝**：Windows 端由 `D3D11VideoRenderer` 创建独立设备和交换链，把 FFmpeg 的 D3D11VA NV12 纹理数组按切片包成两个 SRV 后直接绘制；软件 4:2:0/4:4:4 回退时上传三个 R8 平面。Android 端用 MediaCodec 输出到 `ANativeWindow`。
- **输入用 HID usage**：Avalonia 的 `PhysicalKey` 直接映射到 USB HID usage，不依赖 Windows 扫描码和用户键盘布局。会话页在失焦/窗口失活/断开时发送 `ReleaseAll`；视频有焦点且窗口激活时通过 `rf_set_keyboard_capture` 安装 `WH_KEYBOARD_LL`，Win/Alt+Tab 等全局快捷键只作用于主机。
- **平台接线**：桌面 head 在 `NativeControlHost` 中创建一个 `HTTRANSPARENT` 子窗口，鼠标/键盘仍由 Avalonia 接收；Android head 在 `AvaloniaView` 中加入 `SurfaceView`，由 JNI 把 `Surface` 交给原生会话。

## 构建桌面端

首次配置（在仓库根目录，需要 Visual Studio x64 开发者环境，或像 [dobuild.ps1](../dobuild.ps1) 那样先导入 `vcvars64.bat`）：

```powershell
cmake --preset win-release -DREMOTEFLASH_BUILD_AVALONIA_FFI=ON
cmake --build --preset win-release --target remoteflash_avalonia_ffi
```

产物是 `build/win-release/bin/remoteflash_ffi.dll`。然后构建/运行 Avalonia：

```powershell
dotnet build avalonia/src/RemoteFlash.Desktop/RemoteFlash.Desktop.csproj -c Debug
dotnet run --project avalonia/src/RemoteFlash.Desktop/RemoteFlash.Desktop.csproj
```

`RemoteFlash.Desktop.csproj` 把 `remoteflash_ffi.dll`、`remoteflash_host.exe` 及其 FFmpeg/libsodium/libuv/spdlog DLL 声明为 `None` publish 项，构建和发布都会复制它们；缺少这些文件时构建会直接失败并提示先构建 C++ 目标。若使用其它构建目录：

```powershell
dotnet build ... -p:RemoteflashNativeDir=C:\path\to\bin
```

发布成完整的便携目录：

```powershell
dotnet publish avalonia/src/RemoteFlash.Desktop/RemoteFlash.Desktop.csproj `
  -c Release -r win-x64 --self-contained true -o build/win-release/app
```

`app` 目录不依赖 CMake 的 `bin`，可以直接运行。仓库根目录的 `dobuild.ps1` 会在 CTest 之后执行同样的发布步骤，只改 C++ 时可加 `-SkipAvalonia`；安装包由 `packaging/windows/build_installer.ps1` 从 `app` 和 `bin/remoteflash_service.exe` 组装干净的 `stage` 后生成。

需要 .NET 10 SDK（Avalonia 12 的 `net10.0` 资产）和 Windows x64/arm64。桌面端使用 D3D11；没有可用 GPU 时自动回退 WARP。

## 构建 Android

```bash
dotnet workload install android
# 先生成原生库
cmake -S avalonia/native/android -B build/android-native \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 -DCMAKE_BUILD_TYPE=Release
cmake --build build/android-native
mkdir -p avalonia/src/RemoteFlash.Android/lib/arm64-v8a
cp build/android-native/libremoteflash_ffi.so avalonia/src/RemoteFlash.Android/lib/arm64-v8a/
dotnet publish avalonia/src/RemoteFlash.Android/RemoteFlash.Android.csproj \
  -c Release -f net10.0-android36.0 -p:AndroidPackageFormat=apk \
  -o build/android-apk
```

项目默认 `RuntimeIdentifiers=android-arm64`（.NET 6 以后 `AndroidSupportedAbis` 已不再支持）；不要把它作为 `-p:` 全局属性传给 `publish`，那会传播到 `net10.0` 的 `RemoteFlash.App`/`RemoteFlash.Native` 项目并触发 `MSB3030`。要构建 x86_64 模拟器包，先把对应的 `libremoteflash_ffi.so` 放进 `lib/x86_64/`，再用 `-p:RuntimeIdentifier=android-x64` 覆盖。

APK 的 `ApplicationVersion`（versionCode）和 `ApplicationDisplayVersion` 由 `tools/version.py` 随发布版本同步。

Android 依赖根目录 `vcpkg_installed/arm64-android` 下的 libsodium/libuv；CI 会先构建这些静态库。它与 Windows 预设共用同一个安装根，按 triplet 分子目录。

最低支持 Android 9.0（API 28）：vcpkg 的 `arm64-android` triplet 按 API 28 构建依赖（libsodium 的 `getrandom`、libuv 的 `pthread_getname_np`），原生库必须用同一 `ANDROID_PLATFORM` 链接，`SupportedOSPlatformVersion` 也随之是 28，否则链接会报 undefined symbol。

## Android 发布签名

`.NET Android` 默认用 debug 密钥签名；它只适合本机调试，不能用于分发，不同 CI 机器上还可能生成不同密钥，导致无法覆盖升级。正式 APK 由 CI 用仓库 secrets 里的固定 keystore 签名。

keystore 只需生成一次，生成后务必备份（丢失后无法给已安装用户推送同签名的更新）：

```bash
keytool -genkeypair -v -keystore remoteflash.keystore \
  -alias remoteflash -keyalg RSA -keysize 4096 -validity 10000 \
  -dname "CN=RemoteFlash"
base64 -w0 remoteflash.keystore > remoteflash.keystore.b64
```

Windows 上可以这样转成单行 base64：

```powershell
[Convert]::ToBase64String([IO.File]::ReadAllBytes('remoteflash.keystore')) |
  Set-Content -NoNewline remoteflash.keystore.b64
```

在仓库的 Settings → Secrets and variables → Actions 中配置：

| Secret | 内容 |
|---|---|
| `ANDROID_KEYSTORE_BASE64` | keystore 文件的单行 base64 |
| `ANDROID_KEYSTORE_PASSWORD` | keystore 密码 |
| `ANDROID_KEY_ALIAS` | `keytool -alias`，例如 `remoteflash` |
| `ANDROID_KEY_PASSWORD` | 私钥密码，通常与 keystore 密码相同 |
| `ANDROID_CERT_SHA256`（可选）| 发布证书的 SHA-256，设置后签名校验步骤会比对 |

`ANDROID_CERT_SHA256` 可留空；要固定证书时，从一次签名构建的 `apksigner verify --print-certs` 输出中取 `Signer #1 certificate SHA-256 digest`。

本地签名构建时把密码经环境变量传入，避免出现在命令行和日志里：

```bash
export ANDROID_KEYSTORE_PASSWORD=... ANDROID_KEY_PASSWORD=...
dotnet publish avalonia/src/RemoteFlash.Android/RemoteFlash.Android.csproj \
  -c Release -f net10.0-android36.0 -p:AndroidPackageFormat=apk \
  -p:AndroidKeyStore=true \
  -p:AndroidSigningKeyStore="$PWD/remoteflash.keystore" \
  -p:AndroidSigningKeyAlias=remoteflash \
  -p:AndroidSigningStorePass=env:ANDROID_KEYSTORE_PASSWORD \
  -p:AndroidSigningKeyPass=env:ANDROID_KEY_PASSWORD \
  -o build/android-apk
```

CI 在 `main` 推送、手动触发和 release 构建中使用这些 secrets；`pull_request` 构建不读取 secret，继续用 debug 签名。带 `version` 的 release 构建缺少 secrets 会直接失败，签名校验步骤也会拒绝 debug 证书。滚动 alpha 与正式版共用同一把密钥，配置签名后需要先卸载旧的 debug 安装包才能覆盖升级。

## 已验证与未验证

已验证（Windows 本机环回）：

- 控制中心启动/停止共享、临时密码、设备 ID、指纹、本地地址、后台日志。
- 服务模式管道：`remoteflash_service.exe --console` 的连接快照、`permanent`/`start`/`stop` 命令、非提权 `elevation-required` 回复、`HostManager` 通过服务启动/停止主机，以及控制中心自动连接后的解码/呈现（console 模式，非 SYSTEM 令牌）。
- 永久密码经 stdin 应用，临时密码轮换；主机异常退出后自动重启。
- 控制中心自动连接共享主机：D3D11VA 解码、NV12 呈现、窗口缩放后交换链重建、统计刷新。
- 输入链路：`rf_key_hid`、`rf_mouse_move/button` 经可靠/实时通道到达主机并执行。
- 单实例激活、关闭到托盘、托盘退出；控制中心退出后主机进程结束。
- 1440p / 144 Hz 档：客户端解码/呈现中位 116–122 fps，最高 143 fps；同一轮主机采集/编码中位 113–123 fps（详见会话统计）。
- 账号 API 客户端：对 master 账号面完成注册、登录、设备列表和退出登录环回验证。
- 连接密码缓存：DPAPI blob 写入 `control.json` 并能在下次连接前解密。
- Android APK 发布：`libremoteflash_ffi.so` 打进 ARM64 APK，`rf_cursor` 等新增导出可加载。

未验证（本机没有 Android 真机，且注入进程无法向该桌面投递 Win32 输入）：

- Avalonia 指针/键盘事件到 `SessionView` 处理器的实际路由（主机侧输入已单独验证）。
- 服务模式下的真实 UAC 提示、锁屏/安全桌面和快速用户切换；console 模式只覆盖了管道和主机生命周期。
- `WH_KEYBOARD_LL` 钩子在真实交互桌面上的 Win/Alt+Tab 行为。
- Android 的 `SurfaceView` 层级、触摸事件穿透、宽高比布局、软键盘/IME 输入、Keystore 密码缓存和文件选择器。
- Android MediaCodec 的 4:4:4 探测结果与实际解码；HEVC 4:4:4 仍回退 4:2:0。
- Windows 远端光标由独立的 click-through owner 窗口绘制，需真机核对 DPI、多显示器定位、焦点穿透和全屏切换。
- AMD/NVIDIA/Intel 的 NV12 SRV 兼容性和长时间稳定性。

## 自动化钩子

桌面 head 支持以下环境变量，方便无交互环回验证（正常使用时都不设置）：

| 变量 | 作用 |
|---|---|
| `REMOTEFLASH_HOST` / `REMOTEFLASH_PORT` / `REMOTEFLASH_PASSWORD` | 预填并自动连接。 |
| `REMOTEFLASH_DEVICE_ID` / `REMOTEFLASH_RELAY` / `REMOTEFLASH_RELAY_KEY` | 设备 ID / 中继模式 / 中继访问密钥。 |
| `REMOTEFLASH_ACCOUNT_SERVER` / `REMOTEFLASH_ACCOUNT_EMAIL` / `REMOTEFLASH_ACCOUNT_PASSWORD` | 预填账号服务器和登录表单；自动连接前不会自动登录。 |
| `REMOTEFLASH_STATE_DIR` | 覆盖 `control.json`、`known_hosts` 所在目录。 |
| `REMOTEFLASH_HOST_APPDATA` | 覆盖共享主机的 `%APPDATA%`（主机身份和密码）。 |
| `REMOTEFLASH_HOST_EXE` | 指定 `remoteflash_host.exe` 路径。 |
| `REMOTEFLASH_AUTOSTART_SHARE=1` | 启动后按当前设置开始共享。 |
| `REMOTEFLASH_PERMANENT_PASSWORD` | 自动共享时设置永久密码。 |
| `REMOTEFLASH_ACCEPT_FINGERPRINT=1` | 自动接受首次直连的主机指纹，仅用于测试。 |
| `REMOTEFLASH_AUTOTEST_INPUT=1` | 连接后发送三轮鼠标移动/点击和 A 键，用于验证输入链路。 |
| `REMOTEFLASH_STATS_STDOUT=1` | 每秒把解码/呈现 fps 等统计写到 stdout，便于压测。 |

示例：

```powershell
$env:REMOTEFLASH_STATE_DIR="$PWD\build\rf-cc-state"
$env:REMOTEFLASH_HOST_APPDATA="$PWD\build\rf-cc-host"
$env:REMOTEFLASH_AUTOSTART_SHARE='1'
$env:REMOTEFLASH_PERMANENT_PASSWORD='test12'
dotnet run --project avalonia/src/RemoteFlash.Desktop
```

## 尚未迁移的功能

旧客户端删除后，以下能力仍需在 Avalonia 上补齐：

- 主机到控制端的文件下载、续传和远端目录浏览。
- 安装包/CI 的 Android 产出需要首次真机/流水线验证；签名 APK 的安装和覆盖同签名旧版本尚未在真机核对。

已补齐：账号登录/注册、设备列表、票据申请与刷新、吊销断连、本机共享注册（`account.cert`/`account.id`）、设备证书刷新、解除绑定和按邮箱分享设备；中继 TCP 探测、分享链接/二维码生成与复制/粘贴；Windows 服务模式（管道 + UAC 助手 + 便携回退）；Android/桌面密码缓存；Android 软键盘/全键盘/快捷键、远端光标、宽高比约束、沉浸式全屏、画质预设和文件上传。Windows 远端光标使用独立的 click-through owner 窗口，真机仍需核对 DPI/多显示器定位。

Avalonia 不能把控件画在外来的子 HWND 上，所以统计信息放在视频区域外；Android 的远端光标在 Avalonia 叠加层，Windows 使用独立的 click-through owner 窗口。这些都可以在现有 `SessionController`/`HostManager` 上继续加，不需要改协议层。`TODO.md` 里列了下一步。
