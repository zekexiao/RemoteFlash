# 身份、登记与连接路径

本文定义 remoteflash 里几件容易被混为一谈的事：中继部署配置、账号、设备登记、设备 ID 绑定、局域网直连。它给出职责边界和不变量，当前实现状态见第 6 节。

## 1. 一句话模型

不要问「现在是什么模式」。把问题拆成三个正交维度，任何字段、入口、UI 只回答其中一个：

| 维度 | 取值 | 回答的问题 |
|---|---|---|
| 到达方式 | `Direct` / `Relay` | 数据包怎么到对端 |
| 授权方式 | `Open` / `AccessKey` / `Account` | 谁允许这次接入 |
| 设备归属 | 本机保存 / 账号所有 | 这台设备归谁管、能不能分享 |

现在的混乱来自用一个 `MasterAddress` 同时推导到达、授权和归属，再用「注册」一个词覆盖四种生命周期。

## 2. 术语

| 术语 | 定义 | 权威存储 | 代码锚点 |
|---|---|---|---|
| **中继连接串**（原「注册串」） | 一条可粘贴的 `host:port#key` 或 `remoteflash://master?...`，只承载中继地址和访问密钥 | 不存储，解析后写入中继配置 | `RelayLinkFormat` |
| **中继配置** `RelayConfig` | `{ Address, AccessKey? }`，是中继部署参数，不是用户或设备身份 | 控制端 `control.json` 的 `MasterAddress` / `MasterKeyBlob` | `ControlSettings` |
| **账号** Account | 邮箱 + 密码的用户身份 | master SQLite 账号库 | `AccountService`、`AccountApi` |
| **账号会话** AccountSession | 登录后拿到的 bearer token | 平台密钥库（`AccountTokenBlob`） | `AccountApi.LoginAsync` |
| **主机身份** HostIdentity | 主机的长期 ed25519 密钥，所有模式都靠它做握手认证 | 主机状态目录 `identity.key` | `host/main.cpp`、`loadOrCreateIdentityKey` |
| **设备登记** HostEnrollment | 把一个主机身份绑定到账号，得到 9 位设备 ID、设备证书和刷新凭据 | 服务器账号库 + 主机 `account.cert` / `account.id` / `account.refresh` | `AccountService.Claim`、`HostManager` |
| **设备证书** DeviceCert | 账号私钥签名的 `{deviceId, hostKey, tenant, 有效期, 码率上限}` | 主机 `account.cert` | `MakeDeviceCert`、`relay_protocol.h` |
| **会话票据** SessionTicket | 控制端为某次连接申请的一次性授权，签名可离线验证 | 只读缓存，可重新申请 | `MakeTicket`、`AccountApi.TicketAsync` |
| **设备 ID** DeviceId | master 分配的 9 位数字，中继模式的会合句柄 | 账号库（登记时）或本机生成（非账号模式） | `NewDeviceIdLocked`、`loadOrCreateDeviceId` |
| **中继绑定** RelayBinding | `deviceId -> hostKey`，运行时 `Register` 维护，供 `LookupId` 发现 | master `_bindings` / SQLite binding 表 | `UpdateBinding`、`ForgetId` |
| **直连** Direct | 控制端直接向 `host:port` 建 UDP，不需要 master | `known_hosts` 指纹 pin | `stream_client.cpp`、`net_session.cpp` |

**不要再这样叫：**

- 「注册串」→ **中继连接串**。它是部署配置，不注册任何东西。
- 「注册本机」→ **登记到账号** / **关联账号**。它做的是 enrollment + claim。
- 「离线模式」→ **局域网直连**。它不是开关，是「没有使用中继」这一事实。
- 「服务器注册」→ 说清楚是 **中继部署**、**中继绑定** 还是 **账号**。
- 只有 `/v1/signup`（创建用户）继续叫「注册」。

## 3. 三个维度

### 3.1 到达方式：Direct 与 Relay 互斥，但 Direct 永远可用

