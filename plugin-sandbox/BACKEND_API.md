# 插件后端管理 API（阶段一至四）

## 插件数据库后端边界（当前仅PG原生驱动可执行）

主程序数据库与插件数据库并列独立。pluginSandbox.db.type显式选择插件驱动，默认postgresql（pg别名）；
不读取/复用主程序database连接，不调用Drogon ORM。schema可写backend=postgresql，省略仅为旧PG包兼容。
选mysql/mongodb目前返回5204并拒绝初始化/执行，不会回退PG，也不会将Mongo文档解释为SQL。
common/database_backend.h列出能力边界：PG有RLS和事务DDL；MySQL不能假定RLS/事务DDL；Mongo不是SQL。
MySQL Connector/C与Mongo libmongoc驱动尚未实现，能力声明不是可用驱动，也不是同等事务保证。
后续MySQL需每插件独立库/最小权限账号及可恢复DDL状态机；Mongo需独立库/集合权限、文档操作协议和部署能力探测。
不得通过扩展当前SQL参数让Mongo伪装SQL，也不得静默更改ServiceTable布局；需要版本化SDK。

PG连接改用PQconnectdbParams，不拼接含密码连接串；握手验证库名、专用角色、禁止管理属性，
设置search_path及app.plugin_id失败即拒绝。连接配置3s、statement_timeout5s、lock_timeout3s、idle事务10s。
角色成员继承权限与完整RLS部署仍需DBA审计；不能仅凭rolsuper=false断言完全隔离。

## 结构化数据库安装（待验收）

schema.json存结构定义，不接受sql字符串。安装门禁与执行器共用common/schema_plan编译器。
要求manifest.tables、resources.table_count、schema_version与schema完全一致；table_count=0不允许携带schema。
类型与标识符完整匹配，重复列/非法索引/重复JSON键拒绝，schema与manifest各限256KiB、深度32。
默认值：JSON字符串作为SQL字面量（"now()"只是文字，不执行函数），bool/有限数字/null直接类型化；
时间函数仅允许 `"default":{"function":"now"}` 且列为timestamptz。
生成SQL对标识符引用并限定到plugin_{id} schema，自动plugin_id、强制RLS USING/WITH CHECK；
插件角色只授DML及所需序列权限，不授CREATE/DDL。角色须预建且不能有superuser/bypassrls/createdb/createrole。
现阶段拒绝非空migrations与共享表申请，需人工DBA；不承诺实现自动数据迁移或种子数据导入。

宿主install/update/reinstall/start在签名门禁后调用DbProxy::applyPackageSchema。
要求pluginSandbox.db配置指向ruoyi_plugin、显式admin_user/admin_password（不再回退postgres身份）。
连接设置3s连接超时、5s语句超时、3s锁超时，确认库名后在事务内以每插件advisory lock串行建表。
ruoyi_host_meta.plugin_schema_registry记录schema版本与原文SHA256；相同schema重复调用不重复建表，
不同schema（包括仅原文格式变化）拒绝并要求人工迁移。已有无registry表不会自动接管。
状态记录存数据库，不在签名包目录写schema.applied.json。

数据库提交与管理器/目录发布不是分布式事务：若DB成功而后续暂存失败，表和registry可能已存在；
下次同schema幂等重试，不能宣称所有安装失败都自动撤销数据库状态。COMMIT断连需人工核对registry。
配置管理员应为独立安装账号，插件角色不能继承管理员成员关系；现校验角色属性不完整审计角色成员关系。
本轮未连接数据库、未编译或运行测试，需Devin用隔离PostgreSQL实例验证DDL执行、RLS、授权、回滚及幂等。

示例：

```json
{"version":"1","tables":[{"name":"plugin_foo_device","columns":[
 {"name":"id","type":"bigserial","primary_key":true},
 {"name":"name","type":"varchar(128)","not_null":true},
 {"name":"created_at","type":"timestamptz","default":{"function":"now"}}
],"indexes":[{"columns":["name"],"unique":true}]}]}
```

在plugin-sandbox目录由Devin执行：

```sh
cmake -S . -B build-sandbox -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox --target schema_plan_test package_signature_test catalog_test package_stage_test -j4
ctest --test-dir build-sandbox -R '^(schema_plan_test|package_signature_test|catalog_test|package_stage_test)$' --output-on-failure
```

## 阶段四：严格工件签名（待验收）

安装门禁强制manifest.package_integrity v1，算法sha256，files只含实际SO文件名和可选schema.json摘要。
包目录只允许SO、manifest.json、manifest.sig和可选schema.json；隐藏文件、子目录、链接、额外文件拒绝。
单工件上限64MiB，manifest/schema读取上限256KiB，sig上限1KiB；空密钥、重复JSON键、无摘要旧包拒绝。
HMAC仍签manifest原始字节（含integrity），不改七个OPS/plugin_handle ABI，无须仅为重新签包重编SO。

离线目录必须名为{id}，使用仓库脚本（不要在插件目录内运行Python）：

