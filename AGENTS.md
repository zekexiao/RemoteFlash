# remoteflash 开发指南

remoteflash 是远程桌面项目。Windows 主机使用 C++20；Windows 和 Android 控制端统一使用 Avalonia 12 + .NET 10，共用 C++ 会话层。中继由 master 和 forwarder 组成，支持 UDP 和 TCP。

- [README.md](README.md) 说明用户如何安装、构建、部署中继和连接设备。
- [TODO.md](TODO.md) 跟踪待实现和待验证的工作。[Avalonia 客户端说明](avalonia/README.md) 提供桌面/Android 构建和运行步骤。

## 代码入口和进程边界

| 目录 | 职责 |
|---|---|
| `avalonia/` | 唯一的控制端实现。`src/RemoteFlash.App` 是共享 Avalonia UI/控制中心，`RemoteFlash.Desktop` 是 Win32 视频宿主/单实例/托盘，`RemoteFlash.Android` 是 SurfaceView + 生命周期接线。`native/win` 提供 `remoteflash_ffi.dll`（会话、D3D11 解码/呈现、键盘钩子），`native/android` 提供 `libremoteflash_ffi.so`（MediaCodec）。 |
| `host/`、`platform/windows/` | `remoteflash_host.exe`。主机编排在 `host/`，DXGI 采集、D3D11 转换和 FFmpeg 编码适配在 `platform/windows/`。网络线程声明在 `host_network_impl.h`。 |
| `session/`、`core/` | `session/` 是 Windows 与 Android 共用的控制端会话层。`core/` 提供线格式、密码学、可靠重组、授权状态和 libuv 传输，无 UI 依赖；主机与控制端共用 `net_path.h`（路径传输与记录发送）和 `handshake.h`（KeyReply 签名/校验）。 |
| `service/` | 可选 Windows 系统服务 `remoteflash_service.exe`，管理当前控制台会话里的共享主机。 |
| `shared/` | 主机与服务共用的无 UI 头文件：命名管道控制协议 `service_protocol.h` 和状态目录解析 `state_dir.h`。 |
| `relay-forwarder/` | `remoteflash_forwarder`（C++）负责转发，`common.*` 提供共用 libuv 基础设施。 |
| `relay-master/` | `remoteflash_master`（.NET 10）负责注册、查找、配对、管理控制台和可选的账号控制面（`AccountService.cs`）；`Store.cs` 用一个 SQLite 文件保存设备 ID 绑定、账号数据和审计。 |
| `tests/` | CTest 核心测试和独立的 TCP 中继环回测试。 |

控制中心按用户单实例运行（命名 Mutex + 命名管道转交激活），关闭窗口时隐藏到托盘，托盘“退出”才结束进程。`MainViewModel` 持有共享主机、设置、设备历史和当前客户端会话；连接成功后在同一个窗口切到会话页，断开后回到控制中心，共享主机继续运行。

便携模式由 `HostManager` 启动 `remoteflash_host.exe`，继承 kill-on-close Job，解析 `@event password/device-id/host-fingerprint/relay/state`，异常退出按 1/2/4/8/16/30 秒退避重启；永久密码和轮换命令走主机 stdin。设置与设备历史保存在 `%LOCALAPPDATA%\remoteflash\avalonia\control.json`；连接密码可选缓存，Android 用 Keystore、Windows 用 DPAPI 加密后只写 blob，账号 token 和会话票据同样处理。

Windows 视频由 `D3D11VideoRenderer` 创建独立设备和交换链，采样 FFmpeg D3D11VA 的 NV12 纹理数组切片；软件 4:2:0/4:4:4 上传三个 R8 平面。Avalonia 无法在外部子 HWND 上叠加控件，统计信息放在视频区域外，远端光标放在独立的 click-through owner 窗口。

## 协议和网络约定

