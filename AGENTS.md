# remoteflash 开发指南

remoteflash 是远程桌面项目。Windows 端使用 Qt 6 和 C++20，Android 控制端使用 Flutter，两者共用 C++ 会话层。中继由 master 和 forwarder 组成，支持 UDP 和 TCP。

- [README.md](README.md) 说明用户如何安装、构建、部署中继和连接设备。
- [TODO.md](TODO.md) 跟踪待实现和待验证的工作。[Android README](mobile/flutter_app/README.md) 提供移动端构建和运行步骤。

## 代码入口和进程边界

| 目录 | 职责 |
|---|---|
| `control/` | `remoteflash.exe` 控制中心。管理共享、设置、设备历史和会话进程。 |
| `client/` | `remoteflash_client.exe`。Qt Quick 会话窗口、D3D11VA 解码和 `QQuickRhiItem` 渲染。解码入口是 `desktop_decoder.cpp` 和 `video_decoder.cpp`。 |
| `host/`、`platform/windows/` | `remoteflash_host.exe`。主机编排在 `host/`，网络线程声明在 `host_network_impl.h`，实现按会话/传输/应用消息/输入/中继分在 `host_network.cpp`、`host_transport.cpp`、`host_app.cpp`、`host_input.cpp`、`host_relay.cpp`；DXGI 采集、D3D11 转换和 FFmpeg 编码适配在 `platform/windows/`。 |
| `session/`、`core/` | `session/` 是 Windows 与 Android 共用的控制端会话层，网络线程声明在 `net_session.h`，实现按会话/传输/应用消息/输入/中继分在 `net_session.cpp`、`net_transport.cpp`、`net_app.cpp`、`net_input.cpp`、`net_relay.cpp`。`core/` 提供线格式、密码学、可靠重组、授权状态和 libuv 传输，无 Qt 依赖；主机与控制端共用 `net_path.h`（路径传输与记录发送）和 `handshake.h`（KeyReply 签名/校验）。 |
| `service/` | 可选 Windows 系统服务 `remoteflash_service.exe`，管理当前控制台会话里的共享主机。 |
| `relay/` | `remoteflash_forwarder`（C++）负责转发，`common.*` 提供共用 libuv 基础设施。 |
| `relay-go/` | `remoteflash_master`（Go）负责注册、查找、配对、管理控制台和可选的账号控制面（`account.go`）。 |
| `mobile/flutter_app/` | Android 控制端。Flutter 通过 FFI 接入 `session/`，Kotlin 负责平台接线，MediaCodec 输出到 Flutter 纹理。 |
| `tests/` | CTest 核心测试和独立的 TCP 中继环回测试。 |

控制中心按用户单实例运行，使用 `QLockFile` 和同用户 `QLocalServer` 转交激活与连接参数。`SessionLauncher` 为每个连接启动独立 `remoteflash_client.exe`，窗口生命周期归会话进程。便携模式下，控制中心的 kill-on-close Job 管理会话进程和共享主机；服务模式下，共享主机由服务管理。

`control/qml/ControlCenter.qml` 持有全部后端对象和业务规则（设置、共享、连接、历史、中继探测、会话进程、剪贴板），`control/qml/HomePage.qml` 只负责页面切换和侧栏骨架；设置页按共享/连接/账号/日志拆成独立 section 组件。`DeviceModel` 将历史存入 `QStandardPaths::AppDataLocation` 下的 `devices.json`。连接历史以会话进程的 `@event connected`（`ClientStats::activated`）为准，RTT 是独立指标。连接只记入主页的最近连接；设备页仅列出显式添加的 `managed` 设备，最近连接行提供“添加”动作。

两个 Qt 目标使用独立 QML URI（`remoteflashmain` 和 `remoteflash`）。共享 Geist 组件维护在 `shared/qml/`，由 `cmake/RemoteflashQt.cmake` 在配置阶段复制到各模块构建目录；Geist 是 QML 单例，模块使用 `NO_CACHEGEN`。控制中心和会话进程的命令行契约在 `shared/connect_args.h`。

