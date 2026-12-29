# 安全模块使用指南

> 三大安全模块：**WAF 应用防火墙**、**Manticore 安全审计**、**SSO 单点登录**
> 平台说明：全部功能仅 Linux 构建可用，Windows 编译通过但 API 返回 501。

---

## 一、WAF 应用防火墙

### 1.1 启用

`config.json` → `security.waf`：

```json
"waf": {
    "enabled": true,
    "mode": "log",
    "ban_on_hit": false,
    "ban_seconds": 3600,
    "max_body_check": 8192,
    "log_dir": "logs/waf",
    "captcha_url": "",
    "uri_whitelist": ["/health"],
    "uri_blacklist": ["/admin/*"],
    "ua_blacklist": ["sqlmap", "nmap"],
    "whitelist_cidrs": ["127.0.0.1/32", "10.0.0.0/8", "192.168.0.0/16"],
    "blacklist_cidrs": [],
    "custom_rules": [],
    "risk_store": { "backend": "sqlite", "db_path": "data/waf_risk.db" },
    "nftables": { "enabled": false, "table_name": "ruoyi_waf", "set_name": "blacklist" }
}
```

| 配置项 | 说明 |
|---|---|
| `mode` | `log`=只记录不拦截（观察期）/ `block`=命中即拦 403 |
| `ban_on_hit` | 命中规则后自动封禁 IP（需 mode=block） |
| `captcha_url` | Captcha 动作跳转地址，留空返回 449 让前端弹验证 |
| `uri_whitelist` | URI 前缀白名单，命中跳过全部检查 |
| `uri_blacklist` | 精确匹配或 `*` 后缀前缀匹配（如 `/admin/*`） |
| `ua_blacklist` | UA 子串匹配 |
| `nftables.enabled` | Linux 内核层 DROP，需 root 或 CAP_NET_ADMIN |

### 1.2 检查顺序

```
IP白名单 → URI白名单 → IP黑名单/RiskStore封禁 → URI黑名单 → UA黑名单 → 规则匹配
```

### 1.3 内置规则（11 条）

`sqli_union` `sqli_comment` `sqli_sleep` `cmd_inject` `path_traversal`
`ua_sqlmap` `ua_nikto` `ua_nmap` `webshell_eval` `webshell_assert` `xss_script`

### 1.4 管理 API（需登录 + 权限）

| 方法 | 路径 | 说明 | 权限 |
|---|---|---|---|
| GET | `/monitor/waf/stats` | 统计（命中数/规则数/封禁数） | monitor:waf:list |
| GET | `/monitor/waf/logs?date=&limit=` | 拦截日志 | monitor:waf:list |
| GET | `/monitor/waf/bans` | 封禁列表 | monitor:waf:list |
| POST | `/monitor/waf/ban` `{ip,seconds,reason}` | 手动封禁 | monitor:waf:ban |
| DELETE | `/monitor/waf/ban/{ip}` | 解封 | monitor:waf:ban |
| GET | `/monitor/waf/rules` | 规则列表（含 enabled） | monitor:waf:list |
| POST | `/monitor/waf/rules` `{name,pattern,target,action}` | 加规则 | monitor:waf:edit |
| POST | `/monitor/waf/rules/toggle` `{name,enabled}` | 单规则开关 | monitor:waf:edit |
| DELETE | `/monitor/waf/rules/{name}` | 删规则 | monitor:waf:edit |
| GET | `/monitor/waf/cidrs` | CIDR 名单 | monitor:waf:list |
| POST | `/monitor/waf/cidrs` `{list,cidr}` | 加 CIDR | monitor:waf:edit |
| GET | `/monitor/waf/uri-list` | URI 黑白名单 | monitor:waf:list |
| POST | `/monitor/waf/uri-list` `{list:"white\|black",uri}` | 加 URI | monitor:waf:edit |
| DELETE | `/monitor/waf/uri-list` `{list,uri}` | 删 URI | monitor:waf:edit |
| GET | `/monitor/waf/ua-list` | UA 黑名单 | monitor:waf:list |
| POST | `/monitor/waf/ua-list` `{ua}` | 加 UA | monitor:waf:edit |
| DELETE | `/monitor/waf/ua-list` `{ua}` | 删 UA | monitor:waf:edit |

### 1.5 自定义规则示例

```bash
curl -X POST http://127.0.0.1:18080/monitor/waf/rules \
  -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{"name":"block_phpmyadmin","pattern":"phpmyadmin","target":"uri","action":"block"}'
```

`target`: `uri` / `args` / `body` / `ua` / `headers`
`action`: `log` / `block` / `ban` / `captcha`

### 1.6 验证

