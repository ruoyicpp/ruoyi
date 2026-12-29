# 主程序接线交接（未编译/未运行）

本轮检查主CMake已链接ruoyi_sandbox并编译PluginSandboxSetup.cc/RuoyiCtl.cc；数据库子库经传递链接进入主程序。
main首逻辑分派__sandbox/ctl，之后configInit->pluginsandbox init->setupHttp->注册管理路由。
StartupAdvice在DatabaseInit后注册插件权限点，不自动授角色权限。

本轮修正：
- main作用域清理覆盖提前return、异常；catch在等待用户输入前先shutdown。
- metrics/alert改joined线程，alert可唤醒，metrics poll200ms不阻塞accept/idle client。
- metrics仅监听127.0.0.1，远程Prometheus需受控代理/独立策略，不能依赖原0.0.0.0行为。
- shutdown不依赖init完全成功；先停并join辅助线程、再队列/管理器/代理；最后释放catalog/coordinator。
- 路径集中转绝对路径，避免数据库状态路径验证与相对plugins_root不一致。

配置需显式安全：plugins_root必须在所有document_root/frontend/uploads外；
data_root预建并有沙箱遍历权限，install-state由宿主创建0700；database.state_dir单独预建0700。
启用pluginSandbox.database使用独立配置，SQLite不需要凭据、不加密。
主config.json原文件未修改，不含任何新生产密码。

编译由用户/Devin在仓库根已有Linux构建环境完成：
cmake -S . -B <原主程序构建目录> -DRUOYI_PLUGIN_SANDBOX=ON
cmake --build <原主程序构建目录> --target ruoyi-cpp -j4
不要覆盖使用中的发布二进制；先在预发布目录运行。

验收：正常启动/缺配置失败/启动中途失败退出不挂线程；
GET plugins/数据库sources/config不泄密；生命周期202+operation查询；
坏签名拒绝；数据库初始化失败不启动；public/login/permission三路由；
配置PUT活动插件拒绝、坏配置保旧、停止后切换；SIGTERM收口与无残余沙箱。
主程序接线并未通过静态库测试自动验证；本轮未编译或测试，不能宣称上线完成。
