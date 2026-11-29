# 第一批架构差距修复（未编译/未运行）

## 已编码

1. 新PG原生ConnectionConfig包含host派生plugin_id；service执行连接注入身份。
   connectPg绑定app.plugin_id及quoted search_path，确认database/session_user/current_user/current_schema，
   运行角色拒管理属性和角色成员资格。source probe无plugin_id不宣称完成插件RLS验证。
2. 实际隔离启动协议：端口/notify fd -> version1 isolation RYP2 -> 宿主确认I -> dlopen/start -> ready RYP2。
   未验证档位为0，DbProxy按插件拒绝访问；Landlock成功4、仅chroot保守2且只读；皆无文件隔离直接拒启。
   bootstrap结果在dlopen前生成，后续插件报告不能改变生效档位；status输出actual_tier/actual_isolation。
   health按活跃实例最低actual tier，无实例为0，不能伪造4。
3. drain后监督stop(0)最多3秒，超时强杀gen2/gen1，标Failed，不并发重入插件回调；再等待回收有上限。
   注意：尚未完整实现stop(0)->stop(1)->kill契约，因为当前ABI未声明force可与卡住stop安全并发；
   这是安全降级，不是三级收口完成。宿主退出保留P06全局1秒后kill，不逐插件串行等3秒。
4. ctl restart独立delay=0路径，不作负移位、不增加崩溃指标；真正崩溃才递增计数并退避。
5. check_versions读取实际RUOYI宏，按ABI1/SDK102/schema1兼容元组验证，不比较不同编码数字。
   新增独立plugin-sandbox CI，master/main/develop触发，编译原生依赖与非特权测试；privileged必须另设隔离runner。

## 协议与测试影响

旧主程序/旧沙箱若混用不支持新握手必须拒绝，宿主与沙箱应同一二进制一起更新。
无Landlock且未准备chroot的Linux原先可能继续降级，现在拒启；不得为跑绿关闭隔离。
直接构造DbProxy客户端的单元fixture需要显式setPluginTier，生产只允许管理器可信bootstrap设置。
宿主原始tier探测指标仍需后续统一为实例有效档位聚合，不能仅据该gauge判断实际隔离。
本轮未补真实PG集成夹具/stop卡死夹具；现有集成测试新增actual tier断言不代替这些验收。

## Devin执行

```sh
bash scripts/check_versions.sh .
cmake -S . -B build-sandbox -DRUOYI_SANDBOX_BUILD_TESTS=ON
cmake --build build-sandbox -j4
ctest --test-dir build-sandbox -LE privileged --output-on-failure
sudo ctest --test-dir build-sandbox -L privileged --output-on-failure
```

必须额外验新PG插件身份/RLS读写、错误schema拒绝；文件隔离不支持/规则失败的拒启；
卡住stop超时Failed与PID回收；ctl restart不增crashes且无负移位；新握手无报告/伪造/超时拒绝。
主项目HTTP文件仍需主程序编译验证。CI文件仅写入本地，未提交/推送/触发远端。
