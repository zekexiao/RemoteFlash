# remoteflash_master (.NET)

master 负责 UDP/TCP 发现与配对、设备 ID 绑定、审计、管理控制台和账号控制面；线格式与 C++ forwarder 兼容。参数列表见 `--help`（`--flag=value` 和 `--flag value` 都可用）。

## 运行要点

- 需要 .NET 11 SDK（构建）或 ASP.NET Core 11 运行时。CMake 预设会调用 `dotnet publish` 输出到 `build/win-release/bin/master`，与自包含 Avalonia 客户端和 forwarder 的运行时分开。
- `--admin-addr` 不是回环地址时必须提供 `--admin-key`；生产环境把控制台留在 `127.0.0.1`，经 SSH 隧道或带认证的反向代理访问。管理密钥默认只放会话存储，勾选“记住此浏览器”才写 `localStorage`。
- Legacy 账号接口与控制台共用 `--admin-addr`：`/v1/meta`（无鉴权能力发现）、`/v1/signup`、`/v1/login`、`/v1/enrollments`、`/v1/claim`、`/v1/devices`（含 `/ticket`、`/share`、`/refresh`，拥有者可用 `DELETE /v1/devices/{id}` 解除登记并释放名额）、`/v1/addressbook`、`/v1/me`、`/v1/logout`，管理接口为 `/v1/admin/*` 和 `/api/*`。生产环境放在 HTTPS 反向代理后面并对注册和登录限速；数据面不调用这些接口。
- 登录失败按邮箱和来源地址限流，封禁期间返回 `429` 和 `Retry-After`。
- Docker 镜像内的 `remoteflash_master` 是启动 `dotnet /app/remoteflash_master.dll` 的包装脚本；生产部署用仓库根目录的 [Compose](../../docker-compose.yml)。

## Enterprise 接入测试

- `--mode enterprise` 要求 `--deployment-id`、`--account-dir`、`--forwarder-secret`、`--admin-key` 及环境变量 `REMOTEFLASH_POSTGRES`（Npgsql 连接串）。不要把连接串写入命令行或日志。此模式不接受 SQLite 或外部账号公钥，不开放注册和 AccessKey 接入。
- `--public-addr` 提供客户 API，应经 HTTPS 反向代理发布；`--admin-addr` 必须使用另一个端口，保持在回环或私网，绝不能从客户代理转发。使用单独的 PostgreSQL 数据库；启动会自动创建版本化 schema，并拒绝其他 deployment ID 或同库同 schema 上的并行 master。
- 这是账号接入基础，不提供组织迁移、OIDC 或受管授权；不迁移现有 SQLite 组织数据，不应作为企业生产部署说明。
- 在专用测试数据库上设置 `REMOTEFLASH_TEST_POSTGRES`，运行 CTest 的 `enterprise_admission_e2e` 与 `relay_master_unit` 以验证接入和持久化。

## 数据

- 一个 SQLite 文件保存设备 ID 绑定、账号数据和审计事件（默认沿用 `--state-file` 路径，可用 `--db` 指定）。它是单写者，不要让多个 master 进程同时写同一个数据库。
- `--account-dir` 保存 `account.ed25519`（32 字节 ed25519 seed，保持机密，权限 0600）和 `account.pub`（base64 公钥，启动时打印）。

## 构建和测试

- `dotnet build` / `dotnet test relay/master/tests/RemoteflashMaster.Tests`；CTest 以 `relay_master_unit` 运行同一套测试。
- 端到端用例复用 `tests/` 下的 Python 脚本，把发布目录作为参数传入，目录里需同时有 `remoteflash_forwarder.exe`、`uv.dll`、`libsodium.dll`、`spdlog.dll`、`fmt.dll`。
- 框架依赖发布需要能找到 .NET 运行时；未把运行时加入系统 `DOTNET_ROOT` 的终端先设置它，或在 CI 里用 `dotnet publish --self-contained`。

## 实现说明

- 账号 Ed25519 使用 BouncyCastle，与 C++ 主机的 libsodium 签名互通。
- 密码使用 PBKDF2-HMAC-SHA256，迭代次数随用户记录保存。
- 管理密钥比较使用固定时间比较；审计文本会去掉控制字符并按 rune 截断。
