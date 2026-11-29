# remoteflash

低延迟远程桌面：Windows 端（Qt 6 + C++20）+ 自建中继基础设施（可 Docker 部署）。自定义 UDP 协议、硬件编解码、端到端加密、NAT 打洞。

## 特性

- **低延迟**：自定义 UDP 协议（NACK 选择性重传 + 自适应码率帧率），本机实测 capture→render 约 15-20ms
- **硬件编解码**：编码侧 AMF/NVENC/QSV（HEVC/H.264），解码侧 D3D11VA 零拷贝渲染
- **端到端加密**：密码派生密钥 + X25519 握手 + AEAD，中继和转发服务器只见密文
- **设备 ID 直连**：9 位设备 ID（RustDesk 风格），不需要知道对方 IP
- **NAT 打洞**：配对后交换公网 endpoint 尝试直连，成功则流量绕开转发服务器；失败静默留在转发路径
- **强制中继模式**：完全禁用直连，隐藏双方真实 IP
- **多会话并行**：控制台 + 独立会话进程，一窗一设备，可并行控制多台；单个解码崩溃波及其他会话
- **中继水平扩容**：发现服务与转发服务分离，转发服务器可无状态扩缩容

## 架构

```
┌──────────────── Windows 端 ────────────────┐   ┌──────────── 中继基础设施（Linux/Docker）────────────┐
│  remoteflash.exe   控制台（管理/设置/历史/会话） │   │  remoteflash_master     发现服务：注册/查找/配对协调         │
│  remoteflash_client.exe 会话进程（每个连接一个）      │   │  remoteflash_forwarder  转发服务：纯数据平面，可开 N 台      │
│  remoteflash_host.exe   共享后台（采集/编码/注入）    │   │                无状态，从 Bind 数据报自学配对       │
└─────────────────────────────────────────────┘   └────────────────────────────────────────────────────┘
```

进程隔离是刻意的：`remoteflash` 不含任何视频管线，一路会话的解码器/驱动崩溃只影响它自己的窗口。

## 快速开始

### 1. 部署中继（一台有公网 IP 的 VPS）

```bash
git clone <repo> && cd remoteflash
REMOTEFLASH_PUBLIC_IP=<VPS公网IP> docker compose up -d
```

这会启动一个 master（UDP 47810）+ 两个 forwarder（UDP 47811/47812）。小规模用也可以只保留一个 forwarder；大规模时把 forwarder 分散到多台 VPS，各自 `remoteflash_forwarder --master <master地址>` 即可，master 自动轮询分配。

**生产部署务必设置注册密钥**，否则任何能连到 master 的机器都能加入你的转发池：

```bash
REMOTEFLASH_PUBLIC_IP=<VPS公网IP> REMOTEFLASH_FORWARDER_SECRET=<随机长字符串> docker compose up -d
```

手工运行时对应 `remoteflash_master --forwarder-secret <密钥>` 和 `remoteflash_forwarder --master-secret <密钥>`。

### 2. 构建 Windows 端

依赖：Windows + MSVC + Qt 6.7+ + vcpkg（ffmpeg/libsodium/libuv，见 `vcpkg.json`）。

```powershell
.\dobuild.bat
```

首次使用且尚无 `build/win-release` 时，先运行 `cmake --preset win-release`。脚本会完成编译和 CTest，日志保存在 `build_log.txt`。

产物在 `build/win-release/bin/`：`remoteflash.exe`、`remoteflash_client.exe`、`remoteflash_host.exe` 及 Qt 运行时，整个目录拷走即可分发。

### 3. 使用

两台机器都启动 `remoteflash.exe`，在**设置**里填上中继服务器地址（只需主机名/IP，默认端口 47810）。

- **被控端**：主页点"开始共享"，把显示的 9 位设备 ID 和临时密码发给对方（临时密码用后自动失效并轮换，也可设置长期密码用于无人值守访问）
- **控制端**：主页输入 ID + 密码点"连接"——会话在独立窗口中打开，F11 全屏，可同时连接多台
- 也可以直接填 IP 地址连接（局域网内无需中继）
- 连接历史自动记录，一键重连

命令行方式（脚本化）：

```
remoteflash_host --relay <中继地址>                 # 共享后台
remoteflash_client --id <9位ID> --password <密码> --relay <中继地址>
```

## 工作模式

| 模式 | 说明 |
|---|---|
| IP 直连 | 局域网或对端有公网 IP，无需中继，延迟最低 |
| ID + 中继 | 双方都在 NAT 后：先走 forwarder 转发，同时尝试打洞 |
| 打洞升级 | 打洞成功后流量自动切换为 P2P 直连，forwarder 卸载 |
| 强制中继 | `--force-relay` 或设置中勾选：禁用一切直连，隐藏真实 IP |

## 安全模型

- 密码是端到端密钥材料，**永不发送到任何服务器**；中继基础设施只见到密文
- 转发服务器的配对令牌是 128 位随机数，每次配对独立，本身就是授权凭证
- 临时密码持久化保存，用后或每日自动轮换，可随时手动刷新；长期密码永不过期

## 目录结构

```
core/       协议、加密、UDP、组包/重组（静态库）
host/       remoteflash_host：DXGI 采集、硬件编码、输入注入
client/     remoteflash + remoteflash_client：Qt/QML 界面、解码渲染、会话网络
relay/      remoteflash_master + remoteflash_forwarder + 共享内核 + Dockerfile
tests/      core 单元测试
```

## 文档

`AGENTS.md` 记录了面向开发者的架构细节：协议设计、NAT 打洞流程、多进程模型、中继拆分、Docker 部署的网络注意事项等。

## 许可证

本项目采用 [GNU Affero General Public License v3.0](LICENSE)（AGPL-3.0-only）发布。修改后的版本再分发时必须继续以 AGPLv3 提供对应源代码；如果修改版通过网络向用户提供服务，也必须向这些用户提供对应源代码。商业使用本身不被禁止。
