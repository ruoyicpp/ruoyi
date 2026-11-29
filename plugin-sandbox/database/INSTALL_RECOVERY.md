# 阶段4+5：持久化安装协调（源码交付，未验收）

- 已修复provisioner_plan_test的MySQL JSON raw literal分隔符冲突（R"MYSQL）。
- 新增InstallCoordinator：prepared -> initializing -> database_ready -> publishing -> completed。
- 回调失败/异常、保存失败尽力写needs_review；只保存固定阶段错误，不保存数据库原始错误或凭据。
- private现存state_dir0700、host属主、nofollow逐级打开、journal/lock0600/singlelink、flock、原子rename/fsync。
- 安装操作在数据库副作用之前写入状态。同包重试（包括completed）均重验数据库再发布，以恢复丢失的内存状态。
- 未完成不同包摘要拒绝，不用新版本覆盖中断状态；已完成才允许下一版。
- 宿主install/update/reinstall已接协调器；发布成功后journal失败可以同包重试，Staged重放不会启动SO。
- start发现不完整journal拒绝；GET /api/plugin-sandbox/installations/{id}管理员查询持久阶段。
- 状态目录为data_root/install-state，不能放包目录；data_root须提前建好，具有沙箱所需遍历权限，子目录install-state保持0700。
- 恢复目前由管理员对同一签名包重试原安装API触发，不在进程启动时自动执行第三方代码/数据库变更。
- coordinator hooks必须幂等；MySQL/Mongo底层pending对象无法确认时仍需人工，不自动删除或假回滚。

## 未完成项

自动创建账号、网页配置写入/在线重载、完整公平池尚未实现；不能将阶段4+5整体标完成。
Mongo可选SDK和TLS为上一批源码，仍需回归。数据库/文件不是原子事务，本协调器提供持久阶段与复核重试，不提供分布式ACID。

## Devin验证（从plugin-sandbox目录）

```sh
cmake -S . -B build-sandbox -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox --target provisioner_plan_test install_coordinator_test database_config_test -j4
ctest --test-dir build-sandbox -R '^(provisioner_plan_test|install_coordinator_test|database_config_test)$' --output-on-failure
```

单元测试只模拟回调，不证明PG/MySQL/Mongo恢复通过；需真实实例故障注入数据库成功/发布前退出/发布后保存失败/同包重试/异包拒绝及HTTP启动准入。
本轮未编译、未运行测试、未连接数据库。
