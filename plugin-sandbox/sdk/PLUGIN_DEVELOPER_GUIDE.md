# 插件开发者指南（契约 v1.2 / ABI 1 / SDK 102）

面向第三方插件开发者。读完本文你可以独立产出一个可被宿主安装、启动、
提供 HTTP 路由、（可选）使用托管数据库的插件包。

参考实现：`plugins/hello/hello.cc`（无数据库）、`plugins/dbtest/dbtest.cc`
（PG 数据库 + public 路由）。本文与 `abi/plugin_abi.h`、`abi/plugin_sdk.h`
一一对应，字段含义以头文件注释为准。

---

## 1. 插件包结构

```
<plugin_id>/
├── <plugin_id>.so     # 唯一二进制（MODULE 库，建议 -fPIC -shared）
├── manifest.json      # 清单（必填，参与 HMAC 签名）
├── manifest.sig       # HMAC-SHA256(secret, manifest.json 原始字节) 十六进制
├── schema.json        # 仅当需要数据库表时（必填且要进 package_integrity）
└── （其它文件：会被完整性哈希覆盖，禁止 db.conf/.env/私钥等敏感文件）
```

硬性规则：

- 目录名 = `manifest.id`，只允许 `[a-z][a-z0-9_-]{1,31}`
- 包目录内**禁止符号链接**；文件必须是普通文件
- 禁止文件：`db.conf`、`.env`、`id_rsa` 及 `.pem/.key/.p12/.pfx` 等扩展名
- `package_integrity.files` 必须列出包内**每一个**文件的 sha256
  （含 `schema.json`；`manifest.json`/`manifest.sig` 除外）

## 2. manifest.json 字段

```json
{
  "id": "dbtest",
  "version": "1.0.0",
  "abi_version": "1",
  "sdk_version": "1.2",
  "schema_version": "1",
  "requires": [],
  "tables": ["plugin_dbtest_items"],
  "shared_tables": [],
  "shared_tables_provide": [],
  "database": {"required": true, "type": "postgresql"},
  "ops_interface": {"load":1,"start":1,"stop":1,"unload":1,
                    "is_ready":1,"get_limits":1,"reload":1},
  "resources": {"memory_mb":64,"cpu_seconds":10,"db_pool_size":1,
                "table_count":1,"qps":20,"max_body_mb":1},
  "reloadable_keys": ["qps"],
  "routes": [
    {"method":"GET","path":"/ping","auth":"public","qps":50}
  ],
  "package_integrity": {"version":1,"algorithm":"sha256",
    "files":{"dbtest.so":"<sha256>","schema.json":"<sha256>"}}
}
```

| 字段 | 说明 |
|---|---|
| `abi_version` | 必须 `"1"` |
| `sdk_version` | 必须 `"1.2"`（对应 `RUOYI_SDK_VERSION=102`） |
| `schema_version` | `"0"`=无表；`"1"`=有 schema.json |
| `database` | `{"required":false}` = 声明不使用数据库（此时**不得**有 schema.json/table_count≠0）；`{"required":true,"type":"postgresql|mysql|mongodb|sqlite"}` = 需要托管库 |
| `tables` | 本插件独占表名，必须 `plugin_<id>_*` 前缀 |
| `resources.table_count` | 表数量；为 0 时禁止携带 schema.json |
| `resources.db_pool_size` | 声明连接池需求（受 hard_cap 约束） |
| `reloadable_keys` | 允许热更的配额键（如 `qps`）；`mem_mb`/`tx_ms` 等只读键写了会被门禁拒绝 |
| `routes[].auth` | `public`（免登录）/ `login`（登录即可）/ `permission`（需 `perm` 权限点） |
| `routes[].perm` | permission 路由必填，如 `plugin:dbtest:admin` |

## 3. 必须导出的 ABI 符号（extern "C"）

```c
int  plugin_load(const void* services, const char* manifest_json);
int  plugin_start(void);
int  plugin_stop(int force);          // force=0 优雅(≤3s) / 1 强杀(≤500ms)
void plugin_unload(void);
int  plugin_is_ready(void);           // 0=可接请求, -1=其它（禁止其它返回值）
const ry_route* plugin_routes(size_t* count);
int  plugin_handle(const char* method, const char* path,
                   const char* caller_json, const char* body, int body_len,
                   char** resp, int* resp_len);
int  plugin_get_limits(char** out_json);   // sdk_malloc 分配
int  plugin_reload(const char* reason, char** out_report);
```

生命周期语义：

- `plugin_load`：**只分配不建连**。校验 `ServiceTable.version == 102`，
  不匹配返回 -1 拒绝启动（G03）
- `plugin_start`：返回前完成全部初始化；此后宿主才放量
- `plugin_is_ready`：返回 0 前宿主不会路由请求
- `plugin_stop`：force=0 时必须在 3s 内收敛在途请求；force=1 500ms 兜底
- `plugin_reload`：七步热重启（ready→-1 → drain ≤3s → 重读 cfg →
  收缩配额 → SELECT 1 探活 → ops_report → ready→0），gen 不变

