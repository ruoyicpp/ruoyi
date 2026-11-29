# 第二批首轮交付（未编译、未运行）

## 已编码

- database/fair_gate.h：FIFO admission、4并发/64等待/3秒等待，RAII permit。
- DatabaseService：每插件Session/独占锁，execute不跨持全局服务锁进行网络调用；实例总连接30，包括connect预留和probe/provision保守预留；闲置非事务连接可淘汰。
- 显式事务10秒后下一次请求回滚并拒原请求；没有主动清扫线程。
- 旧DbProxy::globalPool读取新service统计。IPC代理serveOne仍同步，不能宣称IPC已4并发。
- GET/PUT /api/plugin-sandbox/database/config：管理员只读脱敏、提交完整配置（不允许明文密码字段，使用env引用）。PUT返回202操作任务。
- 配置替换要求所有插件pid消失/inflight=0且无Backoff/Starting/Draining；候选先私有文件验证，现配置私有原子替换，代理停止后切换service。
- config_store仅替换已存在宿主拥有0600文件，父目录不得group/world writable，nofollow路径；不接受HTTP传任意保存路径。
- 新真实PG只读探针pg_session_integration_test：明确隔离plugin_test库+TLS，缺环境配置77跳过。测试文件末提供人工fixture，不自动创建/删除数据库对象。

## 限制与未完成

- 自动创建账号、动态quota/阈值管理、停止卡死专用夹具本轮尚未完成。
- 配置候选start只验证配置，不连接所有数据库；连接探测须单独调用。
- config磁盘替换与内存指针切换仍不是跨资源事务；dir fsync失败结果unknown，需核查磁盘；服务切换异常路径仍需HTTP故障注入。
- 服务stop可能等待底层阻塞调用，底层5秒timeout不等于网络黑洞下严格墙钟截止，不支持无感迁移活跃事务。
- pool最大30是每DatabaseService实例，不是跨进程；事务不淘汰，缺主动超时回收。
- FIFO保证准入不是完成顺序；perplugin等待也有界。
- 真实PG探针只读不写，不能代替写入越权/回滚集成测试。脚本SQL手工部署必须仅测试库，不用于生产。

## Devin验证（plugin-sandbox目录）

```sh
cmake -S . -B build-sandbox -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox --target fair_gate_test config_store_test database_config_test pg_session_integration_test -j4
ctest --test-dir build-sandbox -R '^(fair_gate_test|config_store_test|database_config_test)$' --output-on-failure
```

真实PG环境变量见tests/pg_session_integration_test.cc，配置后单独跑对应CTest。
主程序PluginSandboxSetup.cc需主程序编译及HTTP管理员/匿名拒绝、活动插件拒配置更新、坏配置保旧、有效配置停止后切换验证。
本轮所有新增功能均未编译/运行，旧全绿记录不替代此轮验收。