```bash
# 触发 SQLi（log 模式只记录）
curl "http://127.0.0.1:18080/api/test?id=1'%20OR%20'1'='1"
cat logs/waf/waf-$(date +%Y%m%d).ndjson

# 确认无误判后切 block
# "mode": "block" → 命中返回 {"code":403,"msg":"请求被安全策略拦截"}
```

---

## 二、Manticore 安全审计

### 2.1 部署 Manticore

```bash
# Ubuntu/Debian
wget https://repo.manticoresearch.com/manticore-repo.noarch.deb
sudo dpkg -i manticore-repo.noarch.deb
sudo apt update && sudo apt install manticore

# 配置 HTTP 端口 7700（/etc/manticoresearch/manticore.conf）
# listen = 127.0.0.1:7700:http
sudo systemctl restart manticore
```

### 2.2 启用

```json
"audit": {
    "enabled": true,
    "endpoint": "http://127.0.0.1:7700",
    "index": "waf_logs",
    "batch_size": 100,
    "flush_interval_ms": 3000,
    "retention_days": 30,
    "queue_capacity": 10000
}
```

启动时自动建表。WAF 命中事件自动入队上报（本地 NDJSON 仍保留）。

### 2.3 检索 API（需登录 + monitor:audit:list）

```bash
# 全文检索 + 过滤 + 分页
curl "http://127.0.0.1:18080/monitor/audit/search?q=union&ip=1.2.3.4&action=block&page=1&size=50" \
  -H "Authorization: Bearer $TOKEN"

# 聚合统计（field: rule|action|ip|event_type|method|target）
curl "http://127.0.0.1:18080/monitor/audit/aggs?field=ip" \
  -H "Authorization: Bearer $TOKEN"

# 队列状态
curl "http://127.0.0.1:18080/monitor/audit/status" -H "Authorization: Bearer $TOKEN"

# 手动清理过期日志
curl -X POST "http://127.0.0.1:18080/monitor/audit/cleanup" -H "Authorization: Bearer $TOKEN"
```

Manticore 宕机不影响业务：事件丢弃计数 + 本地 NDJSON 仍在。

---

## 三、SSO 单点登录

### 3.1 启用

```json
"sso": {
    "enabled": true,
    "issuer": "",
    "ticket_store": "local",
    "code_ttl": 300,
    "refresh_token_ttl": 2592000,
    "clients": [
        {
            "client_id": "web-app",
            "client_secret": "",
            "name": "前端应用",
            "redirect_uris": ["http://localhost:8080/callback"],
            "scopes": ["openid", "profile"]
        }
    ]
}
```

- `issuer` 留空自动推导：`menu.api_base_url` → `listeners[0]`
- `ticket_store`: `local`=SQLite 单机 / `redis`=共享（需 `redis.enabled=true`，跨实例/异构后端必选）
- `client_secret` 留空 = 公开客户端（纯 JS），不校验 secret

### 3.2 接入流程（OAuth2 授权码）

```
用户浏览器                    接入方前端              ruoyi-cpp SSO
    │   1. 点登录               │                        │
    │──────────────────────────>│                        │
    │                           │ 2. GET /sso/authorize  │
    │                           │    ?client_id=web-app  │
    │                           │    &redirect_uri=...   │
    │                           │    &state=xyz          │
    │                           │    (带用户 JWT)        │
    │                           │───────────────────────>│
    │                           │   3. 302 回调          │
    │<──────────────────────────│    ?code=xxx&state=xyz │
    │                           │                        │
    │                           │ 4. POST /sso/token     │
    │                           │    grant_type=authorization_code
    │                           │    &code=xxx&client_id=web-app
    │                           │───────────────────────>│
    │                           │   5. {access_token,    │
    │                           │       refresh_token}   │
    │                           │<───────────────────────│
    │                           │ 6. GET /sso/userinfo   │
    │                           │    Bearer <token>      │
    │                           │───────────────────────>│
```

### 3.3 端点

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/sso/authorize?response_type=code&client_id=&redirect_uri=&state=` | 签发 code，302 回调（需用户已登录，JWT 走 Authorization 头或 `?token=`） |
| POST | `/sso/token` | `grant_type=authorization_code` 或 `refresh_token` |
| GET | `/sso/userinfo` | Bearer → `{sub,name,dept_id,roles[],permissions[]}` |
| POST | `/sso/introspect` | RFC 7662 内省 `{token}` → `{active,sub,username}` |
| POST | `/sso/revoke` | 撤销 refresh_token |
| GET | `/.well-known/openid-configuration` | OIDC 发现文档 |
| GET/POST/DELETE | `/sso/clients` | 接入方管理（管理员，system:sso:*） |

### 3.4 接入示例

**Vue/JS 前端**：

```js
// 1. 跳转 SSO 授权（用户已登录 ruoyi，带 token）
const url = `${SSO}/sso/authorize?response_type=code`
  + `&client_id=web-app&redirect_uri=${encodeURIComponent(CALLBACK)}`
  + `&state=${randomState()}&token=${userJwt}`;