- 协议变更同时覆盖 Windows 主机、共享控制端会话层及 Android FFI、master 和 forwarder。会话协议 v5 用 X-Wing（ML-KEM-768 + X25519）做后量子密钥交换，单包上限 1200 字节（IPv6 最小 MTU 与 WireGuard 隧道内都装得下），带密钥的 `Hello` 和带签名的 `KeyReply`（含主机 ed25519 公钥）切成两片 `HandshakePart` 发送，稳态 `Hello` 不带密钥。设备 ID 模式用 master 下发的公钥或本地 pin 校验签名；按 IP 直连没有 master，首次连接显示指纹并由用户确认后写入 `known_hosts`，确认前不派生会话密钥、不发加密流量，之后强制验签，未签名或指纹变化的 `KeyReply` 一律拒绝。基础设施魔数仍是 `TFR3`，TCP 使用长度分帧。
- `Register`/`LookupId` 可带 `AccessKey` 或 `Account` 认证尾部：前者是自建中继的部署级 HMAC 密钥，后者是账号控制面签发的设备证书/会话票据。配置密钥或账号公钥后 master 拒绝无凭据请求；未配置时保持开放。配对 token 可带 master 的 HMAC，forwarder 用 `--master-secret` 校验。改动这些长度时同步更新固定字节测试、`relay-master/AccountService.cs` 和 Compose 文档。
- 设备 ID 连接通过 master 查找，可使用 UDP 转发和 TCP 中继。按 IP 连接使用 UDP 直连。中继/直连/TCP 候选的测量、切换和平台网络变化处理见 `session/stream_net.cpp` 与 `host/host_network.cpp`。
- `UvSocket` 承载 UDP 及网络线程的任务，TCP 端点使用 `TcpConn`。网络回调与共享会话状态按线程归属；客户端 DNS 和建连留在网络线程，中继的 libuv 事件循环独立于端点。Windows 上的 `UdpSocket` 等待使用 `WSAPoll`，避免对接收设置 `SO_RCVTIMEO`。
- 授权状态以会话为边界。离散输入、IME 编辑和指定版本粘贴使用有序 `InputOp`，实时指针移动走 `PointerMove`。文件进度以 `FileResult` 的写入结果计算，可靠分片 ACK 只确认重组。
- master 和 forwarder 发布各自的 UDP/TCP 端口，NAT 探测使用 master 的 UDP 端口加 2。维护 [Compose](docker-compose.yml) 时同时检查对外映射和 forwarder 宣告的端口。

## Windows 媒体和输入

- 主机采集链路为 DXGI Desktop Duplication、D3D11 BGRA 到 NV12 转换、FFmpeg AMF/NVENC。AMF 运行时调整码率需要重建编码器和转换器并请求关键帧，提交与输出轮询分离以保持采集线程节奏；NVENC 支持运行时重配置，硬件验收见 [TODO](TODO.md)。
- 有依赖关系的编码帧以完整链处理。丢帧应在编码前进行，或清理依赖链并请求新关键帧。UDP 视频发送按码率节奏发送分片，避免整帧突发。NACK 优先覆盖已证实缺失的中间分片，尾部分片应等待较新的帧或发送宽限期。
- 桌面端零拷贝渲染要让解码器与 Avalonia 原生宿主共用 `D3D11VideoRenderer` 的 D3D11 设备。NV12 纹理数组按切片创建 SRV，以兼容 AMD。
- 输入坐标先按客户端实际视频矩形映射，再按主机采集输出区域还原。失焦时发送 `ReleaseAll`。主机以 Per-Monitor V2 DPI 感知运行，光标位置和形状作为独立的控制消息传输。
- 视频拥有焦点且会话已激活时，客户端安装 `WH_KEYBOARD_LL` 捕获物理按键并下发，Win、Alt+Tab 和其他软件注册的全局快捷键因此只作用于主机；钩子必须在窗口失焦、最小化或会话断开时释放，并放行带 `LLKHF_INJECTED` 的注入事件，避免本机环回回显。`Ctrl+Alt+Del` 和安全桌面不经过该钩子，属于平台限制。

## Windows 服务和凭据

