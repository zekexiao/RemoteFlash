# remoteflash_master (.NET)

remoteflash 的 master 服务：UDP/TCP 发现与配对、设备 ID 绑定、SQLite 持久化、安全审计、
管理控制台，以及可选的账号控制面（注册、登录、设备证书、设备列表、共享、会话票据）。

线格式与 `core/include/remoteflash/relay_protocol.h`、`relay_auth.h` 以及 C++
forwarder 完全兼容；数据库 schema 和密钥文件格式沿用旧实现，可以直接指向已有的数据卷。
原 Go 服务已由本目录取代。

## 运行

需要 .NET 10 SDK（构建）或 ASP.NET Core 10 运行时（运行已发布的程序）。

```powershell
dotnet run --project relay\master -- --port 47810 --db .\relay-data\relay.db `
  --forwarder-secret "$env:REMOTEFLASH_FORWARDER_SECRET" `
  --account-dir .\relay-data\account `
  --admin-addr 127.0.0.1:8081 --admin-key "$env:REMOTEFLASH_ADMIN_KEY"
```

发布：

```powershell
dotnet publish relay\master\RemoteflashMaster.csproj -c Release -o .\out
.\out\remoteflash_master.exe --state-file .\relay-data\master.state
```

CMake 构建（`cmake --build --preset win-release`）会调用 `dotnet publish`，把
`remoteflash_master` 及其依赖发布到 `build/win-release/bin/master`，与自包含 Avalonia
客户端和 forwarder 的运行时分开。

| 参数 | 说明 |
|---|---|
| `--port` | UDP + TCP 发现端口（默认 47810）；NAT 探测使用 +2 |
| `--forwarder-secret` | 校验 `ForwarderHello` |
| `--access-key` | `Register`/`LookupId` 的部署级访问密钥（账号模式下忽略） |
| `--token-secret` | 配对 token 的 HMAC 密钥；默认等于 `--forwarder-secret` |
| `--account-dir` | 启用内置账号控制面（空则关闭） |
| `--ticket-ttl` | 会话票据有效期秒数（默认 3600） |
| `--account-pubkey` / `--account-pubkey-file` | 只校验外部签发的证书/票据 |
| `--db` | SQLite 路径，覆盖 `--state-file` |
| `--state-file` | 默认数据库路径；旧文本状态文件会被导入 |
| `--forget-id <id>` | 删除一个设备 ID 绑定后退出 |
| `--admin-addr` | 管理控制台与账号 API 监听地址（默认回环 `127.0.0.1:8081`；空则关闭） |
| `--admin-key` | 管理密钥；非回环地址必填 |
| `--log-level` | `debug`、`info`、`warn`、`error`（默认 `info`） |
| `--log-format` | `text` 或 `json`（默认 `text`） |

`--flag=value` 和 `--flag value` 都可用。

部署完成后可以把 master 的 `host:port` 和 `--access-key` 组合成一条注册串交给用户，例如 `relay.example.com:47810#访问密钥`，或等价的 `remoteflash://master?host=relay.example.com&port=47810&key=访问密钥`。客户端「账号」页粘贴后会同时填入 Master 地址和密钥。

## 管理后台和账号 API

打开 `http://127.0.0.1:8081/`，输入 `--admin-key`。页面把 HTML、`admin.css` 和
`admin.js` 作为独立嵌入资源提供，CSP 不再允许内联脚本或样式；密钥默认只放在
会话存储，勾选「记住此浏览器」后才写入 `localStorage`。中继管理接口：

- `GET /api/status` — 运行时间、计数、UDP/TCP 主机和 forwarder。
- `GET /api/audit?limit=100` — 最近的登录、封禁和管理操作（SQLite，最多保留 2048 条；
  `limit` 可取 1–500）。