window.location = url;

// 2. 回调页拿 code 换 token（建议走后端，避免 secret 暴露）
const { access_token, refresh_token } = await fetch(`${SSO}/sso/token`, {
  method: 'POST',
  headers: {'Content-Type': 'application/x-www-form-urlencoded'},
  body: `grant_type=authorization_code&code=${code}&client_id=web-app&redirect_uri=${CALLBACK}`
}).then(r => r.json());

// 3. 拿用户信息
const user = await fetch(`${SSO}/sso/userinfo`, {
  headers: {Authorization: `Bearer ${access_token}`}
}).then(r => r.json());
```

**Java/其他后端校验 token**：

```bash
curl -X POST http://sso-server/sso/introspect -d "token=<access_token>"
# {"active":true,"sub":"1","username":"admin","token_type":"Bearer"}
```

或直接本地验签 JWT（HS256 共享 `jwt.secret`，RS256 用公钥）。

### 3.5 多实例部署

`ticket_store: "redis"` + 所有实例连同一 Redis → 授权码/刷新令牌跨实例共享。

---

## 四、AI 网关风控

### 4.1 原理

请求通过 WAF 后异步采样送 AI 服务评分，高风险 IP 自动封禁（RiskStore + nftables）。
**不阻塞请求链路**——当前请求放行，评分结果影响该 IP 的后续请求。

### 4.2 AI 服务契约

自建一个 HTTP 服务（Python FastAPI/Flask 均可），实现 `POST /score`：

```json
// 请求
{"samples":[{"ip":"1.2.3.4","method":"GET","uri":"/api/x","ua":"...",
             "args_len":12,"body_len":0,"headers_n":8,"ts":1727000000}]}
// 响应
{"scores":[{"ip":"1.2.3.4","score":0.92,"reason":"sqlmap pattern"}]}
```

`score ∈ [0,1]`，`>= threshold` 判定高风险 → 自动封禁。

### 4.3 启用

```json
"ai_risk": {
    "enabled": true,
    "endpoint": "http://127.0.0.1:9100",
    "threshold": 0.85,
    "sample_rate": 1.0,
    "batch_size": 50,
    "ban_seconds": 7200,
    "queue_capacity": 5000
}
```

- `sample_rate`：高流量时降载（0.1 = 10% 采样）
- AI 服务宕机：静默跳过，不影响业务
- 评分结果入审计队列（`event_type=ai_risk`），可在 `/monitor/audit/search?event_type=ai_risk` 查询

### 4.4 最小 AI 服务示例（Python）

```python
from fastapi import FastAPI
app = FastAPI()

@app.post("/score")
def score(req: dict):
    out = []
    for s in req["samples"]:
        sc = 0.0
        ua = s.get("ua", "").lower()
        if any(k in ua for k in ("sqlmap", "nikto", "nmap")): sc = 0.95
        if s.get("args_len", 0) > 500: sc = max(sc, 0.9)
        out.append({"ip": s["ip"], "score": sc, "reason": "heuristic"})
    return {"scores": out}
# uvicorn main:app --port 9100
```

---

## 五、日志标准化留存

### 5.1 统一清理策略

`config.json` → `log.retention`，每日定时执行一次：

```json
"retention": {
    "enabled": true,
    "oper_log_days": 90,
    "login_log_days": 90,
    "local_log_days": 30,
    "log_dir": "logs",
    "archive_dir": ""
}
```

| 清理对象 | 字段/规则 | 默认留存 |
|---|---|---|
| `sys_oper_log` | `oper_time < cutoff` | 90 天 |
| `sys_logininfor` | `login_time < cutoff` | 90 天 |
| `logs/**/*.log/.ndjson` | 文件 mtime | 30 天 |
| Manticore `waf_logs` | `ts < cutoff` | 沿用 `audit.retention_days` |

- `archive_dir` 非空：过期文件先移动到归档目录（保留目录结构）再删
- 归档目录可挂 NFS/对象存储做长期留存

---

## 六、上线检查清单

- [ ] `waf.mode=log` 观察 24h 无误判 → 切 `block`
- [ ] `waf.uri_whitelist` 加入健康检查/监控路径
- [ ] `waf.whitelist_cidrs` 加入办公网/运维网段
- [ ] `audit.enabled=true` 且 Manticore 已部署
- [ ] `sso.issuer` 显式配置为公网域名（HTTPS）
- [ ] `sso.clients` 注册所有接入方，redirect_uri 白名单精确匹配
- [ ] 多实例部署时 `sso.ticket_store=redis`
- [ ] `nftables.enabled=true` 且进程有 CAP_NET_ADMIN（内核层 DROP）
