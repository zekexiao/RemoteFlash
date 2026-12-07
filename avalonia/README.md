# Avalonia 客户端

Windows、Linux（X11）和 Android 控制端共用一套 Avalonia 12 + .NET 11 UI，通过 `rf_*` C ABI 复用 `core/` + `session/` 的会话层；桌面入口是 `remoteflash.exe`。

## 构建要点

- 桌面端先由 CMake 构建 `remoteflash_avalonia_ffi`（配置时加 `-DREMOTEFLASH_BUILD_AVALONIA_FFI=ON`）产出 `remoteflash_ffi.dll`。`RemoteFlash.Desktop.csproj` 把原生 DLL、主机和 FFmpeg 依赖声明为 publish 项，缺少时构建直接失败；使用其他构建目录时传 `-p:RemoteflashNativeDir=<bin 目录>`。
- 桌面端带 `-r win-x64` 发布时默认 NativeAOT（`PublishAot=true`），托管程序集编进 `remoteflash.exe`，发布目录只留原生 DLL；需要 MSVC x64 环境里的 `link.exe`，`build.ps1` 会自动导入，单独 `dotnet publish` 时先跑 `vcvars64.bat`。`-p:PublishAot=false` 可回到自包含 JIT 发布。`control.json` 的序列化和账号请求体使用 `JsonSerializerContext`/`JsonObject`，新增 JSON 类型时要保持 AOT 可序列化，不要用匿名类型反射序列化。
- Android 先 `dotnet workload install android`，再用 `avalonia/native/android` 生成 `libremoteflash_ffi.so` 放进 `src/RemoteFlash.Android/lib/arm64-v8a/`；x86_64 模拟器包放 `lib/x86_64/` 并用 `-p:RuntimeIdentifier=android-x64` 覆盖。
- 不要把 `RuntimeIdentifiers` 作为 `-p:` 全局属性传给 `publish`：它会传播到 `net11.0` 的 `RemoteFlash.App`/`RemoteFlash.Native` 项目并触发 `MSB3030`。
- 最低支持 Android 9.0（API 28）：vcpkg 的 `arm64-android` triplet 按 API 28 构建 libsodium/libuv，原生库必须用同一 `ANDROID_PLATFORM` 链接，否则报 undefined symbol。
- Linux 桌面端由 `cmake --preset linux-release` 产出 `libremoteflash_ffi.so` 和 `remoteflash_host`，在 Linux 上构建或用 `-r linux-x64` 发布时 `RemoteFlash.Desktop.csproj` 改为打包这两个文件，FFmpeg 和 X11 使用系统库。`Program` 在 Linux 上装 `LinuxSecretStore`、`LinuxVideoHost`（`NativeControlHost` 里的 X11 子窗口，由 `rf_x11_create_video_window` 创建）和空的光标叠加层，远端光标由原生呈现器画进视频帧。NativeAOT 发布需要 `clang` 和 `zlib1g-dev`。
- 仓库根目录的 [build.ps1](../build.ps1) 在 CTest 之后发布桌面端，只改 C++ 时加 `-SkipAvalonia`。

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

## 界面结构

- 控制中心只有三个目的地：「设备」（默认落地页，账号设备、已保存设备和最近连接合并成一个列表，按最近连接排序）、「共享本机」、「设置」（账号、连接方式、本机共享参数、客户端、关于）。桌面用左侧栏，手机用底部栏；`MainViewModel.SelectedTabIndex` 是唯一导航状态，0/1/2 对应这三页。
- 已保存设备（`control.json` 的 `Devices`）有两种形状：`Id` 为 9 位设备 ID（跨网络走中继），或 `Host`+`Port` 为局域网直连地址；两者都用 `ManagedDevice.Key`（设备 ID 或 `host:port`）作为密码缓存键，和 `RecentConnection.Target` 一致。直连设备的首次连接确认指纹写入 `known_hosts`，删除设备不会清除指纹。
- 所有提示（连接密码、快速连接、分享设备、断开确认）都是 `MainView` 里的页内弹层，不开 `Window` 对话框：Android 没有独立对话框窗口。指纹确认同样在页内。
- 会话页的统计、进度和操作条都是围绕视频的独立行，不能覆盖视频矩形；工具栏可隐藏，全屏时自动隐藏，通过顶部手柄恢复。
- 视频宿主（`NativeControlHost`）在握手完成且没有待确认指纹时才创建，创建后立即请求关键帧；握手期间提前创建会让原生子窗口挡住指纹确认。
- 剪贴板按钮只在 Android 显示（桌面自动同步）；断开按钮是危险样式，不是主按钮。