- `Direct`：需要 `Host + Port`，不需要 master。首次连接显示主机指纹，用户确认后写入 `known_hosts`，之后强制验签。pin key 是 `ip:host:port`。
- `Relay`：需要 `DeviceId` 和 `RelayConfig.Address`。master 负责 `LookupId` 发现、UDP 打洞和 TCP 转发。pin key 是 `DeviceId`。
- 判定依据是「有没有 DeviceId」，不是「有没有填中继地址」（`StreamClient` 的 `idMode_ = !id.empty()`）。
- **不变量**
  - 一次连接只能有一个到达方式：`DeviceId` 与 `HostPort` 二选一，不再靠「是不是 9 位数字」猜。
  - 配置了中继也可以直连；没有中继就不能用设备 ID。
  - `ForceRelay` 只在 Relay 下有意义；Direct 下忽略而不是报错。
- 列表、最近连接、密码缓存都以「到达目标」为 key：设备 ID 或 `host:port`，两者不互相冒充。

### 3.2 授权方式：由 master 决定，客户端发现，不由客户端猜

master 启动时的配置决定唯一授权模式，优先级是固定的：

1. `--account-dir` 或 `--account-pubkey` → **Account**：`Register` 必须带设备证书 + 主机私钥签名，`LookupId` 必须带会话票据。访问密钥不再生效。
2. 否则 `--access-key` → **AccessKey**：`Register` / `LookupId` 带 HMAC 访问密钥尾部。
3. 否则 **Open**：不带凭据，适合开发或公共中继。

- 客户端凭据的选择应与服务端能力一致。当前原生层的顺序是「票据优先，其次访问密钥」（`net_relay.cpp`），但这只能避免发送空凭据，不能告诉 UI 该显示哪一套。
- **不变量**
  - 一个 master 只接受一种授权模式；同时配置两套不能让客户端降级或绕过。
  - Account 模式下 `AccessKey` 字段无效，不应诱导用户填写。
  - AccessKey 模式下不显示账号登录/登记入口（或明确标注「此服务器未启用账号」）。
  - 客户端必须能**发现**模式，而不是靠连接失败后猜测。

### 3.3 设备归属：本机保存与账号所有是两回事

| 归属 | 产生方式 | 服务器是否有记录 | 可分享 | 删除语义 |
|---|---|---|---|---|
| 本机保存 | 手动添加 / 最近连接 | 否 | 否 | 只删本地 |
| 账号设备 | 主机登记后被账号拥有 | 是（账号库） | 是 | 删除服务器设备并撤销 |

- **唯一真相源**：设备是否已登记，以服务器账号库 + 主机状态目录的 `account.cert` / `account.id` 为准。控制端的 `AccountDeviceId` / 刷新凭据只能是缓存镜像，不能单独宣布「已登记」。
- 主机侧的 `account.id` 必须与证书里的 `deviceId`、本机 `identity.key` 的 `hostKey` 一致；任一不符，主机应拒绝启动中继注册（现有 `host/main.cpp` 已校验）。
- 账号设备、本机保存、最近连接可以出现在同一个列表，但每行必须能看出「到达方式」和「归属」，不能用同一套样式掩盖来源。

## 4. 生命周期与责任

### 4.1 部署

1. 管理员选定授权模式：Account、AccessKey 或 Open。
2. 管理员发布中继连接串：`master` 地址 + 可选的访问密钥。
3. 客户端解析连接串，只更新中继配置，不触发登录、不登记设备。
4. 客户端查询 master 能力（见 5.2），据此决定显示账号入口还是访问密钥。

### 4.2 账号

- `signup` / `login` → bearer token；`logout` 清 token。
- 账号只回答「能看到哪些设备、能不能申请票据、套餐上限是多少」，不回答「走哪条路」。
- 账号 token 失效是**确定性**结果：清 token、结束依赖票据的会话；网络错误只重试，不断开会话。

### 4.3 主机登记（enrollment + claim）