```sh
python3 -I /path/to/plugin-sandbox/scripts/sign_package.py /offline/foo --key-file /secure/signing.key
```

脚本会改写离线manifest与sig；密钥文件在包外、权限0600，精确读取至少32字节密钥（不得擅自hex解码或strip换行）。
现有部署必须使用与宿主验证一致的精确密钥字节。不要输出密钥、放入包中或随包下发。
目前HMAC验证密钥仍沿用宿主配置，签包密钥与沙箱转发密钥独立化/非对称签名尚未实现。
宿主生成的.stamp/schema.applied.json不能混入签名目录，旧部署需手工迁到宿主私有状态目录；未做自动磁盘迁移。
签名不能加密代码，不能防合法旧版本重放，也不能消除校验后路径被可信目录写入者替换的TOCTOU。
新增package_signature_test，其他落盘测试fixture已迁移；未执行编译或测试。


本阶段只实现后端，不包含管理页面。未执行编译和运行验证。

## 配置与目录

`pluginSandbox.enabled=true`，保留现有 sandbox_secret、data_root、db 等配置，新增
`pluginSandbox.plugins_root`（默认 `/opt/ruoyi/plugins`）。不再自动启动旧 `plugins[]` 列表。

目录为 `plugins_root/foo/foo.so`、`plugins_root/foo/manifest.json`、可选 schema.json。
目录和父目录必须由可信管理员管理，不能允许沙箱用户写入。上传到独立临时目录后原子改名；
不要直接覆盖运行中的插件。本阶段没有实现不可变安装存储，不能抵御可信目录被并发篡改。

发现、清单/签名门禁检查均不执行 dlopen。新插件默认 Staged，显式启动后才运行。
每个插件仍须导出现有七个 OPS 和 plugin_handle；使用 abi/plugin_abi.h、abi/plugin_sdk.h。
SDK ABI 签名没有改变。

## 管理 API

所有管理接口当前要求管理员登录（现有 SecurityUtils::isAdmin），不支持细粒度委托运维角色。
真实 HTTP 状态码与 JSON code 一致。

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | /api/plugin-sandbox/plugins | 已扫描插件、校验错误、路由声明、运行状态 |
| POST | /api/plugin-sandbox/scan | 手工刷新；不会启动插件 |
| POST | /api/plugin-sandbox/{id}/install | 登记首次安装，不启动 |
| POST | /api/plugin-sandbox/{id}/update | 停止状态校验并发布新版本，不启动 |
| POST | /api/plugin-sandbox/{id}/reinstall | 卸载后重新安装，保留数据，不启动 |
| POST | /api/plugin-sandbox/{id}/start | 启动已发现且通过校验的插件 |
| POST | /api/plugin-sandbox/{id}/drain | 拒绝新流量，排空后停止 |
| POST | /api/plugin-sandbox/{id}/reload | 提交配置热重载命令，非硬重启 |
| POST | /api/plugin-sandbox/{id}/uninstall | 保留数据，隐藏停止插件 |

错误：401 未登录，403 非管理员/业务越权，409 状态冲突，503 未初始化。
生命周期 POST（start/drain/reload/uninstall）返回 HTTP 202，包含 operation_id 与 status_url；
202 仅表示受理，不表示执行成功。GET /api/plugin-sandbox/operations/{operation_id} 查询实际结果。
状态为 queued/running/succeeded/failed/unknown；unknown 表示超时、进程退出或代际改变导致无法确认，
禁止当作失败自动重试（动作可能已生效）。reload 只有收到当前代际、对应 operation_id 的执行回执才成功。
同一插件已有排队/执行操作时返回 409；全局排队上限64、终态历史最多256，过期/重启后查询404。
操作记录仅内存保存，不是持久化事务日志。停止任务等待进程实际回收后才成功。
reason 可选，默认 manual_console，最多256字节，不允许换行或NUL。
退出时停止接收、取消未执行任务并等待工作线程，之后才销毁管理器与代理。
扫描 API 本轮仍同步执行；排队任务和进程管理内部调用尚不具备强制抢占能力。
Failed 恢复、强杀和硬重启仍走带外通道。

扫描支持运行期间增量发现：已有运行记录的插件固定使用原目录快照（含鉴权策略），新 ID 正常校验并发现。
磁盘删除、覆盖已有插件不会悄悄改变已发布路由。普通 scan 不更新已有运行记录，
停止后的版本变更必须显式调用 update，卸载后调用 reinstall。
新插件和停止后更新不需要重启宿主；不提供运行中无损换版。
列表的 state 返回真实运行状态（尚未启动为 Staged），runtime 保留完整运行信息，warnings 提供兼容警告。

## 阶段三：停止后安装与更新

install/update/reinstall 复用生命周期异步接口，返回202和operation_id，查询任务终态。
install 只接受管理器无旧记录的插件；update 要求可见 Staged/Stopped；reinstall 要求已卸载的不可见 Stopped。
任一旧pid仍存在、inflight不为0、Running/Starting/Draining/Backoff/Failed均拒绝，不会自动停用或复活Failed。
成功后统一Staged、visible=true、started=false；需要另行start。旧gen保留，下次spawn才递增。

