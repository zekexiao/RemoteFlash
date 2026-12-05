# Avalonia 客户端

Windows 和 Android 控制端共用一套 Avalonia 12 + .NET 11 UI，通过 `rf_*` C ABI 复用 `core/` + `session/` 的会话层；桌面入口是 `remoteflash.exe`。

## 构建要点

- 桌面端先由 CMake 构建 `remoteflash_avalonia_ffi`（配置时加 `-DREMOTEFLASH_BUILD_AVALONIA_FFI=ON`）产出 `remoteflash_ffi.dll`。`RemoteFlash.Desktop.csproj` 把原生 DLL、主机和 FFmpeg 依赖声明为 publish 项，缺少时构建直接失败；使用其他构建目录时传 `-p:RemoteflashNativeDir=<bin 目录>`。
- Android 先 `dotnet workload install android`，再用 `avalonia/native/android` 生成 `libremoteflash_ffi.so` 放进 `src/RemoteFlash.Android/lib/arm64-v8a/`；x86_64 模拟器包放 `lib/x86_64/` 并用 `-p:RuntimeIdentifier=android-x64` 覆盖。
- 不要把 `RuntimeIdentifiers` 作为 `-p:` 全局属性传给 `publish`：它会传播到 `net11.0` 的 `RemoteFlash.App`/`RemoteFlash.Native` 项目并触发 `MSB3030`。
- 最低支持 Android 9.0（API 28）：vcpkg 的 `arm64-android` triplet 按 API 28 构建 libsodium/libuv，原生库必须用同一 `ANDROID_PLATFORM` 链接，否则报 undefined symbol。
- 仓库根目录的 [dobuild.ps1](../dobuild.ps1) 在 CTest 之后发布桌面端，只改 C++ 时加 `-SkipAvalonia`。

## Android 发布签名

.NET Android 默认用 debug 密钥签名，只适合本机调试：不同 CI 机器可能生成不同密钥，无法覆盖升级。正式 APK 由 CI 用仓库 secrets 里的固定 keystore 签名；带 `version` 的 release 构建缺少 secrets 会直接失败，签名校验步骤也会拒绝 debug 证书。

keystore 只需生成一次，生成后务必备份（丢失后无法给已安装用户推送同签名的更新）：

```bash
keytool -genkeypair -v -keystore remoteflash.keystore \
  -alias remoteflash -keyalg RSA -keysize 4096 -validity 10000 \
  -dname "CN=RemoteFlash"
base64 -w0 remoteflash.keystore > remoteflash.keystore.b64
```

在仓库 Settings → Secrets and variables → Actions 中配置 `ANDROID_KEYSTORE_BASE64`、`ANDROID_KEYSTORE_PASSWORD`、`ANDROID_KEY_ALIAS`、`ANDROID_KEY_PASSWORD`，以及可选的 `ANDROID_CERT_SHA256`（设置后签名校验会比对 `apksigner verify --print-certs` 输出的 `Signer #1 certificate SHA-256 digest`）。本地签名构建把密码经环境变量传入，避免出现在命令行和日志里；`pull_request` 构建不读 secret，继续用 debug 签名。配置签名后需要先卸载旧的 debug 安装包才能覆盖升级。

## 限制与注意事项

- Avalonia 不能把控件画在外来的子 HWND 上：统计信息放在视频区域外；Windows 远端光标用独立的 click-through owner 窗口绘制，Android 画在 Avalonia 叠加层。
- 桌面 head 在 `NativeControlHost` 中创建 `HTTRANSPARENT` 子窗口，鼠标/键盘仍由 Avalonia 接收。
- 键盘钩子只在视频有焦点且窗口激活时安装，失焦、最小化或断开时必须释放。
- 输入用 HID usage：Avalonia 的 `PhysicalKey` 直接映射，不依赖 Windows 扫描码和键盘布局。
- 自动化环回用的 `REMOTEFLASH_*` 环境变量只在测试时设置，常用项见 [AGENTS.md](../AGENTS.md) 的验证表。
- 待实现和待验证项见 [TODO.md](../TODO.md)。