- `POST /api/forget-id` — `{ "id": "123456789" }`。
- `GET /v1/admin/users`、`POST /v1/admin/users/{id}/plan|status|password`、
  `DELETE /v1/admin/devices/{id}`、`DELETE /v1/admin/shares/{deviceId}/{userId}`、
  `GET /v1/admin/stats` — 账号管理。账号页支持搜索、筛选、排序和分页；用户详情里
  可以查看设备在线状态、删除设备、撤销共享授权和重置密码（重置会注销该账号现有会话）。

启用 `--account-dir` 后，同一监听地址还提供客户端使用的账号 API：
`/v1/signup`、`/v1/login`、`/v1/enrollments`、`/v1/claim`、`/v1/devices`、
`/v1/devices/{id}/ticket`、`/v1/devices/{id}/share`、`/v1/devices/refresh`、
`/v1/me`、`/v1/logout`。登录失败按邮箱和来源地址限流（429 + `Retry-After`）。
生产环境请放在 HTTPS 反向代理后面；数据面不会调用这些接口。

## 数据

一个 SQLite 文件保存设备 ID 绑定、账号数据和审计事件。schema 版本、表结构与旧
master 相同，旧文本状态文件会导入并改名为 `<path>.pre-sqlite`。`--account-dir` 保存：

- `account.ed25519` — 32 字节 ed25519 seed，保持机密。
- `account.pub` — base64 公钥，启动时打印。

旧的 `account.json` 会导入一次并改名为 `account.json.imported`。SQLite 是单写者，
不要让多个 master 进程同时写同一个数据库。

## 构建和测试

```powershell
dotnet build relay\master\RemoteflashMaster.csproj -c Release
dotnet test relay\master\tests\RemoteflashMaster.Tests\RemoteflashMaster.Tests.csproj -c Release
```

单元测试覆盖固定字节长度、AccessKey/账号认证、token 与 `ForwarderHello` MAC、
SQLite 绑定/审计/旧数据导入、账号生命周期、撤销时间点和登录限流。CTest 以
`relay_master_unit` 运行同一套测试。

端到端检查直接复用现有 Python 用例，把发布目录作为参数传入（目录里同时放
`remoteflash_forwarder.exe`、`uv.dll`、`libsodium.dll`、`spdlog.dll`、`fmt.dll`）：

```powershell
python tests\relay_tcp_e2e.py <publish-dir>
python tests\relay_access_key_e2e.py <publish-dir>
python tests\account_e2e.py <publish-dir>
python tests\admin_e2e.py <publish-dir>
```

框架依赖发布需要能找到 .NET 运行时；在未把它加入系统 `DOTNET_ROOT` 的终端里，
先设置 `DOTNET_ROOT`（或在 CI 里用 `dotnet publish --self-contained`）。

## Docker

`relay/forwarder/Dockerfile` 在一个镜像里同时构建 .NET master 和 C++ forwarder：

```bash
docker build -f relay/forwarder/Dockerfile -t remoteflash-relay .
docker run --rm -p 47810:47810/udp -p 47812:47812/udp -p 8081:8081 \
  -v relay-data:/data \
  remoteflash-relay \
  remoteflash_master --state-file /data/master.state \
  --admin-addr 0.0.0.0:8081 --admin-key change-me
```

生产部署使用仓库根目录的 [Compose](../../docker-compose.yml)；镜像内的
`remoteflash_master` 是启动 `dotnet /app/remoteflash_master.dll` 的包装脚本。

## 实现说明

- UDP 使用 `Socket`，TCP 使用长度分帧（u16 小端），每连接 128 条/秒限制。
- 主机注册 35 秒过期，forwarder 20 秒过期，5 秒清扫一次；账号数据每分钟 prune。
- 账号 Ed25519 使用 BouncyCastle（跨平台，与 C++ host 的 libsodium 签名互通）。
- 密码使用 PBKDF2-HMAC-SHA256，迭代次数随用户记录保存。
- 管理密钥比较使用固定时间比较；审计文本会去掉控制字符并按 rune 截断。