流程：管理员先drain并等待任务成功，再在受信插件目录原子部署完整签名新包，调用update。
校验失败不发布新路由、不覆盖管理器记录，但不会恢复管理员已替换的磁盘文件；这不是磁盘版本回滚系统。
prepare与publish会检查目录、清单、门禁及整包SHA256摘要，publish再次复核；
预分配路由快照后调用管理器停止状态登记，登记失败不切换快照。仅成功后发布新路由和登记权限点。
旧权限点不删除、不撤销历史角色授权；同一perm复用意味着已有授权继续有效，需管理员审核。
目录可写者必须是可信部署管理员；多次摘要校验仍不能替代不可变存储，不能承诺消除文件替换TOCTOU。
不执行数据库破坏性迁移，不删data或业务表，不提供自动版本降级/回滚。

本轮新增package_stage_test（无需root，检查状态矩阵与登记前后记录）并扩展catalog_test的候选发布测试。
真实sandbox_integration_test也扩展为停止后更新、坏签名保持、卸载/重装、代际递增及数据标记保留。
该集成用例复用同一hello.so并更新manifest版本，验证管理流程，不代表已覆盖不同二进制行为切换。
运行中update必须拒绝且不影响原实例；所有成功登记仍需显式start。
编译测试由Devin执行：

```sh
cmake -S . -B build-sandbox -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox --target catalog_test package_stage_test -j4
ctest --test-dir build-sandbox -R '^(catalog_test|package_stage_test)$' --output-on-failure
```

以上命令从plugin-sandbox目录执行；完整HTTP及真实换版启动链路仍需要独立验收。

## 业务路由

```json
{"routes":[
  {"method":"GET","path":"/info","auth":"public"},
  {"method":"GET","path":"/profile","auth":"login"},
  {"method":"POST","path":"/device","auth":"permission","perm":"plugin:foo:device:add"}
]}
```

完整请求路径为 `/api/plugin/foo/info` 等。

- public：允许匿名；仍执行注册检查、运行状态检查、限流和 SandboxToken 内部认证。
- login：要求有效登录。
- permission：要求登录和 perm 授权，管理员按现有规则放行。
- 未声明路由：403，管理员也不能绕过。
- method+path 字面精确匹配，无通配符或路径参数。
- 缺 auth 但有非空 perm 的旧声明，安全推断为 permission 并警告；其他缺失拒绝。
- 权限点写 sys_menu，角色授权由管理员操作 sys_role_menu，不自动授予权限。
- 不同插件可以声明相同局部路由；同插件重复 method+path 拒绝。

auth 属于新的后端路由声明约定，不改变插件 C ABI。SDK 不处理 JWT，不提供注释代码式鉴权开关。
签名必须覆盖更新后的 manifest；不能只改 auth 不重新签名。

## 独立编译（由开发者执行）

Linux/WSL，在仓库根目录执行：

```sh
cmake -S plugin-sandbox -B build-sandbox -DCMAKE_BUILD_TYPE=Debug -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox --target ruoyi_sandbox catalog_test ruoyi_hello_plugin -j4
ctest --test-dir build-sandbox -R '^catalog_test$' --output-on-failure
```

## 阶段二：真实沙箱集成测试

新增 `sandbox_integration_test`，链接静态库，不依赖 Drogon。
测试使用临时目录和临时签名包，不修改生产插件目录；真实隔离保持开启。
非 root 返回 77，CTest 显示 Skipped，不算集成验收通过；root 下启动失败必须失败。

在仓库根目录配置后执行（编译/运行由开发者完成）：

```sh
cmake --build build-sandbox --target sandbox_integration_test -j4
sudo ctest --test-dir build-sandbox -R '^sandbox_integration_test$' --output-on-failure
```

如果当前位于 plugin-sandbox 且构建目录在其内部，使用同名 build-sandbox 即可。
也可直接运行 `sudo ./build-sandbox/sandbox_integration_test "$(realpath ./build-sandbox/plugins/hello.so)"`。
需要 root、可用的 Linux namespace、seccomp，以及既有隔离部署所需的用户/目录权限。
测试不以关闭隔离或把实际启动失败标为 skip 来通过。

本轮传输修正：AF_INET TCP 不再使用仅适用于受支持本地传输的 SO_PEERCRED 来认证 PID；
业务请求仍验证按代际绑定的 SandboxToken，无效认证不累计触发进程停机。
这是对契约 F17' 的纠正，不代表 loopback 本身构成身份认证。
Landlock 权限按真实 ABI 版本选择（REFER=2，TRUNCATE=3，IOCTL_DEV=5），
仅额外授予对应 manifest.json 的只读访问，不放开整个插件目录。
这些变更仍需真实 Linux 回归，本轮未执行测试。

catalog_test 是无 Drogon 的清单/路由/扫描单元测试，不证明 OS 隔离或 HTTP 管理接口通过。
主程序接线文件仍需单独编译验证。现有沙箱隔离、数据库超时及其他历史问题不因本阶段完成而视为解决。