1. 控制端读取主机身份公钥（通过服务管道或便携状态目录）。
2. 用账号 token 创建 enrollment code（短 TTL、一次性）。
3. `claim(code, hostKey, wantedId)` → `deviceId + cert + refreshToken`。
4. 证书与 `account.id` 写入主机状态目录；服务模式由服务进程写，便携模式写用户目录。
5. 证书到期前用 `refreshToken + hostKey` 刷新；主机身份变化必须重新登记，不能续期。

**解除绑定必须是三处一起：**

1. 服务器删除设备并写撤销时间点；
2. 主机删除 `account.cert` / `account.id`；
3. 控制端清掉缓存的 deviceId、刷新凭据和证书到期时间。

只清本地会让设备继续占用套餐名额，并让服务器认为它仍然存在。

### 4.4 运行时注册与发现

- 主机每 10 秒向 master `Register(deviceId, hostKey, credential)`。
- 控制端每次连接向 master `LookupId(deviceId, credential)`。
- Account 模式：`Register` 带设备证书并由主机私钥签名；`LookupId` 带会话票据。master 离线验签，并在启用账号面时查询撤销时间点。
- AccessKey 模式：两者都带 HMAC 访问密钥；`Register` 首次绑定 `deviceId -> hostKey`，之后身份变化返回 `IdMismatch`。
- 撤销：删除设备或停用账号写入撤销时间点，master 拒绝更早签发的证书和票据。

### 4.5 局域网直连

- 不 `Register`、不 `LookupId`、不需要账号。
- 首次连接等待用户确认指纹；确认前不派生会话密钥、不发送加密流量。
- 确认后写入 `known_hosts`，之后未签名或指纹变化的 `KeyReply` 一律拒绝。
- 直连是降级路径，不是「离线模式」的开关状态：即使配置了中继，用户仍可以直连。

## 5. 目标契约

### 5.1 不变量

1. 一次连接只有一个到达方式（`DeviceId` XOR `HostPort`）。
2. 一个 master 只有一个授权模式；客户端通过能力发现获知，不靠试错。
3. 设备是否已登记，以服务器账号库 + 主机 `account.cert` / `account.id` 为准。
4. 「解除绑定」同时处理服务器设备、撤销时间点、主机证书、控制端缓存。
5. 设备 ID 只在 Relay 下出现；Direct 不依赖 master。
6. 敏感凭据（账号 token、票据、刷新凭据、访问密钥）只进平台密钥库或环境变量，不进命令行、不进明文日志。
7. 协议变更同时覆盖 Windows 主机、共享会话层、Android FFI、master 和 forwarder，并以固定字节测试为准。

### 5.2 能力发现

master 提供一个无鉴权的 `GET /v1/meta`（或扩展现有 `/healthz`），返回至少：

```json
{
  "account": true,
  "account_auth": true,
  "access_key": false,
  "open": false,
  "ticket_ttl": 3600,
  "enrollment_ttl": 600
}
```

规则：

- `account: true` 时控制端显示账号登录和主机登记，隐藏/禁用访问密钥输入。
- `account: false, access_key: true` 时只显示访问密钥。
- 都为空表示开放中继，直连仍然永远可用。
- 能力查询失败时按「未配置中继」处理，保留直连，不阻塞连接。

注意：`/v1/meta` 只暴露部署能力，不暴露任何用户或设备数据。

### 5.3 连接目标显式化

控制端的连接请求显式带 `target kind`：

- `DeviceId("123456789")` → Relay；
- `HostPort("192.168.1.20", 47800)` → Direct。

保存的设备、最近连接、密码缓存和主机指纹沿用同一套 key 规则（设备 ID 或 `host:port`），并由 `ConnectionTarget` 统一决定到达方式，避免「9 位数字」这种隐式规则散落在 `AddDevice`、`ConnectAsync`、`RefreshDeviceEntries` 里。

## 6. 实现状态

第 1–6 步已经按「不兼容旧数据」一次性落地，旧的 `control.json` 字段和迁移代码已删除。

