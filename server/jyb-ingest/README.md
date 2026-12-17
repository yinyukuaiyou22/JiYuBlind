# jyb-ingest

JiYuBlind 的诊断接收 + 签名热更新 + 诊断包服务：接收客户端 NDJSON 诊断事件、增量诊断包，保存发布版本，并用 Postgres 提供服务端数据。
只使用 Node 标准库 + `pg`（Node 20+），无框架；可直接运行在容器或 PaaS（当前部署在 Enzonic）。

## 鉴权模型（分层密钥）

| 密钥环境变量 | 用途 | 谁持有 |
|---|---|---|
| `JYB_INGEST_KEYS` | `/ingest`、`/diag` 写入；逗号分隔可同时接受旧版本客户端 key | 旧/新客户端 ini（共享写密钥） |
| `JYB_REPORT_KEY` | `/report`、`/timeline`、`/stats`、`/diag/list`、`/diag/get` 读取 | 仅管理员/报告工具 |
| `JYB_UPDATE_KEY` | `/update/check`、`/update/download` | 客户端 ini（只读更新密钥） |
| `JYB_ADMIN_KEY` | `/admin/releases` 发布/下线版本 | 仅管理员发布工具，绝不放进客户端 |

新接口一律用请求头鉴权：`X-JYB-Key`、`X-JYB-Report-Key`、`X-JYB-Update-Key`、`X-JYB-Admin-Key`。
`/report`、`/timeline`、`/stats`、`/diag/*` 暂时兼容旧的 `?key=` 查询参数，便于旧工具过渡；新工具应使用请求头。
密钥比较先做 SHA-256 再做恒定时间比较；任一密钥为空时对应路由 fail closed 返回 401。

## 接口

| 方法 | 路径 | 鉴权 | 说明 |
|---|---|---|---|
| `POST` | `/ingest` | `X-JYB-Key` | NDJSON 事件（单行 ≤8KB、最多 2000 行、请求体默认 ≤256KB）；清洗字段后写入 `jyb_events.raw` |
| `POST` | `/diag` | `X-JYB-Key` | 客户端增量诊断包（NDJSON，默认 ≤1MB）；服务端 gzip 存 `jyb_diag_bundles.payload` |
| `GET` | `/update/check?channel=&arch=&version=` | `X-JYB-Update-Key` | 返回该通道/架构最新 active 版本的**签名清单原始字节** + `X-JYB-Sig`（base64 ECDSA P-256/P1363）；无则 204；支持 ETag/304 |
| `GET` | `/update/download?channel=&arch=&version=` | `X-JYB-Update-Key` | 下载指定版本 exe（`application/octet-stream`），支持 ETag/304；不重定向 |
| `POST`/`GET`/`PATCH` | `/admin/releases` | `X-JYB-Admin-Key` | 发布（JSON，`exe_base64`）/列出/下线版本；服务端校验 size、SHA-256 与清单字段一致 |
| `GET` | `/diag/list?sid=&limit=` | `X-JYB-Report-Key` | 诊断包列表（元数据，不含 payload） |
| `GET` | `/diag/get?id=&raw=1` | `X-JYB-Report-Key` | 解压 NDJSON 返回；`raw=1` 返回 gzip 原包 |
| `GET` | `/stats` | `X-JYB-Report-Key` | 事件名计数，含 `last_event`（客户端事件时间） |
| `GET` | `/report?hours=` | `X-JYB-Report-Key` | 汇总/失败分组/会话/最近错误；`recent_errors` 和会话补充 `event_time`（`raw.t`，空回落 `received_at`） |
| `GET` | `/timeline?sid=` | `X-JYB-Report-Key` | 单会话最多 1000 条，附带 `received_at` 与 `event_time` |
| `GET` | `/healthz` | 公开 | 存活检查，不查库 |
| `GET` | `/` | 公开 | 网页报告页（输入 Report Key，用请求头查询） |

`/ingest` 响应语义与客户端重试策略对应：

