# 企业通用增强使用指南

> 四大模块：**多数据源管理**、**工作流引擎**、**短信通道**、**WebSocket 消息推送**
> 平台说明：全部为纯应用层功能，Windows/Linux 均可用（无平台限制）。

---

## 一、WebSocket 消息推送

### 1.1 已有链路（无需新增）

站内信持久化 + 实时推送已由 `NotifyService::sendInbox` 实现：

```cpp
// 业务代码中直接调用：写 sys_message + WsBus 推送 "user:<id>"
NotifyService::sendInbox(userId, "标题", "内容", "warning");
```

前端连接 `ws://host/ws/notify?ticket=<一次性票据>`（票据由 `GET /wsTicket` 签发），
或 `?token=<jwt>` 直连。

### 1.2 新增管理端点（WsMsgCtrl）

| 方法 | 路径 | 说明 | 权限 |
|---|---|---|---|
| GET | `/monitor/ws/online` | 在线用户 ID 列表 + 连接数 | monitor:online:list |
| POST | `/system/message/broadcast` `{title,content,level}` | 全员广播（瞬时） | system:message:send |
| POST | `/system/message/push` `{user_id,title,content}` | 定向推送（瞬时） | system:message:send |

瞬时推送不写库；需要离线补收的场景用 `sendInbox`（持久化 + 推送二合一）。

---

## 二、短信通道

### 2.1 配置

`config.json` → `security.sms`：

```json
"sms": {
    "enabled": true,
    "provider": "aliyun",
    "aliyun": {
        "access_key_id": "LTAI...",
        "access_key_secret": "...",
        "sign_name": "若依系统",
        "endpoint": "https://dysmsapi.aliyuncs.com"
    },
    "tencent": {
        "secret_id": "AKID...",
        "secret_key": "...",
        "sdk_app_id": "1400...",
        "sign_name": "若依系统",
        "endpoint": "https://sms.tencentcloudapi.com",
        "region": "ap-guangzhou"
    },
    "code_ttl": 300,
    "code_length": 6
}
```

- 阿里云：HMAC-SHA1 签名 GET（dysmsapi 2017-05-25）
- 腾讯云：TC3-HMAC-SHA256 签名 POST（sms 2021-01-11，Authorization 头）
- 验证码存 MemCache/Redis（`sms:code:<phone>`），一次性消费

### 2.2 API

| 方法 | 路径 | 说明 | 权限 |
|---|---|---|---|
| POST | `/sms/code` `{phone, template_code?}` | 发验证码（60s/号限流） | 公开 |
| POST | `/sms/verify` `{phone, code}` | 校验验证码 | 公开 |
| POST | `/sms/send` `{phone, template_code, params}` | 指定模板发送 | system:sms:send |
| GET/POST/PUT/DELETE | `/sms/template[/list\|/{id}]` | 模板 CRUD | system:sms:* |
| GET | `/sms/log/list` | 发送日志分页 | monitor:sms:list |

`template_code` 留空时自动取 `sys_sms_template` 中 name 含"验证码"的启用模板。

### 2.3 前置准备

1. 厂商控制台申请签名 + 模板（拿到 `sign_name` / `template_code`）
2. `sys_sms_template` 录入模板（或走 `/sms/template` API）
3. `config.json` 填密钥，`enabled=true` 重启

---

## 三、多数据源管理

### 3.1 定位

管理**辅助数据源**（报表库/只读副本/外部业务库），主业务连接仍由
`DatabaseService` 单例管理（PG+SQLite 双写降级）。数据源存 `sys_datasource` 表。

### 3.2 API（均需 system:datasource:* 权限）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/system/datasource/list` | 列表（passwd 脱敏，含连通状态） |
| POST | `/system/datasource` `{name,db_type,host,port,dbname,username,passwd}` | 新增 |
| DELETE | `/system/datasource/{name}` | 删除 |
| POST | `/system/datasource/test/{name}` | 连通性测试 |
| POST | `/system/datasource/query/{name}` `{sql}` | 只读查询 |
| POST | `/system/datasource/default/{name}` | 设为默认 |

### 3.3 只读查询

```bash
curl -X POST http://127.0.0.1:18080/system/datasource/query/report_db \
  -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{"sql":"SELECT date,amount FROM sales LIMIT 10"}'
```