## 4. ServiceTable（SDK 服务表）

`plugin_load` 收到的 `services` 指针，`version` 必须 == 102。

### 日志
`log_write(level, msg)` — 走 fd 管道回宿主汇聚，沙箱内不落盘。

### 缓存（宿主 Redis，key 自动加 `cache:{id}:*` 前缀，跨插件隔离）
- `cache_get(key, &out)` — out 需 `sdk_free`
- `cache_set(key, val, ttl_sec)`
- `cache_del(key)`

### 数据库（唯一合法数据出口）
- `db_query(sql, params, n, &out_json)` — SELECT，≤1000 行
- `db_query_ex(..., &rows, &truncated)` — **必须检查 truncated**，否则 F18 漏数据
- `db_execute(sql, params, n, &affected)` — 写操作，影响行 >100 整条回滚(5203)
- `db_begin/db_commit/db_rollback` — 事务不嵌套，持有 >10s 宿主强制回滚

SQL 一律参数化（`$1`/`?` 占位），禁止拼接用户输入。
行级隔离由宿主按插件身份注入，**不要也无法**跨插件读写。

### 运维面（只读+受限回调）
- `ops_get_quota(&mem,&qps,&pool,&tx)` — 当前生效配额
- `ops_report(json)` — 推一行结构化状态到运维页
- `ops_request_restart(reason)` — 请求宿主排空重启

### 内存
跨边界的所有分配必须走 `sdk_malloc`/`sdk_free` 对。

## 5. 数据库 provisioner（schema.json）

需要数据库时提供 `schema.json`（进 `package_integrity`），格式：

```json
{"version":"1","backend":"postgresql",
 "tables":[{"name":"plugin_dbtest_items",
   "columns":[{"name":"id","type":"bigserial","primary_key":true},
              {"name":"label","type":"text"}],
   "indexes":[{"columns":["label"]}]}]}
```

安装时宿主自动完成（幂等、可断点续装）：

1. `CREATE ROLE plugin_<id>`（密码来自宿主注入的 env，不落配置）
2. `CREATE DATABASE ruoyi_plugin_<id>`（按 `database` 模板 `{id}` 展开）
3. 按 schema.json 建表/索引
4. 授权最小权限（仅本插件库/本插件表）

每个插件一个独立库一独立角色——**插件之间物理隔离**，
不存在共享表（`shared_tables` 是只读共享视图机制，慎用）。

## 6. 路由与鉴权

- 外部路径：`/api/plugin/<plugin_id>/<path>`（如 `/api/plugin/dbtest/query`）
- `auth:"public"` 完全免登录；`"login"` 需登录；`"permission"` 需权限点
- 路由在 manifest 声明 + `plugin_routes()` 运行期回声明，宿主启动时注册
- 每个路由可声明 `qps` 独立限流

## 7. 打包与签名

```python
import hashlib, hmac, json
secret = "<宿主下发的 sandbox_secret>"
# 1. 计算所有文件 sha256 → package_integrity.files
# 2. manifest.json 落盘后：
sig = hmac.new(secret.encode(),
               open("manifest.json","rb").read(),
               hashlib.sha256).hexdigest()
open("manifest.sig","w").write(sig + "\n")
```

参考脚本：`scripts/mkpkg_test.py`、`scripts/sign_package.py`。

## 8. 生命周期状态机（宿主视角）

```
Absent → Staged → Starting → Running ↔ Draining → Stopped
Failed → Staged（仅人工重置/卸载重装）
```

- 崩溃自动重启：指数退避 1s→2s→4s→8s，**第 5 次进入 Failed 停止自动拉起**
- 宿主重启自动恢复：`pluginSandbox.resume_running=true`（默认）时，
  上次为 Running 的插件按原样拉起（ctl 状态 + install journal
  completed + ensurePluginSchema 重验，DB 不可达则跳过并告警）；
  Stopped/Failed/Backoff 不恢复。置 false 恢复旧行为（需手动 start）
- 卸载保留 `data/<id>/` 数据目录（物理删除归运维）

## 9. 最小可运行示例

见 `plugins/dbtest/dbtest.cc`（约 280 行，含全部必需导出 + 4 条 public 路由 +
PG 读写/事务示例）。编译：

```bash
# CMake 已内置 target（plugin-sandbox/CMakeLists.txt）
cmake --build build-Linux --target ruoyi_dbtest_plugin
# 产物：build-Linux/plugins/dbtest.so
```

手工编译也可：

```bash
g++ -shared -fPIC -O2 -o dbtest.so dbtest.cc
```

## 10. 常见错误码

| 码 | 含义 |
|---|---|
| 5001 | manifest.sig 缺失/签名不匹配 |
| 5103 | 包内容违规（格式/敏感文件/schema/完整性） |
| 5201 | 数据库未配置或插件无绑定 |
| 5203 | 单条写影响行 >100 被整体回滚 |
| -1 | plugin_load 拒绝（SDK 版本不符等） |