- `2xx`：接收成功，客户端删除本地批次
- `400`：坏批次（JSON 坏行比例过高/字段非法），客户端丢弃
- `413`：超过体积/行数上限，客户端丢弃
- `401 / 403`：密钥错误，客户端保留批次并退避
- `429`：触发限流（带 `Retry-After`），客户端保留批次并退避
- `5xx`：数据库不可用，客户端保留批次并退避

## 环境变量

| 变量 | 必填 | 说明 |
|---|---|---|
| `DATABASE_URL` | 是 | Postgres 连接串；`sslmode=require/prefer/verify-ca` 自动归一为 `verify-full` |
| `JYB_INGEST_KEYS` | 是 | 逗号分隔的写入密钥列表；迁移旧客户端时把旧 key 也放进来（例如 `old,new`）；`JYB_INGEST_KEY` 作为单值兼容 |
| `JYB_REPORT_KEY` | 是 | 报告/诊断包读取专用密钥 |
| `JYB_UPDATE_KEY` | 是 | 客户端更新检查/下载专用密钥 |
| `JYB_ADMIN_KEY` | 是 | 发布工具专用密钥（不随客户端分发） |
| `PORT` | 否 | 监听端口，默认 `3000` |
| `TRUST_PROXY` | 否 | 默认 `1`，从 `cf-connecting-ip`/`x-forwarded-for` 取客户端 IP；直连暴露时设 `0` 只用 socket 地址 |
| `JYB_RATE_<ROUTE>_RPM` / `_DAILY` | 否 | 覆盖默认限流：route 为 `INGEST`、`DIAG`、`UPDATE_CHECK`、`UPDATE_DOWNLOAD`、`REPORT`、`ADMIN` |
| `JYB_MAX_INGEST_BODY` / `JYB_MAX_DIAG_BODY` / `JYB_MAX_ADMIN_BODY` | 否 | 默认 256KB / 1MB / 12MB |
| `JYB_MAX_CONCURRENT` / `JYB_MAX_DOWNLOAD_CONCURRENT` | 否 | 默认 64 / 8 |
| `JYB_REQUEST_TIMEOUT_MS` / `JYB_HEADERS_TIMEOUT_MS` / `PG_STATEMENT_TIMEOUT_MS` | 否 | 默认 30000 / 10000 / 15000 |
| `JYB_RETENTION_DAYS` | 否 | 事件保留天数，0=不自动清理（默认 0）；启用后每 6 小时清理一次 |
| `JYB_DIAG_RETENTION_DAYS` / `JYB_DIAG_MAX_PER_SID` | 否 | 诊断包保留天数（默认 14）与每个 sid 最大包数（默认 50） |

默认限流（内存令牌桶，按 `路由+IP`）：

- `/ingest`：120 次/分钟/IP
- `/diag`：10 次/分钟/IP
- `/update/check`：30 次/分钟/IP
- `/update/download`：6 次/分钟 + 20 次/天/IP
- `/report`、`/timeline`、`/stats`、`/diag/list`、`/diag/get`：30 次/分钟/IP
- `/admin/releases`：30 次/分钟/IP

> 说明：限流计数在 Node 内存中，进程重启/平台休眠会清零；IP 限流在共享 NAT（如机房一个出口 IP）下需要按实际客户端数量通过环境变量调大。客户端共享密钥仍可被提取，建议同时在 Cloudflare/反代层加频控和总量告警。

## 数据表

```sql
CREATE TABLE jyb_events (
  id bigserial PRIMARY KEY,
  received_at timestamptz NOT NULL DEFAULT now(),
  raw jsonb NOT NULL
);

CREATE TABLE jyb_releases (
  id bigserial PRIMARY KEY,
  channel text NOT NULL,
  arch text NOT NULL,
  version text NOT NULL,
  sha256 text NOT NULL,
  size bigint NOT NULL,
  exe bytea NOT NULL,
  manifest_body text NOT NULL,
  signature text NOT NULL,
  mandatory boolean NOT NULL DEFAULT false,
  min_version text,
  notes text,
  active boolean NOT NULL DEFAULT true,
  created_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (channel, arch, version)
);

CREATE TABLE jyb_diag_bundles (
  id bigserial PRIMARY KEY,
  received_at timestamptz NOT NULL DEFAULT now(),
  sid text NOT NULL,
  raw_bytes int NOT NULL,
  gz_bytes int NOT NULL,
  first_t text,
  last_t text,
  payload bytea NOT NULL,
  meta jsonb NOT NULL DEFAULT '{}'::jsonb
);
```