- 仅允许 `SELECT/WITH/SHOW/EXPLAIN`（防写操作）
- 连接即用即关，适合监控/报表低频场景
- `db_type`: `postgres`（libpq 直连）/ `sqlite`（本地文件路径填 dbname）

### 3.4 在线切换说明

`setDefault` 更新 `is_default` 标记；**主连接切换需重启生效**
（`DatabaseService` 单例在启动时建立连接，运行中不切换）。
辅助数据源的增删/测试/查询全部运行时生效，无需重启。

---

## 四、工作流引擎

### 4.1 模型

三张表：`wf_definition`（定义）→ `wf_instance`（实例）→ `wf_task`（审批任务）

**nodes JSON**（顺序审批节点）：

```json
[
  {"key":"n1","name":"主管审批","assignees":[2,3],"mode":"any"},
  {"key":"n2","name":"经理审批","assignees":[5,6],"mode":"all"}
]
```

- `mode=any` 或签：任一人通过即进下一节点，其余任务自动跳过
- `mode=all` 会签：全部通过才进下一节点，任一拒绝即驳回
- 实例状态：`running` / `approved` / `rejected` / `canceled`
- 任务状态：`pending` / `approved` / `rejected` / `skipped`

### 4.2 API

**定义管理**（flow:def:* 权限）：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/flow/definition/list` | 定义列表 |
| POST | `/flow/definition` `{name,def_key,nodes,version}` | 新增 |
| PUT | `/flow/definition` `{id,name,nodes,status}` | 修改 |
| DELETE | `/flow/definition/{id}` | 删除 |

**实例操作**（登录用户）：

| 方法 | 路径 | 说明 |
|---|---|---|
| POST | `/flow/instance/start` `{def_key,title,business_key?,variables?}` | 发起 |
| GET | `/flow/instance/list` | 我发起的 |
| GET | `/flow/instance/{id}` | 详情（含任务列表） |
| POST | `/flow/instance/{id}/cancel` | 撤销（仅发起人） |

**审批操作**（登录用户）：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/flow/task/todo` | 我的待办 |
| GET | `/flow/task/done` | 我的已办 |
| POST | `/flow/task/{id}/approve` `{comment?, variables?}` | 通过（可追加变量） |
| POST | `/flow/task/{id}/reject` `{comment}` | 驳回 |

### 4.3 完整流程示例

```bash
# 1. 管理员定义两级审批流
curl -X POST .../flow/definition -d '{
  "name":"请假审批","def_key":"leave","version":1,
  "nodes":[{"key":"n1","name":"主管","assignees":[2],"mode":"any"},
           {"key":"n2","name":"HR","assignees":[5,6],"mode":"all"}]}'

# 2. 用户发起
curl -X POST .../flow/instance/start -d '{
  "def_key":"leave","title":"张三请假3天","variables":{"days":3}}'
# → {"instance_id": 1}，主管(userId=2)收到站内信待办

# 3. 主管审批
curl .../flow/task/todo          # 查到 task id=1
curl -X POST .../flow/task/1/approve -d '{"comment":"同意"}'
# → 推进到 n2，HR(5,6) 收到待办（会签：两人都需通过）

# 4. HR 会签
curl -X POST .../flow/task/2/approve -d '{"comment":"ok"}'   # userId=5
curl -X POST .../flow/task/3/approve -d '{"comment":"ok"}'   # userId=6
# → 实例 status=approved，发起人收到通过通知
```

### 4.4 通知联动

- 任务生成 → 审批人收站内信（`sendInbox`，WS 实时推送 + 离线补收）
- 实例结束 → 发起人收结果通知（approved/rejected）

---

## 五、权限清单（需配 sys_menu/sys_role_menu）

| 权限串 | 用途 |
|---|---|
| `monitor:online:list` | WS 在线用户查询 |
| `system:message:send` | 广播/定向推送 |
| `system:sms:send` `system:sms:list` `system:sms:add` `system:sms:edit` `system:sms:remove` | 短信 |
| `monitor:sms:list` | 短信日志 |
| `system:datasource:list` `system:datasource:add` `system:datasource:remove` `system:datasource:edit` `system:datasource:query` | 多数据源 |
| `flow:def:list` `flow:def:add` `flow:def:edit` `flow:def:remove` | 流程定义 |

流程实例/审批端点仅需登录（`JwtAuthFilter`），无额外权限串。