## 外观与主题

- 语义色放在 `App.axaml` 的 `ThemeDictionaries`（浅色、深色各一套），页面和样式只用 `DynamicResource`，所以切换外观只换变量、不换样式。「设置 → 外观与显示」写入 `ControlSettings.Appearance`（0 跟随系统 / 1 浅色 / 2 深色）；`REMOTEFLASH_APPEARANCE=light|dark|system` 只覆盖运行时，不写设置。
- 控件外观交给 Fluent 模板，组件样式在 `Styles/AppStyles.axaml` 里用选择器 + setter 和 Fluent 资源键覆盖（`ToggleSwitch*`、`Button*` 等），不手写整套控件模板。会话页在 `ThemeVariantScope` 里固定深色并使用 `Session*` 画刷，不跟应用外观。
- 窗口标题栏、边框和缩放保持各系统原生：不设 `ExtendClientAreaToDecorationsHint`，也不自绘交通灯；只有会话期间把窗口透明级别降到 `None`。
- 桌面侧栏用 `ExperimentalAcrylicBorder`（`BackgroundSource="Digger"`），根 Grid 不画背景，只有页面列画不透明底。
- Avalonia 类型选择器只匹配控件的 `StyleKey`，不匹配派生类型：`Button.fold` 不会命中 `Avalonia.Controls.Primitives.ToggleButton`，要写 `ToggleButton.fold`（或 `:is(Button)`）。Fluent 的 ToggleButton 主题还会按状态直接给 `PART_ContentPresenter` 设背景并默认左对齐，样式里要按状态重述。

## 限制与注意事项

- Avalonia 不能把控件画在外来的子 HWND 上：统计信息放在视频区域外；Windows 远端光标用独立的 click-through owner 窗口绘制，Android 画在 Avalonia 叠加层。
- Android 的视频 `SurfaceView` 和 Avalonia 自己的渲染 `SurfaceView` 是同一个窗口里的两个 surface，同层时顺序未定义（实际上后加的在上）。`MainActivity` 在窗口 attach 前把 Avalonia 层提到 media overlay 层，会话页和顶层背景在会话期间必须保持透明，否则会盖住画面。
- Android 15 起应用强制 edge-to-edge，`AdjustResize` 不再缩小窗口，软键盘只以 `IInputPane` 的遮罩矩形上报。`MainView` 用 `InputPaneAwareDecorator`（`Behavior="Resize"`）把遮罩高度变成根内容的下内边距，整页和视频区跟着键盘动画一起上移；原生视频 surface 由 Avalonia 布局重新排布，所以画面是被挤压而不是被键盘盖住。旧设备仍由窗口自身缩放，遮罩矩形与页面不相交，不会重复扣减。
- 桌面 head 在 `NativeControlHost` 中创建 `HTTRANSPARENT` 子窗口，鼠标/键盘仍由 Avalonia 接收。Avalonia 会在顶层窗口和视频子窗口之间插入一个 holder 子窗口；holder 也要置为命中测试透明（`WS_EX_TRANSPARENT` 加 `WM_NCHITTEST` 返回 `HTTRANSPARENT`），否则只有滚轮能到 Avalonia（滚轮发给焦点窗口），点击和指针移动会被 holder 吞掉。
- 键盘钩子只在视频有焦点且窗口激活时安装，失焦、最小化或断开时必须释放。
- 输入用 HID usage：Avalonia 的 `PhysicalKey` 直接映射，不依赖 Windows 扫描码和键盘布局。
- 自动化环回用的 `REMOTEFLASH_*` 环境变量只在测试时设置，常用项见 [AGENTS.md](../AGENTS.md) 的验证表。
- 待实现和待验证项见 [TODO.md](../TODO.md)。
