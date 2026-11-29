# RuoYi-Cpp 插件 SDK（契约 v1.2 / ABI 1 / SDK 102）

第三方插件开发套件。包含：API 头文件、开发指南、三个参考示例。

## 目录

```
sdk/
├── README.md                     ← 本文件
├── PLUGIN_DEVELOPER_GUIDE.md     ← 完整开发指南（必读）
├── include/
│   ├── plugin_abi.h              ← ABI 版本/路由/HTTP 结构体
│   ├── plugin_sdk.h              ← ServiceTable 服务表（db/cache/log/ops）
│   ├── plugin_document_sdk.h     ← 文档/文件服务扩展
│   └── plugin.schema.json        ← manifest.json JSON Schema
└── examples/
    ├── hello/hello.cc            ← 最小插件（鉴权路由、stress 演示）
    ├── dbtest/dbtest.cc          ← PG 数据库插件（schema.json + 事务）
    └── crashdemo/crashdemo.cc    ← 崩溃行为示例（/crash /segv /hang）
```

## 30 秒上手

```bash
# 编译（只需 g++，无第三方依赖）
g++ -shared -fPIC -O2 -Wall -Wextra \
    -I sdk/include -o hello.so sdk/examples/hello/hello.cc

# 打包：目录名 = 插件 id
mkdir -p hello
cp hello.so hello/hello.so
# 写 manifest.json（参考指南 §2），计算 sha256 → package_integrity
# HMAC-SHA256(secret, manifest.json 字节) → manifest.sig
```

详细字段、签名、生命周期、错误码见 `PLUGIN_DEVELOPER_GUIDE.md`。

## 三个示例的分工

| 示例 | 演示点 |
|---|---|
| hello | 全部 ABI 导出、permission 路由、reload 七步、limits JSON |
| dbtest | `database.required=true` + schema.json、public 路由、db_query_ex/db_execute/事务 |
| crashdemo | **故意崩溃**——验证宿主崩溃检测、指数退避、5 次 Failed 熔断 |

## 红线（违反会被安装门禁拒绝）

- `plugin_load` 收到 `ServiceTable.version != 102` 必须拒绝启动
- 跨边界内存只用 `sdk_malloc`/`sdk_free`
- SQL 必须参数化；`db_query_ex` 必须检查 `truncated`
- 包内禁止 `db.conf`/`.env`/私钥；所有文件进 `package_integrity`
- `plugin_is_ready` 只返回 0 或 -1
