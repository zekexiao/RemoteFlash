# remoteflash 会话协议 v3

本文规定 Windows 主机、桌面与移动控制端、master 和 forwarder 的 v3 线格式与会话语义。部署时各组件须使用配套的 v3 版本。基础设施报文使用 `TFR3`，端点握手使用版本 `3`。接收方丢弃未知基础设施魔数，遇到可识别的端点版本冲突时终止该次连接。协商只使用 v3 格式。当前实现、已知差异和验收记录见 [v3 实现与验证](PROTOCOL-v3-implementation.md)。

## 记录格式与承载

各字段按表中顺序连续编码，无对齐填充。`uN` 和 `iN` 分别表示 N 位无符号和有符号整数，多字节值使用小端。基础设施中的 IPv4 地址和端口使用网络字节序。`bytes` 表示占用记录或应用消息余下字节的数据，除非另有长度字段。

| 承载 | 记录边界 |
| --- | --- |
| UDP | 每个数据报承载一条记录。应用负载最多 1400 字节，包含包头、通道数据和认证标签。满载时计入 8 字节 UDP 头及基本 IP 头，IPv4 总长为 1428 字节，IPv6 为 1448 字节，可在 1492–1500 字节的路径 MTU 下免分片传输。IP 选项、扩展头和隧道封装另计。 |
| TCP | `length:u16, record[length]`，`length` 范围为 1..1400，只计算记录正文。TFR3 和会话记录使用相同分帧。读取端须处理半包和粘包。非法长度、截断或连接阶段不允许的记录终止该连接。 |

会话记录以明文 `PacketHeader` 开头，长度为 12 字节，布局为 `channel:u8, flags:u8, session:u16, seq:u64`。v3 使用 `Control=0` 和 `Video=1`，`Audio=2` 与 `Input=3` 保留，旧输入消息入口已移除。当前发送格式的包头 `flags` 为 0，控制通道的 `session` 为 0，视频通道携带视频会话编号。

### 握手与加密