- 服务本身可以随 Windows 启动。共享主机在控制中心发起共享并经过提权授权后启动，以复制的 SYSTEM 令牌运行在当前控制台会话。控制中心保持普通权限，服务通过 `shared/service_protocol.h` 定义的本地命名管道代理命令和状态。Avalonia 的 `HostManager` 优先连接该管道；非提权 `start` 返回 `elevation-required` 后，用 `--service-elevate-start` 一次性 UAC 助手重发，正常控制中心连接保持打开。管道限制交互客户端的会话归属。控制台会话变化时服务会断开旧会话客户端，最后一个客户端断开会停止共享。锁屏、UAC 和用户切换的真机验收见 [TODO](TODO.md)。
- Windows 采集重建前在采集线程调用 `followInputDesktopNow()`；网络线程通过节流的 `followInputDesktop()` 跟随输入桌面，再处理光标和输入工作。
- 安装仅在目标文件缺失时迁移 `device.id`、`identity.key` 和 `password.dat`。服务状态默认放在 `C:\ProgramData\remoteflash`，运行中的服务把收到的永久密码以机器范围 DPAPI 保存到 `permanent.dat`。便携模式使用用户目录和用户范围 DPAPI。在 SYSTEM 主机中，文件接收器以控制台用户身份解析 Downloads 并创建上传文件，后续写入沿用已打开的句柄。
- 桌面会话密码经 `--password-stdin` 交给子进程，永久密码经本地控制通道传入共享主机。临时密码默认在首次接受使用该密码的 `SessionOpen` 后轮换，也可选择按日轮换。身份固定和密码处理语义见 `host/passwords.cpp` 与 `core/include/remoteflash/crypto.h`。
- 桌面日志由 C++ 侧的 spdlog 写入 `%APPDATA%\remoteflash\logs`；服务及其共享主机默认使用 `%ProgramData%\remoteflash\logs`。Avalonia 控制中心另存 `control.json` 和会话 `known_hosts`。`@event` 供父进程解析，临时密码通过 stdout 专用事件和 `consoleOnly` 输出，跳过文件日志。

## Android 接线

- Android 的 `rf_state` 使用 `activated` 表示连接就绪。Avalonia 的 `SessionViewModel` 轮询就绪后再显示会话页。`rf_start` 在 `.NET` 线程池执行，停止和表面切换在 UI 线程，原生解码线程独立持有 `ANativeWindow` 引用并按代次更新。
- MediaCodec 需要在输入队列等待超时后继续排空输出，静止画面的最后一帧也应显示。退到后台时客户端降低媒体配置，前台恢复预设并请求关键帧。
- Avalonia 的文本输入通过 `rf_post_text`（退格、回车和 Tab 转为 `Edit`）发送。Android 用一个隐藏 `TextBox` 聚焦输入法，`TextSync` 对已提交文本做差量并按 140 ms 去抖，避免把组合中的中间文本当成最终输入。Android 剪贴板通过用户触发的动作进行读写，回执语义以 `avalonia/src/RemoteFlash.Android` 和 `native/android/rf_ffi.cpp` 为准。
- 持久化最近连接密码、账号 token 和会话票据使用 Android Keystore 管理的 AES-GCM 密钥（桌面端 DPAPI）。账号页通过 `AccountApi` 登录、列出设备、按票据有效期刷新、注册本机共享（`account.cert`/`account.id`）、刷新设备证书、解除绑定和按邮箱分享；401/403/404 会主动结束会话。服务模式下注册读写通过 `remoteflash_service.exe` 的 `account-pubkey`/`account-cert`/`account-clear`/`restart` 命令完成，便携模式直接写主机状态目录。远端光标由 `rf_cursor` 以显示帧率轮询：Android 绘制在 Avalonia 叠加层，Windows 绘制在独立的 click-through owner 窗口。原生诊断使用 Android logcat，避免依赖 `stderr`。

## 构建和验证

