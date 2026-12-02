# remoteflash

RemoteFlash 可从 Windows 或 Android 控制 Windows 电脑。局域网可通过 IP 直连，跨网可通过 9 位设备 ID 和自建中继连接。中继可部署在 Linux 上。

## 架构与平台

- **Windows 控制中心**（`control/`）的 `remoteflash.exe` 管理设备、设置、历史和共享。每个连接由 `remoteflash_client.exe`（`client/`）在独立进程和窗口中运行。可同时控制多台设备，单个解码进程崩溃只会结束对应会话。
- **Windows 共享主机**（`remoteflash_host.exe`，位于 `host/`）使用 DXGI 采集，使用 AMF 或 NVENC 编码 HEVC/H.264。Windows 控制端使用 D3D11VA 解码，Android 控制端使用 MediaCodec 解码。[Android 构建说明](mobile/flutter_app/README.md)
- **中继**（`relay/`）由 `remoteflash_master` 负责发现、注册和配对，`remoteflash_forwarder` 转发会话流量。可以部署多个转发服务，发现服务在可用转发服务之间轮询分配新配对。Windows 和 Android 控制端共用 `core/` 和 `session/` 的协议及会话代码。

## 部署中继

在装有 Docker Compose 的服务器上，从仓库根目录执行。将示例地址换成控制端和共享主机都能访问的公网 IPv4 地址，并输入此部署专用的高强度随机密钥。保留该密钥供后续部署使用。

```bash
export REMOTEFLASH_PUBLIC_IP='203.0.113.10'
read -rsp '请输入中继注册密钥 ' REMOTEFLASH_FORWARDER_SECRET
printf '\n'
REMOTEFLASH_FORWARDER_SECRET="${REMOTEFLASH_FORWARDER_SECRET:?请提供部署专用密钥}" \
  docker compose up -d
```

| 用途 | 公网端口 |
|---|---|
| 发现、注册和配对 | `47810/udp`、`47810/tcp` |
| NAT 探测 | `47812/udp` |
| 两个转发服务 | `47811/udp`、`47811/tcp`、`47813/udp`、`47813/tcp` |

在防火墙和端口映射中放行对应端口。Compose 内置的固定密钥只用于开发。手动部署时，给 master 的 `--forwarder-secret` 和每个 forwarder 的 `--master-secret` 设置相同密钥。该密钥用于转发服务注册，设备连接仍使用共享主机的访问密码。[Compose 配置](docker-compose.yml)

### 预编译镜像

[relay-image 工作流](.github/workflows/relay-image.yml)在 GitHub 上构建 `relay/Dockerfile`，把包含 master 和 forwarder 的多架构镜像（amd64、arm64）推送到 GitHub Container Registry。推送 `v*` 标签即发布：

```bash
git tag v1.2.3
git push origin v1.2.3
```

| 触发 | 镜像标签 |
|---|---|
| `v1.2.3` 标签 | `1.2.3`、`1.2`、`1`、`latest`、`sha-<commit>` |
| 推送到 `main` | `main`、`edge`、`sha-<commit>` |
| Pull request | 只构建并冒烟运行，不推送 |

服务器上改用发布用 Compose 文件，不再本地编译，并可用 `REMOTEFLASH_RELAY_IMAGE` 固定版本或摘要：

```bash
export REMOTEFLASH_PUBLIC_IP='203.0.113.10'
read -rsp '请输入中继注册密钥 ' REMOTEFLASH_FORWARDER_SECRET
REMOTEFLASH_FORWARDER_SECRET="$REMOTEFLASH_FORWARDER_SECRET" \
  docker compose -f docker-compose.release.yml up -d
```

GHCR 包默认私有，首次发布后把包设为 public，或在服务器上执行 `docker login ghcr.io`。缺少 `REMOTEFLASH_PUBLIC_IP` 或注册密钥时 Compose 会直接报错退出。端口与 `docker-compose.yml` 相同。跟踪 `latest` 时需要先拉取新镜像：

```bash
docker compose -f docker-compose.release.yml pull
docker compose -f docker-compose.release.yml up -d
```

## 构建 Windows 端

准备 Visual Studio 2026 的 MSVC x64 C++ 工具链、CMake 3.25 或更新版本、Ninja、Git、已初始化的 vcpkg，以及带 `qtshadertools` 模块的 Qt 6.10.3 `msvc2022_64`。在 Visual Studio 的 **x64 Native Tools Command Prompt** 中从仓库根目录执行。将示例 vcpkg 路径换成实际路径。

```bat
set "VCPKG_ROOT=C:\vcpkg"
cmake --preset win-release
cmake --build --preset win-release
ctest --preset win-release
```

[构建预设](CMakePresets.json)默认查找 `C:/Qt/6.10.3/msvc2022_64`。Qt 安装在其他位置时，在配置命令末尾加上 `"-DCMAKE_PREFIX_PATH=实际的 Qt 安装路径"`。vcpkg 依赖见[清单](vcpkg.json)。使用默认 Visual Studio Community 安装路径时，首次配置完成后也可运行 [dobuild.bat](dobuild.bat) 构建和测试，日志写入 `build_log.txt`。

