# remoteflash v3 实现与验证

[v3 协议规范](PROTOCOL-v3.md)规定线格式、状态转换和业务回执。本文按代码入口记录当前实现及已知差异，并按源码基线区分已观察到的验证结果和待验收场景。维护时同步核对 Windows 主机、共享控制端会话层及 Android FFI、master 和 forwarder。发布需要配套的 v3 组件，安装与部署步骤见 [README](README.md)，后续工作见 [TODO](TODO.md)。

## 代码入口与线程边界

| 范围 | 代码入口 | 职责 |
| --- | --- | --- |
| 线格式与密码学 | [protocol.h](core/include/remoteflash/protocol.h)、[relay_protocol.h](core/include/remoteflash/relay_protocol.h)、[crypto.cpp](core/src/crypto.cpp)、[replay_window.h](core/include/remoteflash/replay_window.h) | 会话包头、握手、控制及业务消息、TFR3、方向密钥、AEAD 和认证后的重放检查。互操作向量集中在[协议规范](PROTOCOL-v3.md#互操作固定样例)。 |
| 可靠收发与状态 | [reliable.h](core/include/remoteflash/reliable.h)、[session_state.h](core/include/remoteflash/session_state.h) | 分片与确认位图、授权快照、主机唯一激活槽、有序输入和剪贴板逻辑时钟。重组完成与系统操作结果使用独立回执。 |
| 端点承载 | [record_framing.h](core/include/remoteflash/record_framing.h)、[uv_socket.cpp](core/src/uv_socket.cpp)、[uv_tcp.cpp](core/src/uv_tcp.cpp) | UDP 回调与端点网络任务、TCP 长度分帧与写队列。`TcpConn` 在独立 libuv 循环中接收记录，端点将 TCP 回调交回会话网络线程。写缓冲区由写请求持有到完成回调；唤醒句柄在 `start` 返回前发布，发送与关闭在同一把锁下串行化，`close()` 不会错过唤醒而卡在 `join`。UDP 视频发送队列按 4 MiB 有界，超出时丢弃新视频分片；控制报文由循环线程自身产生，不占该预算。 |
| master 与 forwarder | [master_main.cpp](relay/master_main.cpp)、[forwarder_main.cpp](relay/forwarder_main.cpp)、[common.cpp](relay/common.cpp)、[docker-compose.yml](docker-compose.yml) | 按传输维护登记，分发配对信息，转发记录。Bind 之后同次读取中的后续记录继续交给配对状态处理，配对前的待转发数据有界。部署时同步核对映射与宣告的 UDP/TCP 端口，以及 master 的 UDP NAT 探测端口。 |
| 共享控制端 | [stream_client.h](session/stream_client.h)、[stream_client.cpp](session/stream_client.cpp)、[stream_net.cpp](session/stream_net.cpp) | Windows 与 Android 共用建连、候选、激活、探测、可靠收发及业务队列。会话就绪以 `ClientStats::activated` 为准。Qt 和 Flutter 将业务动作交给 `StreamClient`，网络循环处理发送与回复。 |
| Windows 主机 | [host_network.cpp](host/host_network.cpp)、[passwords.cpp](host/passwords.cpp)、[input_inject.cpp](host/input_inject.cpp)、[clipboard_sync.cpp](host/clipboard_sync.cpp)、[file_receiver.cpp](host/file_receiver.cpp) | 网络循环处理注册、握手、激活和授权，向系统注入输入。剪贴板工作线程读写 OS 并把结果交回网络层。文件回执对应元信息接受或分块写入，保留现有文件名净化、重名分配和部分文件处理。 |
| 视频与桌面控制端 | [host/main.cpp](host/main.cpp)、[packetizer.cpp](core/src/packetizer.cpp)、[reassembler.cpp](core/src/reassembler.cpp)、[video_item.cpp](client/video_item.cpp) | 主机采集、编码与发送，控制端重组、解码和显示。Qt 按实际视频矩形映射坐标并接入物理键、失焦和系统剪贴板。 |
| Android 控制端 | [session_page.dart](mobile/flutter_app/lib/session_page.dart)、[text_sync.dart](mobile/flutter_app/lib/text_sync.dart)、[native_session.dart](mobile/flutter_app/lib/native_session.dart)、[rf_ffi.cpp](mobile/flutter_app/android/app/src/main/cpp/rf_ffi.cpp)、[MainActivity.kt](mobile/flutter_app/android/app/src/main/kotlin/com/remoteflash/remoteflash_flutter/MainActivity.kt) | Flutter 处理触控板、键盘、文本差异及剪贴板菜单，经 FFI 接入共享会话层。平台接线负责原生会话生命周期与视频纹理。 |

端点接收路径依次完成分帧、候选查找、握手或 AEAD 验证、重放检查、可靠重组及业务分发。候选维护自身密钥、包序号和可靠收发状态。状态变更与平台工作队列交接时，应核对会话归属和授权版本。实际执行系统调用之前仍须按规范复核权限，尤其是断线、撤权和会话切换期间。

## 当前实现与规范差异

以下结论来自源码基线 `57d7b2c` 及后续连接恢复改动的代码审阅。运行证据见[验证记录](#验证记录)。

### 路径与探测

| 项目 | 当前行为及差异 | 代码入口 |
| --- | --- | --- |
| UDP 打洞与中继 | 控制端收到主机的 `Punch` 后，在打洞窗口内把 Hello 和 Ping 另发一份到 `directEp`，两份记录独立密封；直连端点收到认证流量后采用该地址。`Bind` 始终发往 forwarder，直连升级后仍保留中继槽。当前主机会记录 NAT 类型，但发送打洞包时没有按类型分支。 | [stream_net.cpp](session/stream_net.cpp)（`sendRecordTo`、`handleUdp`、Hello/Ping 定时发送）、[host_network.cpp](host/host_network.cpp)（`sendPunch`） |
| 握手端点归属 | 主机的 UDP 路径由首个报文来源创建。`Hello` 是明文，只有属于该路径已提交的握手主体（尚无密钥，或公钥一致）才允许更新回复端点；静默 2 秒后允许换主体重新握手，但新主体的地址要等它自己的下一个 `Hello` 才采用。速率限制和日志始终跟随报文的真实来源地址，伪造的 `Hello` 只消耗自己的配额。认证后的记录始终可以更新端点，NAT 重绑定不受影响。 | [host_network.cpp](host/host_network.cpp)（`handleUdp`、`processHello`、`handleEncrypted`） |
| 网络变化后的重连 | 活跃路径 4 秒没有认证流量，或 5 秒没有匹配的 `Pong` 时，控制端结束本地会话并丢弃该路径，不在原地址上无限重握手。`deactivateSession` 重置候选密钥和发现计时，housekeeping 立即重新 `LookupId`，从 master 获取新 token 和 `PeerInfo`，随后按 UDP 优先、2 秒后并行 TCP 的规则重连。主机仍每 10 秒刷新注册，主机自身公网端点变化时最多要等下一次注册；控制端 master 的 DNS 结果和 UDP socket 绑定只在启动时确定。 | [stream_net.cpp](session/stream_net.cpp)（`deactivateSession`、`housekeeping`、`handleUdpLookupReply`）、[host_network.cpp](host/host_network.cpp)（`sendRegistration`） |
| 启动时的 TCP 兜底 | 设备 ID 控制端在两秒内无 UDP 证明时开启 TCP 查询调度，候选未建立时可重复发起查询。UDP socket 打开失败时立即启动 TCP，UDP 发送接口没有逐候选反馈明确无路由的结果。主机本地 UDP 绑定失败会退出网络线程，无法继续 TCP 注册。UDP 绑定成功但链路拦截 UDP 是另一种场景，需要端到端验收。`REMOTEFLASH_TCP_ONLY` 仅强制控制端走 TCP。 | [stream_net.cpp](session/stream_net.cpp)、[host_network.cpp](host/host_network.cpp)、[uv_socket.cpp](core/src/uv_socket.cpp) |
| 活跃 UDP 会话切换到 TCP | 主机有活跃会话时暂存 `PairOffer`，等会话槽释放后才处理。控制端等待 TCP 候选的匹配 Pong，随后才向旧路径发 Bye。两端的等待顺序使当前实现无法完成规范规定的先验证再释放流程。控制端使用现有 `password_` 建立候选，未接入临时密码轮换后的重新输入提示。 | [host_network.cpp](host/host_network.cpp)（`handlePairOffer`、定时处理）、[stream_net.cpp](session/stream_net.cpp)（`Pong`、`requestTcpFailover`） |
| 满载 UDP 探测 | 主机将 `ProbeData` 放入 UDP 发送队列后就可发送 `ProbeSent`，实际 socket 发送结果未反馈。客户端仅匹配当前探测 ID，未接受上轮有效的迟到 `ProbeData`。轮次超时采用最新 RTT 样本，规范采用平滑 RTT。会话激活会重置探测状态，同一候选改用直连地址时未按路径变化重置诊断。 | [host_network.cpp](host/host_network.cpp)（`sendTo`、`ProbeRequest`）、[uv_socket.cpp](core/src/uv_socket.cpp)、[stream_net.cpp](session/stream_net.cpp)（探测消息、`handleUdp`、探测定时器） |
| TCP 背压与优先级 | 端点 `TcpConn` 分设控制与普通队列，各限 1 MiB，优先提交控制记录。forwarder 通过暂停和恢复对侧读取传递背压。可靠分片入队成功后才标记已发送。文件分片也走端点的控制优先队列，与其他可靠消息共享预算，尚未实现规范要求的控制相对文件优先。主机视频分片遭背压拒绝时请求新关键帧，慢读下的降载和依赖链恢复仍需联调。 | [uv_tcp.cpp](core/src/uv_tcp.cpp)、[common.cpp](relay/common.cpp)、[reliable.h](core/include/remoteflash/reliable.h)、[stream_net.cpp](session/stream_net.cpp)、[host/main.cpp](host/main.cpp) |

### 授权与业务

| 项目 | 当前行为及差异 | 代码入口 |
| --- | --- | --- |
| 初始授权 | 共同状态层按初始版本 1 安装快照，拒绝保留 Allow 位及声明能力以外的位。控制端激活时安装主机初始快照、合入提前到达的更新，并在激活结束时刷新 `effectiveAllow_`；主机的本地授权固定，从不发送 `AllowUpdate`，不刷新会让指针移动和主机到控制端的剪贴板整场被拒。控制端还额外发送一次初始版本的 `AllowUpdate`，正常初始版本为 1。相同快照可被幂等接受，规范从版本 2 发变更。 | [session_state.h](core/include/remoteflash/session_state.h)（`RemoteAuthz`）、[stream_net.cpp](session/stream_net.cpp)（`updateEffective`、`activateSession`） |
| 授权变化与暂存 | 主机的本地授权固定为全部已定义位，版本为 1。主机在有效远端版本推进时重置输入状态，文件撤权时关闭在途文件。有序输入使用 64 条、256 KiB、5 秒的预算。主机另存等待授权更新的文件与剪贴板消息，定时丢弃过期项。控制端直接忽略超前版本的剪贴板消息，也未暂存激活前抵达的剪贴板业务消息。跨线程剪贴板写入前的版本复核仍需完善。 | [session_state.h](core/include/remoteflash/session_state.h)（`InputPipeline`）、[host_network.cpp](host/host_network.cpp)（`kHostAllow`、`stashFuture`、`handleAllowUpdate`）、[clipboard_sync.cpp](host/clipboard_sync.cpp)、[stream_net.cpp](session/stream_net.cpp)（`dispatchReliable`） |
| 输入队列与解析 | 若干控制端输入入口将待分配序号的队列限为 256 条，超限时丢弃最旧项。`Edit`、`ReleaseAll` 和 `Paste` 的入口没有统一应用该上限。`InputOp` 解析检查 `CommitText` 的字节长度，完整的 UTF-8 与 `down` 取值验证仍待覆盖。收到未处理的 TCP 消息类型时，部分分发器忽略记录，未采用规范的关闭行为。 | [stream_client.cpp](session/stream_client.cpp)（输入队列）、[protocol.h](core/include/remoteflash/protocol.h)（`parseInputOp`）、[master_main.cpp](relay/master_main.cpp)（TCP 分发） |
| 媒体配置与指针 | 主机独立检查 `SessionConfig` 版本、1..1000 Mbps 码率和 1..240 FPS 帧率，字段越界只影响该字段。Button 和 Wheel 携带事件坐标并引用最近发送的移动序号，`PointerMove.afterOp` 引用最近 Button 的操作序号。Windows 主机依次处理离散输入及移动依赖。 | [host_network.cpp](host/host_network.cpp)（`dispatchApp`、`executeOp`、`handlePointerMove`）、[stream_net.cpp](session/stream_net.cpp)（输入及移动发送） |
| Windows 剪贴板 | 桌面控制端默认关闭自动同步。主机支持接收 Text 和 Clear，读取本地剪贴板时把没有文本映射为空值，非空文本变为空时发送 Clear。Qt 的本地变更回调跳过空文本。共享会话层收到 Clear 时会提前回 `Applied`，主机写入辅助函数也未检查所有 OS 写入调用的结果。空字符串与清空的往返、回执与 OS 结果的一致性仍有差异。 | [clipboard_sync.cpp](host/clipboard_sync.cpp)、[video_item.cpp](client/video_item.cpp)（`pollClipboard`）、[stream_net.cpp](session/stream_net.cpp)（`ClipUpdate`） |
| 指定版本粘贴 | Qt 的粘贴入口请求最近发布的剪贴板版本，共享控制端未等待对应 `ClipResult=Applied`。主机比较已应用版本与剪贴板工作线程记录的本地变更代次，再提交粘贴快捷键。剪贴板变更识别依赖轮询，执行时未直接核对当前 OS 剪贴板版本。`PasteResult` 已按 `InputOp.seq` 关联。 | [video_item.cpp](client/video_item.cpp)（`pasteClipboard`）、[stream_client.cpp](session/stream_client.cpp)（`postPaste`）、[host_network.cpp](host/host_network.cpp)（`doPaste`）、[clipboard_sync.cpp](host/clipboard_sync.cpp) |
| Android 手动剪贴板 | `rf_set_config` 启用手动操作所需的授权，手机剪贴板由用户触发读取或写入。复制远端内容使用已收到的更新，当前没有请求主机立即读取剪贴板的协议消息。Flutter 菜单只写非空文本，空 Text 和 Clear 尚无完整的系统处理。FFI 在取出更新时已报告 `Applied`，早于 Dart 的 `Clipboard.setData` 结果。 | [native_session.dart](mobile/flutter_app/lib/native_session.dart)（`copyRemoteClipboard`、`sendPhoneClipboard`）、[rf_ffi.cpp](mobile/flutter_app/android/app/src/main/cpp/rf_ffi.cpp) |
| Android IME | Flutter 对编辑中的文本计算差异，包括 IME 组合阶段；FFI 将退格、回车、Tab 映射为 `Edit`，把其余文本片段交为 `CommitText`。协议要求本地完成合成后再发送最终提交，当前行为需要用真机输入法确认实际效果。 | [session_page.dart](mobile/flutter_app/lib/session_page.dart)（`_syncTypedText`）、[text_sync.dart](mobile/flutter_app/lib/text_sync.dart)、[rf_ffi.cpp](mobile/flutter_app/android/app/src/main/cpp/rf_ffi.cpp) |

Linux/macOS 原生输入与剪贴板适配留待后续实现。Linux 需映射 evdev，并按桌面环境使用已获准的注入和 `CLIPBOARD` 接口。macOS 需映射虚拟键码并通过系统剪贴板变更计数追踪版本。平台须验证权限授予与撤销、失焦、多布局及 IME，再宣告对应能力。

## 验证记录

### 已观察结果

本地验证记录的源码基线为 `2c4efb0` 加上 CTest 接线改动。这里记录成功的测试目标及其覆盖范围。

| 检查 | 结果 | 覆盖范围 |
| --- | --- | --- |
| Windows `ctest --preset win-release --output-on-failure` | 2/2 通过 | `remoteflash_tests` 运行[核心测试](tests/core_tests.cpp)，含固定字节向量、TCP 分帧、可靠分片的模拟背压、`SecureChannel` 加密与可靠收发、授权快照、激活槽、输入排序、HID 键位映射双向往返、剪贴板消息及探测大小。`relay_tcp_e2e` 运行下一行的中继脚本。 |
| 在 `mobile/flutter_app` 执行 `flutter test` | 21/21 通过 | [Flutter 单元测试](mobile/flutter_app/test/)，含文本差异与分块、虚拟键盘和设置存储。 |
| `tests/relay_tcp_e2e.py`（CTest 的 `relay_tcp_e2e`） | `RELAY TCP E2E PASS` | 本地 master、forwarder 加脚本模拟端点，覆盖 TCP 注册、查询、PairOffer、Bind、双向转发、第三连接拒绝和配对关闭。[脚本](tests/relay_tcp_e2e.py) |
| 客户端键盘捕获（本机 UDP 环回） | 聚焦时独立钩子线程安装并记录 `capture on`；最小化/失焦释放；注入键不再回发；关闭进程干净退出 | 覆盖 `WH_KEYBOARD_LL` 线程、焦点/最小化生命周期和 `LLKHF_INJECTED` 过滤（自动化注入全部带该标志，物理按键捕获需双机验收）。`Ctrl+Alt+Del` 和安全桌面不经过钩子。 |

上述记录的范围是核心与 Flutter 单元测试、TCP 中继模拟端点环回。真实 Windows 或 Android 端点的切换、IME、系统剪贴板、硬件编解码和 WAN 仍待验收。

### 待验收场景

| 环境 | 场景 | 需观察的结果 |
| --- | --- | --- |
| Windows 真端点、WAN | 按 IP 直连，设备 ID 的 UDP 打洞、强制 UDP 中继和 TCP 中继。分别阻断主机、控制端和双方的网络 UDP，从冷启动注册开始。另测主机本地 UDP 绑定失败。 | 记录实际承载并确认会话激活、画面显示、输入和双向文本同步。区分链路阻断与本地绑定失败。 |
| Windows 真端点、可控网络 | UDP/TCP 候选先后完成，UDP 握手超过 2 秒，仅收到 LookupReply、KeyReply 或不匹配的 Pong。 | 正常 UDP 保持优先，延迟时并行查询，仅匹配的认证 Pong 完成候选证明。只激活一次，临时密码只按模式轮换一次。 |
| Windows 真端点、可控网络 | 首帧前满载 UDP 交付失败，小包仍通。另测单轮丢失、迟到满载包、ACK 丢失、途中改换路径、重组后的解码故障及首帧后的静止画面。 | 按规定收集三轮证据，或由首帧和有效满载包结束诊断。切换测试需见到重新认证、TCP 激活和首帧；准备失败时旧会话继续可用。另核对临时密码轮换后的提示以及 Bye 未抵达时的重试。 |
| Windows 双机、网络切换 | 会话建立后断开并恢复一侧接口，或切换 Wi-Fi/蜂窝；分别测仅控制端 NAT 重绑定、仅主机公网端点变化、直连升级后断链、强制 UDP 中继和 TCP 承载。 | 控制端约 4–5 秒内结束旧会话并重新查询 master，取新 token 后重新打洞或走中继/TCP 激活；记录恢复时间、实际承载和旧 token 的绑定清理，确认没有重复会话或无限原地重握手。 |
| Windows 真端点 | 初始只读与初始允许输入，重复 SessionOpen，授权更新先于回复，按住 Ctrl 时撤权和重授，过期操作或配置迟到；激活后双方都不再发送 `AllowUpdate`，检查悬停移动和主机到控制端剪贴板。 | 初始 `(1,1)` 即可使用允许的操作，激活后指针悬停随动、主机到控制端剪贴板可用，不依赖对端补发授权更新；迟到快照不覆盖新状态，撤权释放输入，过期操作按序消费，后续操作继续。 |
| Windows 双机 | 打乱离散输入的抵达顺序，拖动中丢移动包，失焦及断开。测试左右修饰键、本机布局、同时复制、空文本、清空、57344/57345 字节、重复粘贴和粘贴前本地覆盖。 | 拖动和编辑执行顺序正确，释放后无黏键。两侧独立系统剪贴板收敛，业务回执对应系统写入，过期版本不触发粘贴，重复操作按各自 `seq` 关联。 |
| Windows 真端点、慢读 TCP | 分帧边界、断线重连，上传期间输入和撤权，空文件及部分传输失败，慢接收端的媒体背压。 | 队列有界，控制优先，视频从关键帧恢复，文件进度按实际写入计算，旧会话操作不进入新会话。 |
| Android 模拟器、真机 | 按 [Android 构建说明](mobile/flutter_app/README.md) 为对应 ABI 构建 APK。模拟器连 Windows 核对会话和画面，真机验证中文 IME、虚拟键盘、触控板、手动剪贴板、权限和前后台切换。 | 远端执行顺序与输入一致，检查组合阶段和最终提交的次数。系统读写及回执符合当前授权，纹理确有显示。硬件解码需要在设备上核实。 |
| Windows 真机、后续平台 | 核实 Windows DXGI、AMF/NVENC、D3D11VA 与显示链路。待 Linux/macOS 原生适配可用后验收多布局、修饰键、IME、权限撤销及失焦。 | 以真实画面和系统输入结果验收，分别记录平台、硬件及软件版本。 |
| 配套组件、WAN | 验证密码错误、身份 pin 变化、可识别的 v2/v3 版本冲突、forwarder 只登记 UDP 时的 TCP 查询，以及真实网络上的端口映射。 | 身份或版本失败可诊断，TCP 查询只选 TCP 登记，访问端口与 forwarder 的宣告一致。 |

Windows 构建入口 [dobuild.bat](dobuild.bat) 会运行 CTest。后续记录应注明源码版本、用例、承载、操作系统或设备、模拟与真实端点的范围及结果。验收材料可记录状态、授权版本、探测轮次、队列水位、关闭原因和结果码。凭据、配对令牌、输入内容、剪贴板正文和文件数据应从验收材料中省略。