## 协议和网络约定

- 协议变更同时覆盖 Windows 主机、共享控制端会话层及 Android FFI、master 和 forwarder。会话协议 v5 用 X-Wing（ML-KEM-768 + X25519）做后量子密钥交换，单包上限 1200 字节（IPv6 最小 MTU 与 WireGuard 隧道内都装得下）；带密钥的 `Hello`（1224 字节体）和带签名的 `KeyReply`（1249 字节体，含主机 ed25519 公钥）切成两片 `HandshakePart` 发送，稳态 `Hello` 不带密钥，只剩一条 23 字节数据报。设备 ID 模式用 master 下发的公钥或本地 pin 校验签名；按 IP 直连没有 master，首次连接显示指纹并由用户确认后写入 `known_hosts`，确认前不派生会话密钥、不发加密流量，之后强制验签，未签名或指纹变化的 `KeyReply` 一律拒绝。基础设施魔数仍是 `TFR3`，TCP 使用长度分帧。字段、序列号、固定字节样例和授权语义以 `core/include/remoteflash/protocol.h`、`relay_protocol.h` 和 `tests/core_tests.cpp` 为准。
- `Register`/`LookupId` 可带 `AccessKey` 或 `Account` 认证尾部：前者是自建中继的部署级 HMAC 密钥，后者是账号控制面签发的设备证书/会话票据。配置密钥或账号公钥后 master 拒绝无凭据请求；未配置时保持开放。配对 token 可带 master 的 HMAC，forwarder 用 `--master-secret` 校验。改动这些长度时同步更新固定字节测试、`relay-go/account.go` 和 Compose 文档。
- 设备 ID 连接通过 master 查找，可使用 UDP 转发和 TCP 中继。按 IP 连接使用 UDP 直连。中继/直连/TCP 候选的测量、切换和平台网络变化处理见 `session/stream_net.cpp` 与 `host/host_network.cpp`。
- `UvSocket` 承载 UDP 及网络线程的任务，TCP 端点使用 `TcpConn`。网络回调与共享会话状态按线程归属；客户端 DNS 和建连留在网络线程，中继的 libuv 事件循环独立于端点。Windows 上的 `UdpSocket` 等待使用 `WSAPoll`，避免对接收设置 `SO_RCVTIMEO`。
- 授权状态以会话为边界。离散输入、IME 编辑和指定版本粘贴使用有序 `InputOp`，实时指针移动走 `PointerMove`。文件进度以 `FileResult` 的写入结果计算，可靠分片 ACK 只确认重组。
- master 和 forwarder 发布各自的 UDP/TCP 端口，NAT 探测使用 master 的 UDP 端口加 2。中继镜像的 forwarder 依赖 libuv 和 libsodium，master 是静态 Go 二进制。维护 [Compose](docker-compose.yml) 时同时检查对外映射和 forwarder 宣告的端口。

## Windows 媒体和输入

- 主机采集链路为 DXGI Desktop Duplication、D3D11 BGRA 到 NV12 转换、FFmpeg AMF/NVENC。AMF 运行时调整码率需要重建编码器和转换器并请求关键帧。NVENC 支持运行时重配置，硬件验收见 [TODO](TODO.md)。AMF 提交与输出轮询是分离的，保持采集线程的处理节奏。
- 有依赖关系的编码帧以完整链处理。丢帧应在编码前进行，或清理依赖链并请求新关键帧。UDP 视频发送按码率节奏发送分片，避免整帧突发。NACK 优先覆盖已证实缺失的中间分片，尾部分片应等待较新的帧或发送宽限期。
- 桌面端零拷贝渲染要让解码器与 Qt 共用 D3D11 设备。NV12 纹理数组按切片创建 SRV，以兼容 AMD。截图脚本 [winshot.py](winshot.py) 在调用 Win32 截图 API 前设置 DPI 感知，防止缩放下的窗口尺寸被虚拟化。
- 输入坐标先按客户端实际视频矩形映射，再按主机采集输出区域还原。失焦时发送 `ReleaseAll`。主机以 Per-Monitor V2 DPI 感知运行，光标位置和形状作为独立的控制消息传输。
- 视频拥有焦点且会话已激活时，客户端安装 `WH_KEYBOARD_LL` 捕获物理按键并下发，Win、Alt+Tab 和其他软件注册的全局快捷键因此只作用于主机；钩子必须在窗口失焦、最小化或会话断开时释放，并放行带 `LLKHF_INJECTED` 的注入事件，避免本机环回回显。`Ctrl+Alt+Del` 和安全桌面不经过该钩子，属于平台限制。

