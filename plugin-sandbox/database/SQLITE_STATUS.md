# SQLite安装与运行（不加密，待验收）

已新增sqlite_provisioner.h/.cc，统一buildProvisionPlan/provision和安装门禁分派SQLite。
主项目ensurePluginSchema沿用bindPackage->initializePackage->安装协调器->publish->另行start。

## 数据源

```json
{"type":"sqlite","database":"/var/lib/ruoyi/plugin-db/{id}.db"}
```

sources中配一次，defaults.sqlite指向该源；plugins.foo许可并声明operations。
manifest: database={required:true,type:"sqlite"}、schema_version="1"、tables=["plugin_foo_items"]、resources.table_count=1。
每插件独立文件，无数据库账号、密码或TLS；文件父目录和state_dir预建为host拥有0700，文件/journal0600。
文件名仅{id}.db或plugin_{id}.db，不能使用主程序数据库文件。不要将DB放包目录或HTTP公开目录。

## schema示例

```json
{"backend":"sqlite","version":"1","tables":[{"name":"plugin_foo_items","columns":[
 {"name":"id","type":"integer","primary_key":true,"autoIncrement":true},
 {"name":"name","type":"varchar(128)","not_null":true}
],"indexes":[{"columns":["name"],"unique":true}]}]}
```

只支持结构化白名单，不接受原始SQL、serial、函数default或非空迁移/共享表。
运行表前缀plugin_{id}_（id中-映射_），authorizer保护__plugindb_host_metadata，拒ATTACH/DETACH/PRAGMA/DDL。

## 安装与恢复

先持久intent，再自有临时文件事务建结构和宿主元数据，记录schema/source/plugin与sqlite_master结构hash，
commit/close/fsync后不覆盖发布，完成journal。重复安装需journal及内部身份/结构一致，DML不改变结构摘要。
失败不删已发布DB；schema变化拒绝人工迁移；manifest非schema版本更新不阻止重用DB。
link发布后unlink临时名之前掉电可能留下双链接，此时失败关闭需人工核验，不承诺任意故障自动恢复。
不加密，不引入SQLCipher；系统sqlite3依赖是否全静态仍需发行验证。

## Devin测试

```sh
cmake -S . -B build-sandbox -DPLUGINDB_ENABLE_SQLITE=ON -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox --target sqlite_driver_test sqlite_provisioner_test database_config_test package_signature_test -j4
ctest --test-dir build-sandbox -R '^(sqlite_driver_test|sqlite_provisioner_test|database_config_test|package_signature_test)$' --output-on-failure
```

新测试覆盖临时SQLite真实创建、索引、幂等、数据保留、intent恢复和漂移/链接拒绝，但本轮未执行。
主项目HTTP安装->start->SDK读写->卸载重装仍需端到端测试，不能仅凭纯测试通过算生产可用。