- 初始 `Hello` 的控制载荷固定为 41 字节，连同包头为 **53 字节**。`flags` 位 0 请求关键帧，位 1 表示 `lastFrameId` 有效。`codecCaps` 位 0 表示 H.264，位 1 表示 HEVC。`natType` 始终占 1 字节，取值为 `0 Unknown`、`1 FullCone`、`2 RestrictedCone`、`3 Symmetric`。
- 明文 `KeyReply` 连同包头为 78 字节，带签名时为 142 字节。`clientPublicKey` 须回显本次 Hello 的临时公钥，`version` 须为 3。设备 ID 模式下，主机的非零 Ed25519 身份公钥来自成功的 `LookupReply`，签名必须有效，且有已保存的公钥时必须匹配。签名原文为 `serverPublicKey[32] || clientPublicKey[32] || version:u8`，共 65 字节。首次使用按设备 ID 保存公钥（TOFU）。按 IP 直连只通过密码证明端点持有会话密钥。收到明确版本冲突时报告版本错误，超时且缺少可验证回复时保留连通性未知的诊断。
- 双方使用 libsodium `crypto_kx_client_session_keys` / `crypto_kx_server_session_keys` 和临时 X25519 密钥对得到收、发方向密钥。每个方向以密码字节为键，对原方向密钥执行 `crypto_generichash`，输出 32 字节作为 AEAD 密钥。
- 初始 Hello 和 KeyReply 明文传输。密钥建立后的 Hello 可加密发送，用于更新元数据和请求关键帧。加密记录为 `PacketHeader || ciphertext || tag[16]`，使用 ChaCha20-Poly1305-IETF，12 字节原始包头同时用作 nonce 和附加认证数据。TCP 长度前缀只用于分帧。每个密钥周期内，同一方向每条新记录的 nonce 必须唯一。接收方在认证成功后按通道检查 64 包重放窗口。更换密钥周期时清除旧队列和重放状态。
- 客户端用加密 `Ping`、主机用加密 `Pong` 完成双向密钥证明。只有同一候选上回显该候选当前 Ping 时间戳的有效 Pong 才能完成证明。应用操作须等到 [SessionOpen 激活](#会话激活与授权) 后执行。

### 控制通道

控制载荷以 `ControlType:u8` 开头。下表列出其后字段，`C` 表示控制端，`H` 表示主机。

| 类型 | 方向 | 类型后的字段与语义 |
| --- | --- | --- |
| `1 Hello` | C → H | `flags:u8, lastFrameId:u32, publicKey[32], codecCaps:u8, natType:u8, version:u8` |
| `2 Ping` | C → H | `clientTsUs:u64` |
| `3 Pong` | H → C | `clientTsUs:u64, hostTsUs:u64` |
| `4 Nack` | C → H，UDP | `frameId:u32, fragCount:u16, bitmap:bytes`。位图长度为 `ceil(fragCount / 8)`，最多 160 字节，置位的分片待重传。 |
| `6 KeyReply` | H → C | `serverPublicKey[32], clientPublicKey[32], version:u8`，有签名时追加 `signature[64]`。 |
| `7 Feedback` | C → H | `windowMs:u32, packetsReceived:u32, packetsLost:u32, framesLost:u32, rttUs:u32, latencyUs:u32`。TCP 保留反馈，丢包计数为零。 |
| `8 CursorPos` | H → C | `x:u16, y:u16, visible:u8, shape:u8`。`visible` 为 0 或 1，`shape` 采用 [`CursorShape`](core/include/remoteflash/protocol.h) 编号，未知或自定义形状用 `Arrow=0`。 |
| `9 ReliableChunk` | 双向 | `messageId:u32, fragIndex:u16, fragCount:u16, payload:bytes`。 |
| `10 ReliableAck` | 双向 | `messageId:u32, bitmap:u64`，位 `i` 确认分片 `i`。 |
| `11 Bye` | 双向 | 空，结束该会话或候选。 |
| `12 PointerMove` | C → H | `auth, pointerSeq:u64, x:u16, y:u16, afterOp:u64`。 |
| `13 ProbeRequest` | C → H，UDP | `id:u64`。 |
| `14 ProbeSent` | H → C，UDP | `id:u64`。 |
| `15 ProbeData` | H → C，UDP | `id:u64, padding[1363]`。 |
| `16 ProbeAck` | C → H，UDP | `id:u64`。 |

`ControlType=5` 保留。加密视频载荷的 24 字节 `VideoHeader` 为 `frameId:u32, fragIndex:u16, fragCount:u16, type:u8, codec:u8, reserved:u16, captureTsUs:u64, frameSize:u32`，后接编码数据。`type` 为 `Delta=0`、`Key=1`，`codec` 为 `H264=0`、`Hevc=1`，`reserved` 发 0。帧大小上限为 64 MiB，单个视频分片最多携带 `1400 − 12 − 24 − 16 = 1348` 字节编码数据。

TCP 保留视频分片边界、关键帧请求和编解码反馈，禁用视频 NACK 与应用层视频分片重传。发送队列必须有界。积压时优先降低采集帧率或码率。如需跳过已编码的依赖链，从新关键帧恢复。控制记录优先于尚未写入 socket 的视频或文件记录，已经提交的同方向字节仍可能造成队头阻塞。

## 设备发现与路径选择

master 默认使用 UDP/TCP 47810，forwarder 默认使用 UDP/TCP 47811，主机 UDP 直连默认端口为 47800。master 的 UDP NAT 探测端口为其主端口加 2。部署可配置服务端口。按 IP 连接使用 UDP 直连，TCP 兜底用于设备 ID 连接。

### TFR3 基础设施报文

每条记录以 `54 46 52 33`（ASCII `TFR3`）和 `type:u8` 开头。`deviceId[9]` 是 9 个 ASCII 数字。`endpoint` 布局为 `ipv4[4], port[2]`。`token[16]` 为 master 每次成功查询生成的 128 位随机配对令牌。表中长度包含 5 字节 TFR3 报头。

| 类型 | 承载 | 类型后的字段 | 字节数 |
| --- | --- | --- | ---: |
| `1 Register` | UDP / TCP | `deviceId[9], hostIdentityKey[32]` | 46 |
| `2 RegisterAck` | UDP / TCP | `status:u8` | 6 |
| `3 LookupId` | UDP / TCP | `deviceId[9]` | 14 |
| `4 LookupReply` | UDP / TCP | `status:u8`。成功时依次追加 `token[16], forwarder:endpoint, hostIdentityKey[32]`。 | 6 或 60 |
| `6 PeerInfo` | UDP | `peer:endpoint` | 11 |
| `7 Punch` | UDP | 空 | 5 |
| `8 ForwarderHello` | UDP / TCP | `listenPort[2], advertiseIpv4[4], unixSeconds:u64, hmac[32]` | 51 |
| `9 PairOffer` | UDP / TCP | `token[16], forwarder:endpoint` | 27 |
| `10 Bind` | UDP / TCP | `token[16]` | 21 |
| `11 NatProbe` | UDP | `cookie[4]` | 9 |
| `12 NatReply` | UDP | `cookie[4], observed:endpoint` | 15 |

`status` 取值为 `0 Ok`、`1 NotFound`、`2 IdCollision`、`3 NoForwarder`。`ForwarderHello` 中宣告地址全零表示采用发送源地址。配置共享密钥时，HMAC-SHA256 覆盖端口、宣告地址和时间戳，master 接受的时钟偏差为 ±300 秒。开放模式下 master 不校验时间戳和 HMAC。

### 候选建立与激活

1. 主机向配置的 master 注册 UDP，并主动建立 TCP 注册连接。主机每 10 秒发 `Register`，forwarder 每 5 秒发 `ForwarderHello`。master 按传输分别登记和查询，主机登记 35 秒、forwarder 登记 20 秒未续期即过期。TCP 注册沿用 UDP 的设备 ID 冲突规则，TCP 连接关闭时只移除该连接拥有的登记。TCP 查询仅匹配 TCP 在线主机和 forwarder。成功查询时，master 向客户端回 `LookupReply`，并在对应传输的注册路径上向主机推送 `PairOffer`。
2. UDP 两端向 forwarder 发送 `Bind` 并定期续发。UDP 绑定空闲 90 秒过期。master 向双方提供 `PeerInfo`，两端可使用 `Punch` 和直连 Hello 尝试升级为直连。NAT 探测通过比较同一 socket 在 master 两个端口观察到的地址及跨端口回包来判断 NAT 类型。强制中继时端点只尝试中继路径。
3. TCP 两端各自建立到指定 forwarder 的出站连接，第一条记录为 `Bind`。同一 token 的两条连接配对后，forwarder 双向原样转发会话记录。等待配对最多 30 秒，已配对的 token 拒绝第三条连接，任一侧关闭时关闭另一侧。TCP 配对仅依赖 TCP 记录。
4. 设备 ID 模式优先尝试 UDP。自首次 UDP 查询起 2 秒内无 UDP 候选完成双向密钥证明时，客户端并行发起一次 TCP 查询，UDP 尝试继续。无法创建 UDP socket 或所有可用 UDP 候选均被系统明确判定无路由时立即开始 TCP。单包丢失、单个端点不可达或查询超时均不足以作出此判定。`LookupReply` 和 `KeyReply` 分别确认收到基础设施回复和握手回复。路径可用性以匹配且通过认证的 `Pong` 为准。
5. UDP 与 TCP 候选各自维护握手密钥和状态。控制端仅在最先完成证明的候选上提交 `SessionOpen`，收到有效回复后才关闭其他候选并执行应用操作。活跃会话持有主机唯一的激活槽，候选握手、超时和迟到的 `PairOffer` 均不得替换它。确认身份或版本不匹配、或收到明确的会话授权拒绝时，结束本次连接。断线后重新握手和协商，清除旧应用操作。

### 首帧超时与满载 UDP 探测

激活 UDP 路径 2 秒后仍未重组出首个完整视频帧，且加密 Ping/Pong 仍通时，客户端可开始本次诊断。首帧一旦重组即结束诊断。首帧之后的静止桌面以及已重组首帧的解码或显示故障，均交由媒体管线处理。

1. 客户端发送 `ProbeRequest`，每轮随机选取独立的 `id`。主机在同一路径发出 `ProbeData`，提交给 UDP socket 后才发送 `ProbeSent`。`ProbeData` 的 UDP 应用负载恰为 `12 + 1 + 8 + 1363 + 16 = 1400` 字节。收到当前会话、当前路径、本次诊断发出的有效 `ProbeData` 即回 `ProbeAck` 并结束诊断，允许上轮的满载包迟到。`ProbeSent` 尚未抵达或 `ProbeAck` 丢失均不影响这一成功结果。
2. 每轮等待 `max(500 ms, 3 × 平滑 RTT)`，最多三轮。路径变化时结束旧诊断并重新计时。三轮均收到相应 `ProbeSent`，且始终没有有效 `ProbeData` 或首帧，才判定该方向的满载 UDP 交付失败。缺少小包响应时探测无结果，心跳持续失联时按普通断线处理。满载探测成功而首帧仍未到时，继续排查采集、编码和重组。
3. 设备 ID 模式切换到 TCP 时建立新会话。客户端先确认凭据仍有效，临时密码已轮换时提示重新输入。主机可为待切换候选配对和握手，应用操作仍受唯一激活槽约束。客户端在 TCP 收到匹配的认证 Pong 后，经旧路径发 `Bye`，再在 TCP 上提交 `SessionOpen`。若旧会话尚未因 Bye 释放，则等待超时并重发相同请求。在释放旧路径前遇到 TCP 准备或认证失败时保留 UDP 会话。收到 TCP 的 SessionOpen 回复后请求关键帧。IP 直连只报告探测结果。当前实现差异见 [路径与探测](PROTOCOL-v3-implementation.md#路径与探测)。

## 可靠应用层

`ReliableChunk` 分片序号从 0 开始。除最后一片外每片为 960 字节，最后一片为 1..960 字节，每条消息最多 64 片、61440 字节，包含应用类型字节及字段。UDP 重传未确认分片。TCP 分片在发送队列接受后只写一次，暂时背压时可重试入队。两者用 `ReliableAck` 的位图回收发送窗口。可靠重组可乱序交付完整消息，应用层自行保证执行顺序和结果。

重组后首字节为 `ReliableApp:u8`。`auth` 固定为 `senderAllowRev:u64, receiverAllowRev:u64`。

| 类型 | 方向 | 类型后的字段与语义 |
| --- | --- | --- |
| `1 SessionOpen` | 双向 | `caps:u32, allow:u32`。请求和成功回复由方向区分，初始授权版本隐含为 1。 |
| `2 AllowUpdate` | 双向 | `revision:u64, allow:u32`。发送完整授权位图，首次更新为 2。 |
| `3 SessionConfig` | C → H | `revision:u64, bitrateCapMbps:u32, fpsCap:u16`。独立的媒体配置版本自 1 递增。同版本或旧版本忽略。更新版本后逐字段应用，码率 1..1000 Mbps，帧率 1..240 FPS，0 或其他越界值仅保留对应字段原值。 |
| `4 FileMeta` | C → H | `auth, fileId:u32, chunkCount:u32, fileSize:u64, nameLen:u16, name[nameLen]`。 |
| `5 FileChunk` | C → H | `auth, fileId:u32, chunkIndex:u32, data:bytes`。 |
| `6 InputOp` | C → H | `auth, seq:u64, kind:u8, body:bytes`。 |
| `7 ClipUpdate` | 双向 | `auth, clock:u64, mode:u8, data:bytes`。 |
| `8 ClipResult` | 双向 | `clock:u64, status:u8`，回给更新的发起端。 |
| `9 FileResult` | H → C | `fileId:u32, part:u32, status:u8`，回执对应元信息或分块。 |
| `10 PasteResult` | H → C | `seq:u64, status:u8`，回执对应 Paste 操作。 |

### 会话激活与授权

`Caps` 表示适配器具备的能力，在会话中固定。`Allow` 表示本端当前授予且有 OS 权限执行的操作。两者共用位定义，方向以控制端与主机为准。

| 位 | 含义 |
| ---: | --- |
| 0 | 物理键 |
| 1 | 文本提交与编辑 |
| 2 | 绝对指针、按钮和滚轮 |
| 3 | 控制端写主机剪贴板 |
| 4 | 主机写控制端剪贴板 |
| 5 | 按指定版本粘贴 |
| 6 | 控制端上传文件 |

保留的 Caps、Allow 位发送为零。接收方忽略保留 Caps 位，拒绝设置保留 Allow 位或超出本端所声明 Caps 的 Allow 快照。`allow=0` 是合法的初始只读状态。有效位为 `localCaps & remoteCaps & localAllow & remoteAllow`，且位 5 依赖位 3。任一初始快照缺失时，有效权限为零。

1. 密钥证明之后，控制端发送本端快照。主机占用唯一的激活槽，保存请求并提交本端快照作为回复。主机提交回复、控制端验证回复后，各自激活并计算有效权限。首个应用操作即可使用 `(1,1)`。按首次使用轮换的临时密码只在主机首次接受使用该密码的 `SessionOpen` 时轮换。该候选的相同请求重放原回复，不同请求是协议错误。重复回复不得重装旧快照。
2. 初始 `allow` 以发送本端 SessionOpen 时为准。采样后的本地授权变化即时生效，激活后通过 `AllowUpdate` 通知对端。等待回复期间按候选暂存较新的授权更新，先安装初始快照，再应用更新，最后按版本检查较早抵达的应用消息。取消候选时清空暂存。
3. `AllowUpdate` 为全量快照。旧版本忽略，同版本同内容幂等，同版本不同内容是协议错误。即使位图相同，更高版本也触发输入状态重置，因为中间可能发生过撤销和重授。本端只在授权发生变化时发布新版本。自动剪贴板同步默认关闭，开关保存在本地。撤销相应方向的授权时须清除对应的 Allow 位。对端清位可向用户显示为对端未授权。
4. 读取或写入系统剪贴板、发送权限相关消息或执行操作前须检查最新有效位。携带 `auth` 的操作还须核对两端版本。等待尚未抵达的较新对端版本或缺失操作时，暂存最多 64 条、合计 256 KiB，最长 5 秒。超出预算须结束会话并释放输入。过期 InputOp 按顺序消费其序号，跳过操作。任一端授权版本变化时主机释放已注入的键和按钮，控制端清空按下状态。授权撤销后清理待执行的剪贴板更新和相应文件句柄。重新授权仅处理新变更或用户主动发送。认证、字段或方向校验失败的报文不得修改应用状态。

## 输入

`InputOp.seq` 每次激活从 1 开始连续递增。发送方不可跳过已分配的序号。主机只执行下一个期望序号，忽略已消费序号，按 [授权暂存预算](#会话激活与授权) 等待缺口。单条操作处理完毕后才处理下一条。控制端失焦时发送 `ReleaseAll`。断线时主机本地释放该会话注入的键和按钮。

| `kind` | `body` | 执行语义 |
| --- | --- | --- |
| `1 Key` | `page:u16, usage:u16, down:u8` | USB HID 键盘页 `0x07`，`down` 为 0 或 1。主机按本地布局映射，左右修饰键独立，重复 down 不增加按住状态。键重复由主机产生。 |
| `2 CommitText` | `utf8:bytes` | 1..4096 字节合法 UTF-8。控制端在本地完成 IME 合成后发送提交文本。 |
| `3 Edit` | `action:u8` | `1 Backspace`、`2 Enter`、`3 Tab`，每条执行一次。 |
| `4 Button` | `button:u8, down:u8, x:u16, y:u16, pointerSeq:u64` | 按钮 0..4 分别为左、右、中、X1、X2，`down` 为 0 或 1。 |
| `5 Wheel` | `dx:i16, dy:i16, x:u16, y:u16, pointerSeq:u64` | 120 单位为一格，正值向右或向上，保留高精度余数。 |
| `6 ReleaseAll` | 空 | 轮到该 `seq` 时无条件执行，可重复调用。 |
| `7 Paste` | `clock:u64` | 按客户端发布的剪贴板版本粘贴。 |

`PointerMove` 使用独立的实时控制记录，`pointerSeq` 每会话从 1 递增。Button 和 Wheel 的 `pointerSeq` 引用最近发出的移动序号，无移动时为 0。它们使用自身坐标执行，并淘汰序号不大于该引用值的待处理移动。`afterOp` 为最近 Button 的 `InputOp.seq`，无 Button 时为 0。主机等到该依赖的序号处理完毕后才应用移动，等待期间只保留最新移动。坐标 0..65535 对应共享画面的首末像素，控制端先去黑边并处理旋转。移动端触控板使用同一组事件。原生多指触摸须另行协商能力。

## 剪贴板与文件

### 文本剪贴板与粘贴

- `ClipUpdate.mode=1 Text` 携带最多 57344 字节合法 UTF-8，零字节表示空字符串。`mode=2 Clear` 表示清空剪贴板，数据必须为空。超长文本不发送，接收端保留原值。同步范围为系统剪贴板纯文本，Linux 对应 `CLIPBOARD`。图片、HTML 和文件列表留给后续能力协商。
- 每端的会话逻辑时钟从 0 开始。收到合法版本后取本地与对端时钟的最大值，发布本地变更时再加 1，不得回绕。按 `(clock, origin)` 全序比较版本，控制端 `origin=0`，主机 `origin=1`。系统写入引发的回调须抑制回送，新的本地复制使旧粘贴版本失效。只具备手动读取能力的平台须等本地用户明确触发读取。
- `ClipResult.status` 为 `0 Applied`、`1 Stale`、`2 Denied`、`3 Failed`。系统剪贴板写入成功后才能报告 `Applied`。当前版本重发时返回原执行结果，避免重复写入系统。可靠层 ACK 仍只表示分片收妥。
- “发送并粘贴”先发送 `ClipUpdate`，收到对应版本的 `Applied` 后才发送有序 `Paste`。主机在执行前须核对授权和当前系统剪贴板版本，本地复制已替换该版本或授权已撤销时跳过。适配器只有在能核对版本且能提交粘贴时才能声明位 5。`PasteResult.status` 为 `0 Committed`（已向 OS 提交）、`1 Stale`、`2 Denied`、`3 Failed`，以操作 `seq` 关联结果。普通 Ctrl+V / Cmd+V 走物理键入口。

### 文件上传

上传要求有效位 6。`nameLen` 范围为 1..512，文件名为 UTF-8。分块索引从 0 起，分块数据上限 57344 字节（56 KiB），除末块外每块为 57344 字节。`chunkCount` 为向上取整的块数，空文件为 0。发送方等 `FileMeta` 的成功结果后才发块，主机按块索引写入对应偏移。

`FileResult.part=0xffffffff` 回应元信息，其余值为分块索引。`status` 为 `0 Accepted`（元信息接受或分块已写入）、`1 Rejected`、`2 Failed`。发送方按成功的 `(fileId, part)` 计进度，失败或拒绝时中止当前传输，空文件在元信息成功时完成。撤权或会话关闭时关闭在途文件句柄，失效版本不得打开文件或写入，重新授权后的重试使用新 `fileId`。

## 互操作固定样例

前两行是完整重组后的应用消息，含应用类型字节。第三行是完整 TCP 字节流，含两字节长度前缀。

| 场景 | 十六进制字节 | 解码结果 |
| --- | --- | --- |
| 只读开会话，本端具备物理键能力 | `01 01 00 00 00 00 00 00 00` | `SessionOpen`，`caps=1`，`allow=0`，隐含授权版本 1 |
| 授予物理键 | `02 02 00 00 00 00 00 00 00 01 00 00 00` | `AllowUpdate`，`revision=2`，`allow=1` |
| 查询设备 123456789 | `0e 00 54 46 52 33 03 31 32 33 34 35 36 37 38 39` | 长度 14，魔数 `TFR3`，`LookupId`，九个 ASCII 数字 |