## Windows 服务和凭据

- 服务本身可以随 Windows 启动。共享主机在控制中心发起共享并经过提权授权后启动，以复制的 SYSTEM 令牌运行在当前控制台会话。控制中心保持普通权限，服务通过 `shared/service_protocol.h` 定义的本地命名管道代理命令和状态。管道限制交互客户端的会话归属。控制台会话变化时服务会断开旧会话客户端，最后一个客户端断开会停止共享。锁屏、UAC 和用户切换的真机验收见 [TODO](TODO.md)。
- Windows 采集重建前在采集线程调用 `followInputDesktopNow()`；网络线程通过节流的 `followInputDesktop()` 跟随输入桌面，再处理光标和输入工作。
- 安装仅在目标文件缺失时迁移 `device.id`、`identity.key` 和 `password.dat`。服务状态默认放在 `C:\ProgramData\remoteflash`，运行中的服务把收到的永久密码以机器范围 DPAPI 保存到 `permanent.dat`。便携模式使用用户目录和用户范围 DPAPI。在 SYSTEM 主机中，文件接收器以控制台用户身份解析 Downloads 并创建上传文件，后续写入沿用已打开的句柄。
- 桌面会话密码经 `--password-stdin` 交给子进程，永久密码经本地控制通道传入共享主机。临时密码默认在首次接受使用该密码的 `SessionOpen` 后轮换，也可选择按日轮换。身份固定和密码处理语义见 `host/passwords.cpp` 与 `core/include/remoteflash/crypto.h`。
- Qt 警告进入应用的 spdlog 处理器。便携应用的默认日志目录是 `%APPDATA%\remoteflash\logs`，服务及其共享主机默认使用 `%ProgramData%\remoteflash\logs`。控制中心设置页的打开和清理操作使用前者。`@event` 供父进程解析，临时密码通过 stdout 专用事件和 `consoleOnly` 输出，跳过文件日志。

## Android 接线

- Android 的 `rf_state` 使用 `activated` 表示连接就绪。Flutter 等待就绪再进入会话页面。`rf_start` 在 Dart isolate 执行，停止工作经平台通道交给 Kotlin 工作线程，原生解码线程独立持有 `ANativeWindow` 引用并按代次更新。
- MediaCodec 需要在输入队列等待超时后继续排空输出，静止画面的最后一帧也应显示。退到后台时客户端降低媒体配置，前台恢复预设并请求关键帧。
- Flutter 计算文本差异，FFI 将退格、回车和 Tab 转为 `Edit`，把文本片段转为 `CommitText`。组成中的文本仍会产生差异。Android 剪贴板通过用户触发的动作进行读写，回执语义以 `mobile/flutter_app/lib/native_session.dart` 和 `rf_ffi.cpp` 的实现为准。
- 持久化最近连接密码使用 Android Keystore 管理的 AES-GCM 密钥。原生诊断使用 Android logcat，避免依赖 `stderr`。

## 构建和验证