`/update/check` 返回的 `manifest_body` 是发布工具签名时的原始字节，服务端不重拼、不改写；签名私钥只在管理员本地，服务端只存清单、签名和 exe。
建表/建索引在首次请求时惰性执行，数据库休眠唤醒后不需要重新部署。

## 本地运行与测试

```bash
npm install
npm test          # 用假 pool 跑纯逻辑/路由测试，无需本地数据库
DATABASE_URL="postgresql://..." \
JYB_INGEST_KEYS="oldkey,newkey" JYB_REPORT_KEY="reportkey" \
JYB_UPDATE_KEY="updatekey" JYB_ADMIN_KEY="adminkey" \
PORT=3000 node server.js
```

## 发布更新包

1. 本地生成更新签名密钥（只做一次，妥善备份 `.release-keys/private.pem`，**不要提交**）：
   `node tools/jyb-release.js keygen --out .release-keys --header NoMoreCapture-main/NoMoreCapture/update_keys.h`
2. 构建新版本 exe（版本号必须递增），签名清单：
   `node tools/jyb-release.js sign --exe <path>/JiYuBlind.exe --version 1.2.1 --channel friends --arch x64 --key .release-keys/private.pem --out-dir .release/jyb-1.2.1-x64`
3. 上传发布：
   `node tools/jyb-release.js publish --release-dir .release/jyb-1.2.1-x64 --exe <path>/JiYuBlind.exe --base https://jyb-ingest.enzonic.dev --admin-key <JYB_ADMIN_KEY>`
4. 下线某个版本用 `deactivate --channel friends --arch x64 --version 1.2.1`；列出用 `list`。

## 部署（Enzonic Deploy）

```bash
# 1. 申请预签名上传地址（zip 包含 server.js 和 package.json）
curl -X POST https://panel.enzonic.com/api/cloud/v1/uploads \
  -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{"size_bytes":1234,"filename":"jyb-ingest.zip"}'

# 2. PUT 到返回的 put_url，然后创建部署
curl -X POST https://panel.enzonic.com/api/cloud/v1/projects/$PROJECT/deployments \
  -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{"upload_id":"<upload_id>","target":"production"}'
```

把 `DATABASE_URL` 与上述四类 key 用项目的环境变量注入，不要写进代码或仓库。
换成其他 Node 托管（Render、Railway、自建 Docker）同样适用。

## 安全注意

- `JYB_INGEST_KEYS` / `JYB_UPDATE_KEY` 会随客户端 ini 分发，属于共享密钥：拿到 exe 的人都能调用对应只写/只读更新端点；因此服务端按 IP 限流、限制体积/下载次数，并建议在 Cloudflare/反代层加规则；按版本轮换 key 时需要保留旧 key 直到旧客户端退场。
- 更新包安全性不依赖服务端 trusted：清单由离线 ECDSA P-256 私钥签名，客户端内置公钥验证后才下载、校验 SHA-256/大小并替换；服务端被攻破也发不了假更新（除非私钥泄露）。
- `/admin/releases` 只允许 `JYB_ADMIN_KEY`，该 key 不进入客户端；管理员发布工具和密钥文件不要放进分发目录。
- 数据库连接默认强制 `verify-full`（Enzonic 的 `*.db.enzonic.com` 证书可通过）。
- 客户端只做单向出站请求（诊断、诊断包、拉取签名清单/更新包），不接受入站远程指令；更新包只在下次启动由同一 exe 的助手模式替换。
- 更新包与诊断包都存 Postgres，注意项目数据库的存储上限/休眠策略；可启用 `JYB_RETENTION_DAYS` 和 `JYB_DIAG_RETENTION_DAYS` 控制增长。