Windows 首次配置和部署步骤维护在 [README.md](README.md)。[dobuild.ps1](dobuild.ps1) 配置/构建 `win-release` 目录、运行 CTest，并把 Avalonia 桌面端发布到 `build/win-release/app`（安装包脚本再从 `app` 和 `bin/remoteflash_service.exe` 组装 `stage`），日志写到 `build_log.txt`；构建输出被运行中的进程锁定时，它会先关闭当前用户的 `remoteflash*` 进程，仅当服务二进制仍被锁定时才以 `-IncludeService` 通过 UAC 停止已安装的 `remoteflash` 服务（服务以 LocalSystem 运行）。主机/服务/FFI 由 CMake 构建；Avalonia 由 .NET 10 SDK 构建（`dotnet publish avalonia/src/RemoteFlash.Desktop -c Release`）。master 由 .NET 10 构建（`relay-master/`，CMake 调用 `dotnet publish` 输出到 `bin/master`，避免与自包含 Avalonia 运行时的 hostfxr 混放）。只构建 forwarder 时可设置 `-DREMOTEFLASH_BUILD_MASTER=OFF`。安装脚本使用 Inno Setup，CI 在 `main` 推送时更新 `alpha` 预发布（Windows 安装包与 arm64 APK 挂在同一处），标签推送时发布 GHCR 中继镜像；[release 工作流](.github/workflows/release.yml) 先校验版本一致再出包。

C++ 代码风格由 [.clang-format](.clang-format) 定义，用 `python tools/format.py` 格式化，`python tools/format.py --check` 只做检查。格式 CI 使用同一检查，要求 clang-format 21（`pip install clang-format==21.1.6` 或 `CLANG_FORMAT` 指向同主版本）。

| 改动范围 | 对应检查 |
|---|---|
| `core/`、线格式和会话状态 | 构建后运行 `ctest --preset win-release --output-on-failure`。协议层适用时核对固定字节样例。`core/` 和 `session/` 的源文件列表在 `cmake/RemoteflashSources.cmake`，Windows 与 Android 构建共用。 |
| master 或 forwarder | CTest 的中继测试：`relay_tcp_e2e`（需要 Python 3 和空闲的 47810/47811 端口）、`relay_access_key_e2e`、`account_e2e`、`admin_e2e`，以及运行 `dotnet test` 的 `relay_master_unit`。 |
| Windows UI、渲染、主机 | 用测试凭据做环回连接，检查会话激活、窗口绘制、输入坐标和失焦行为。高帧率吞吐用 `python tests/video_fps_e2e.py` 核对：`remoteflash_video_sim` 用翻转链全屏呈现 144 Hz 视频式画面，探针按 `--min-fps`（默认 100）判定。Avalonia 环回可用 `REMOTEFLASH_AUTOSTART_SHARE=1`、`REMOTEFLASH_HOST/PORT/PASSWORD` 和 `REMOTEFLASH_STATS_STDOUT=1` 自动共享/连接并记录每秒统计。 |
| UDP 视频丢包、TCP 启动、上传 | 在独立测试进程中使用 `REMOTEFLASH_DROP_PERCENT=5` 模拟客户端 UDP 视频丢包，使用 `REMOTEFLASH_TCP_ONLY=1` 验证客户端通过 TCP 中继建连，或设置 `REMOTEFLASH_TEST_SEND_FILE` 为专用测试文件的路径。端到端弱网验收用 `python tests/weak_network_e2e.py` 启动主机、丢包代理和无头探针，逐档核对激活、帧数、NACK 和路径质量；只做代理可单独运行 `python tools/weak_net_proxy.py --target 127.0.0.1:47800 --loss-h2c 10 --delay-ms 20`。 |
| Android UI 或 FFI | `dotnet workload install android` 后构建 `avalonia/src/RemoteFlash.Android`，先用 `avalonia/native/android` 生成 `libremoteflash_ffi.so`。涉及原生跨端行为时做真机联调。 |

更新文档时把当前使用方式写在 README，协议细节写在 `core/include/remoteflash/protocol.h`、`relay_protocol.h` 和对应固定字节测试，后续工作写在 TODO；代码里能读到的文件布局和实现细节不必再抄进文档。