Windows 首次配置和部署步骤维护在 [README.md](README.md)。[dobuild.ps1](dobuild.ps1) 构建已有的 `win-release` 目录并运行 CTest，日志写到 `build_log.txt`。构建输出被运行中的进程锁定时，`dobuild.ps1` 先经 `tools/stop_remoteflash.ps1` 关闭当前用户的 `remoteflash*` 进程；服务二进制仍被锁定时再以 `-IncludeService` 通过 UAC 停止已安装的 `remoteflash` 服务（服务以 LocalSystem 运行）。master 由 Go 构建（`relay-go/`），Windows 构建机需要 Go 1.22+；只构建 forwarder 时可设置 `-DREMOTEFLASH_BUILD_GO_MASTER=OFF`。所有 Windows 可执行文件默认输出到 `build/win-release/bin/`，PDB 输出到 `build/win-release/symbols/`。[安装脚本](packaging/windows/build_installer.ps1) 使用 Inno Setup。Windows CI 维护滚动 alpha 预发布，Android CI 构建 arm64 APK 并把产物挂到同一个 alpha 预发布，中继 CI 在 `v*` 标签推送时发布 GHCR 镜像。[relay-image 工作流](.github/workflows/relay-image.yml) 同时为 PR 构建镜像并冒烟运行 master 与 forwarder。版本号以根 `CMakeLists.txt` 为准，用 `python tools/version.py bump patch` 同步 `pubspec.yaml` 和安装器脚本；推送 `vX.Y.Z` 后 [release 工作流](.github/workflows/release.yml) 先校验三处版本一致，再构建安装包和 APK 并创建 GitHub Release。

C++ 代码风格由 [.clang-format](.clang-format) 定义，用 `python tools/format.py` 格式化，`python tools/format.py --check` 只做检查。格式 CI 使用同一检查，要求 clang-format 21（`pip install clang-format==21.1.6` 或 `CLANG_FORMAT` 指向同主版本）。

| 改动范围 | 对应检查 |
|---|---|
| `core/`、线格式和会话状态 | 构建后运行 `ctest --preset win-release --output-on-failure`。协议层适用时核对 v3 的固定字节样例。`core/` 和 `session/` 的源文件列表在 `cmake/RemoteflashSources.cmake`，Windows 与 Android 构建共用。 |
| master 或 forwarder | CTest 的 `relay_tcp_e2e` 运行 `tests/relay_tcp_e2e.py`，需要 Python 3 和空闲的 47810/47811 端口；`relay_access_key_e2e` 验证访问密钥、ID 绑定和 token MAC；`account_e2e` 验证内置账号控制面签发的证书/票据；`admin_e2e` 验证控制台 API 和账号管理；`relay_go_unit` 运行 `go test ./...`。 |
| Windows UI、渲染、主机 | 用测试凭据做环回连接，检查会话激活、窗口绘制、输入坐标和失焦行为。 |
| UDP 视频丢包、TCP 启动、上传 | 在独立测试进程中使用 `REMOTEFLASH_DROP_PERCENT=5` 模拟客户端 UDP 视频丢包，使用 `REMOTEFLASH_TCP_ONLY=1` 验证客户端通过 TCP 中继建连，或设置 `REMOTEFLASH_TEST_SEND_FILE` 为专用测试文件的路径。端到端弱网验收用 `python tests/weak_network_e2e.py` 启动主机、`tools/weak_net_proxy.py` 丢包代理和无头探针，逐档核对激活、帧数、NACK 和路径质量；只做代理可单独运行 `python tools/weak_net_proxy.py --target 127.0.0.1:47800 --loss-h2c 10 --delay-ms 20`。 |
| Android UI 或 FFI | 在 `mobile/flutter_app` 运行 `flutter test`。涉及原生跨端行为时按 [Android 构建说明](mobile/flutter_app/README.md) 构建 APK 并做设备联调。 |

更新文档时把当前使用方式写在 README，协议细节写在 `core/include/remoteflash/protocol.h`、`relay_protocol.h` 和对应固定字节测试，后续工作写在 TODO。