| 项 | 状态 | 落点 |
|---|---|---|
| 术语统一 | 已实现 | 用户可见处只剩「注册账号」；「注册串」→ 中继连接串，「注册本机」→ 登记本机，「离线模式」→ 局域网直连 |
| 能力发现 | 已实现 | master `GET /v1/meta`；控制端 `AccountApi.MetaAsync` + `ShowAccountSection` / `ShowRelayKey` |
| 解除绑定闭环 | 已实现 | owner `DELETE /v1/devices/{id}`；同时删除账号设备、写撤销时间点、清除中继绑定 |
| 单一真相源 | 已实现 | 主机 `account.cert` / `account.id` / `account.refresh`；控制端启动时读取，不再写 `control.json` |
| 显式连接目标 | 已实现 | `ConnectionTarget`；添加设备和快速连接都先选「设备 ID / IP 直连」 |
| 统一注册表 | 已实现 | 账号设备删除、管理台删除和 `--forget-id` 都会同步中继绑定 |

仍保留的边界：

1. `/v1/meta` 由 `--admin-addr` 监听器提供；反向代理必须放行，否则控制端按「未知能力」处理并同时显示账号和访问密钥。
2. `--account-pubkey`（只验签、无账号库）仍可启动，但 `/v1/meta` 的 `account` 为 `false`、`account_auth` 为 `true`；这种部署没有登录/登记入口，只适合预置证书。
3. 账号 token 与签发它的 master 绑定：切换中继地址会清空本地登录，必须重新登录。
4. 仍不支持多 master 路由、自动轮换设备证书或跨 master 迁移设备。

## 7. UI 呈现规则

- **设置页**拆成两张卡，不混在一起：
  - 「服务器」：中继地址、访问密钥（仅 AccessKey 部署可见）、连接串粘贴/复制、测试中继。
  - 「账号」：登录/注册；登录后显示「登记本机 / 刷新证书 / 解除绑定」，并明确设备证书归属。
- **设备页**每行显示两个标签：到达方式（直连 / 设备 ID）和归属（本机 / 账号 / 他人分享）。
- **连接入口**让用户显式选择「设备 ID」或「IP 直连」，不再根据输入自动猜。
- **无中继**时显示「当前为局域网直连」的提示，而不是把账号和设备 ID 一起藏掉；直连永远可用。
- **账号不可用**时在账号卡里说明原因（服务器未启用 / 网络不可达 / 登录失效），不禁用直连。

## 8. 实现顺序

1. **本文 + 纯改名。** 统一 UI 文案和注释，不改行为；把「注册串」等旧词从用户可见处清掉。已实现。
2. **能力发现。** master 增加 `/v1/meta`，控制端按能力显示账号/密钥入口。已实现，`account_e2e` 和 `relay_access_key_e2e` 覆盖。
3. **解除绑定闭环。** 增加 owner 的 `DELETE /v1/devices/{id}`，把服务器删除、撤销、主机清理、控制端缓存收敛到一个流程。已实现。
4. **单一真相源。** 主机状态目录 + 服务管道成为登记状态的权威来源，`control.json` 只保留 UI 偏好。已实现。
5. **显式连接目标。** 引入 `DeviceId` / `HostPort` 目标类型，替换「9 位数字」隐式判断；统一设备列表的 key。已实现。
6. **统一注册表。** 账号模式下以设备证书为准同步中继绑定；`--forget-id` 和管理台删除行为对齐。已实现。

没有线格式变化，`relay_tcp_e2e`、`account_e2e`、`relay_access_key_e2e`、`relay_master_unit` 仍然适用。

## 9. 非目标

- 不引入多 master 路由或多租户自动发现。
- 不改变端到端加密、9 位设备 ID 格式或单包 1200 字节上限。
- 不把账号登录作为使用中继的前置条件；AccessKey 和 Open 部署继续可用。
- 不改变「直连首次指纹确认」的安全模型。
