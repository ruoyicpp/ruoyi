# 插件原生数据库静态子模块（开发交付，未验证）

## 集中配置与安装器增补（当前状态）

以下增补覆盖后文旧版逐插件凭据与“没有安装器”的说明。源码已新增provisioner.h/.cc，尚未编译或连接数据库验收。
数据源统一配置user/password_env/admin_user/admin_password_env，user/database支持{id}模板；defaults按manifest.database.type选择默认源。
plugins仅许可ID、operations和可选source/collections，不填写逐插件账号密码。许可缺失拒绝绑定，不自动授权任意第三方插件。
示例manifest声明 `"database":{"required":true,"type":"postgresql"}`；纯计算插件声明required=false且无schema/table_count=0。

load -> validateStateDirectory -> start由主项目调用；install/update/reinstall/start依次验证签名包、绑定、initializePackage，成功才允许启动。
数据库初始化失败返回failed/needs_admin，不会把插件标成initialized。脱敏接口：
GET /api/plugin-sandbox/database/sources，GET /api/plugin-sandbox/database/status/{id}；
POST /api/plugin-sandbox/database/probe/{source}返回202操作ID，沿用operations查询。尚无网页配置写入/在线重载接口。

provisioner支持PG事务schema/table/index/RLS/grant，MySQL独立plugin_{id}数据库+InnoDB表/索引，Mongo独立库+集合validator/索引。
POSIX state_dir须预建且host属主0700，journal0600，记录source/schema摘要和pending/done；重试验证实时元数据指纹，未知对象要求管理员复核。
账号不自动创建：PG必须预建plugin_{id}受限LOGIN；MySQL/Mongo可集中命名但必须严格只授权当前独立库，广泛跨库授权会被拒绝。
因此模板可减免逐插件配置，但自动开户、共享宽权限账号并不属于已实现能力。Mongo标准readWrite角色可能含DDL权限，需要自定义受限角色。
非PG包必须backend=mysql/mongodb，且manifest.tables/table_count仍用于声明表/集合清单；非空migrations与共享表申请拒绝。
MySQL/Mongo不能承诺整体回滚，部分成功会记录步骤；已创建但未确认的pending对象需要人工核验，不盲目继续。
PG元数据/AUTO_INCREMENT等无害变化也可能触发保守漂移检查。Windows安装器拒绝执行；Mongo索引安装需较新libmongoc API，需Devin确认版本兼容。
Mongo插件SDK文档回调、TLS和完整公平池仍待补齐；本次安装器不表示这些已完成。

新测试provisioner_plan_test只验证纯计划，database_config_test只验证配置授权，均不证明数据库执行通过。


目标 `ruoyi_plugin_database_native` 为静态库，链接到ruoyi_sandbox及最终宿主，无Drogon ORM。
原生驱动按依赖探测编译：libpq、libmariadb、libmongoc-1.0；缺库不伪造支持。
该静态链接不保证C依赖自身也全静态，最终发行需另外验证各依赖链接方式。

## 主项目控制

```json
{"pluginSandbox":{"database":{"enabled":true,"config_file":"/etc/ruoyi/plugin-database.json"}}}
```

启用新模式时只使用独立文件的绑定策略，不回退旧pluginSandbox.db。
关闭新模式时仍保留旧PG路径兼容旧部署。新模式配置文件不放plugins_root、不映射HTTP。
独立模板见config.example.json：sources为数据库端点，plugins按受信IPC身份指定source/user/password_env/operations/collections。
秘密仅环境变量引用，不能放插件manifest/schema里；每插件独立最小权限账号。
配置文件不得group/world writable，拒符号链接、重复键、过大/过深JSON。
宿主init调用load/start，退出先停代理再stop。load要求模块已stop，当前没有网页重载接口；
管理员应在插件全部停止后通过主程序控制重启加载配置，不能热换仍在使用的事务连接。

## 原生接口

SQL query/execute参数化：PG使用$n，MySQL使用?，不做自动方言转换；begin/commit/rollback按驱动执行。
最多返回1000行，超限truncated；写入影响>100回滚，MySQL仅能在完整事务化表/触发器前提下保证。
Mongo为结构化find/insert/update/delete，集合必须在绑定列表；不支持任意command与JS操作，写操作只单文档，无upsert/multi。
Mongo事务明确不支持，不能与SQL承诺等价。当前插件SDK仍是SQL回调，Mongo native/IPC已具请求入口，版本化C SDK文档操作回调尚未接入。

## 必须知道的限制

- 源码已写入，未编译/运行，三种驱动都需真实数据库集成验证。
- 新模式没有自动schema安装器，携带非空建表schema的插件拒绝安装/启动；预建表且table_count=0的插件可走运行时接口。
  旧PG模式保留原安装器；不能声称MySQL/Mongo建表或建集合已完成。
- 每插件独立连接，上层有单mutex串行化；目前没有完整全局30池和公平队列，慢请求会影响其他插件。
- 配置和凭证应部署到独立数据库实例，代码不自动判定与主库物理分离，不审计全部服务器授权继承。
- PG新驱动不自动部署RLS/设置app.plugin_id，本模式需DBA策略或每插件独立数据库；不要套用旧PG代理保证。
- MySQL默认凭证必须禁止跨库/DDL、FILE等权限；Mongo账号只授自己的库/集合；服务端权限为最后安全边界。
- 尚无TLS/CA、Mongo replicaSet/authSource扩展配置，不适合直接用作跨公网生产数据库链路。
- native_driver持有连接凭证过程有内存副本；不能承诺root/core内绝无密码。

## 编译交接（Devin执行）

从plugin-sandbox目录：

```sh
cmake -S . -B build-sandbox -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox --target ruoyi_plugin_database_native database_config_test -j4
ctest --test-dir build-sandbox -R '^database_config_test$' --output-on-failure
```

依赖检测缺失时对应driverAvailable=false；生产构建应由发布脚本把所需驱动缺失视为失败。
只跑配置单元测试不能证明驱动连接/查询/事务/集合权限通过；需隔离PG、MySQL和Mongo实例分别验证。