从 `build/win-release/bin/` 启动 `remoteflash.exe`。便携分发时保留整个目录及其 Qt 运行时，目标机器需安装 x64 Microsoft Visual C++ Redistributable。[Windows CI 工作流](.github/workflows/build-windows.yml)构建并测试 Windows 版本，打包安装程序，并在 `main` 推送时更新 `alpha` 预发行版；[Android 工作流](.github/workflows/build-android.yml)把 arm64 APK 挂到同一个预发行版。

## 共享和连接

1. 在被控的 Windows 电脑启动 `remoteflash.exe`。使用设备 ID 连接时，先在主机和控制端的设置中填写相同的中继主机名或 IP，默认端口为 `47810`。然后在主机的主页开启共享。
2. 用 Windows 或 Android 控制端输入主机的 9 位设备 ID 和访问密码。局域网也可以直接输入主机的 IP 地址。
3. Windows 会话在独立窗口打开，工具栏的「全屏」按钮切换全屏。远程画面有焦点时所有可捕获的按键都发给主机（包括 Win、Alt+Tab 和其他软件的全局快捷键），`Ctrl+Alt+Del` 仍由本机处理；本机的「粘贴本机」按钮可把控制端剪贴板粘贴到主机。控制中心会记录已建立的连接，可从历史记录重连。

临时密码默认在首次成功使用后轮换，也可设为每天轮换，或在主页手动刷新。永久密码可在设置中配置，修改或清除前一直有效。两种密码都需要主机正在共享。

也可在 `build/win-release/bin/` 中从 PowerShell 7.2 或更新版本启动。在主机和控制端分别执行对应命令，用实际的中继地址和主机设备 ID 替换示例值。

```powershell
.\remoteflash_host.exe --relay relay.example.com
Read-Host -Prompt '访问密码' -MaskInput | .\remoteflash_client.exe --id 123456789 --relay relay.example.com --password-stdin
```

### 连接路径与隐私

| 模式 | 行为 |
|---|---|
| IP 直连 | 直接向主机建立 UDP 会话，无需中继。 |
| 设备 ID | 通过中继发现和配对。UDP 不可用或迟迟未取得双向确认时，客户端可尝试用 TCP 中继建立会话。UDP 打洞和已建立会话切换至 TCP 仍有已知问题待修复和验收。 |
| 强制中继 | 使用设备 ID 连接且双方均开启时，跳过 UDP 直连尝试。可在设置中开启，Windows 命令行也可使用 `--force-relay`。在 UDP 发现流程中，发现服务仍会向双方发送对端的公网 IP 和端口。 |

访问密码只在端点本地用于派生密钥。会话载荷端到端加密。中继服务可见发现与配对信息、连接地址、初始握手和明文包头。

### Windows 服务模式

管理员安装时可选装 Windows 服务。服务在活动控制台会话中以 LocalSystem 运行共享主机，启动主机需要管理员授权。最后一个控制中心断开后，共享主机停止。当前服务模式覆盖已登录用户发起的共享，锁屏和 UAC 操作仍需真机验收。

## 版本与发布

版本号以根 [CMakeLists.txt](CMakeLists.txt) 的 `project(remoteflash VERSION x.y.z)` 为唯一来源，Flutter `pubspec.yaml` 的版本和 Inno Setup 脚本的 `AppVersion` 默认值由脚本同步。发布使用 `vMAJOR.MINOR.PATCH` 标签，打在 `main` 上：

```bash
python tools/version.py show             # 当前版本
python tools/version.py bump patch       # 每次发版递增补丁位，例如 0.1.0 -> 0.1.1
git commit -am "Release 0.1.1"
git tag v0.1.1
git push origin main v0.1.1
```

`bump` 也接受 `major`、`minor` 或显式版本号。项目目前不稳定，常规发布只递增补丁位；功能和协议稳定后再启用次版本号。

[release 工作流](.github/workflows/release.yml)在标签推送后先运行 `python tools/version.py check v0.2.0`，标签与三处版本号不一致会直接失败。通过后用同一份代码构建 Windows 安装包（`remoteflash-0.2.0-setup.exe`）和 arm64 APK（`remoteflash-0.2.0-arm64.apk`），创建 GitHub Release 并附上 SHA-256。同一标签还会触发[中继镜像工作流](.github/workflows/relay-image.yml)发布 `0.2.0` 镜像。普通 `main` 推送继续更新滚动 `alpha` 预发布，不产生版本标签。

`tools/version.py bump` 可以重复执行：如果某个文件被手工改花，用当前版本再跑一次即可修复。版本号只接受 `MAJOR.MINOR.PATCH`，预发布版本通过滚动 `alpha` 发布，不单独打标签。

## 文档

[开发指南](AGENTS.md) · [协议](PROTOCOL-v3.md) · [已知限制和验收](PROTOCOL-v3-implementation.md) · [待办](TODO.md)

## 许可证

本项目采用 [GNU Affero General Public License v3.0](LICENSE)（AGPL-3.0-only）发布。再分发修改版时须按 AGPLv3 提供对应源代码。通过网络向用户提供修改版服务时，也须向这些用户提供对应源代码。该许可证允许商业使用。
