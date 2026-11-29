# 插件工件保密边界与部署检查

.so、manifest、签名、备份以及压缩副本均按敏感部署工件管理，不能作为公开前端资源。
本轮没有加入包加密，也没有加入包文件下载API。

## 当前已确认与限制

- 阶段四新增严格package_integrity v1：HMAC仍覆盖manifest原始字节，由签名内的SHA256条目绑定SO/schema；缺失摘要或工件集合/内容变化返回5001。该实现尚待Devin编译回归，不宣称测试通过。
- 候选发布的整包SHA256另用于发布期间变更复核；两者都不能替代加载时不可变路径与可信目录权限。旧包需离线重新签名，不能直接沿用旧sig。
- sig不是秘密；HMAC用于离线校验是正常用途，不泄露强随机密钥。危险在弱密钥被离线猜测，密钥至少256位随机，勿与沙箱转发密钥长期共用。
- 目录访问边界只能阻止经已检查文件服务访问私有目录，无法阻止root、服务账号被控、硬链接、另存副本或插件自己返回其进程可读文件。
- 应拒不可信账号写入公开树及部署树；canonical后打开仍存在TOCTOU，不可作为对恶意本地写入者的完整防线。

## HTTP保护

执行Linux沙箱宿主初始化时，配置plugins_root保护根；即使执行功能关闭仍保护该根。
plugins_root与Drogon document_root（缺省当前工作目录）、启用的frontend.dist_path、uploads发生祖先/子目录重叠时拒绝启动。
配置重载在loadConfigFile前检查静态根冲突，plugins_root热变更要求重启。
已加固/profile、/common/download、旧插件frontend、FrontendHost的规范化路径边界；旧frontend允许资源不等于允许整个插件目录。
保护根仅在RUOYI_PLUGIN_SANDBOX装配时初始化；未启用该构建功能的部署不可据此假设保护已建立。

Drogon内置静态服务、外部nginx和其他文件接口不能仅靠以上手写handler检查保证。
公开树内不允许指向私有目录的symlink/junction，部署检查应递归验证；本轮启动检查只比较根路径，没有递归扫描所有静态树链接。
外部nginx实际生效配置需要Devin检查 `nginx -T`（输出可能有敏感项，分享前脱敏）：所有root/alias均不能覆盖插件路径，关闭autoindex仍不能阻止已知文件名下载。
可加URL deny纵深保护，但必须覆盖所有域名、直连后端及其他alias；不能将URL deny当成磁盘隔离替代。

## 权限基线（需部署侧落实）

推荐专用服务属主、受控插件只读组：目录0750，文件0640；受信部署账号可写，沙箱账号仅有读/遍历权。
当前沙箱分配到ruoyi-p0/p1/p2或nobody；setgroups可能清空附加组，因此不能仅添加补充组就认为可读。
需按实际有效gid配置专用主组或精确ACL；nobody不建议用于敏感插件。root运行的部署服务也不能简单按属主推断访问隔离。
.so无需Unix文件执行位即可dlopen；目录必须有x。Landlock EXECUTE是独立内核权限语义，不等同chmod文件x。
本轮未自动chmod/chown，避免破坏现有降权读取；由Devin检查实际uid/gid/ACL后落实，不使用chmod -R 777。

## 审计

候选更新可复核整包摘要且安装操作有操作审计，但普通scan固定旧快照时不读取已保护包，因此没有“所有磁盘变化必告警”保证。
任意进程直接读文件不会经过catalog，需auditd/fanotify或部署管线记录读/写事件；勿声称应用日志能覆盖本地任意读取。
secret不得放在插件目录；目录整包检查不替代日志/环境/崩溃core的密钥泄露检查。

## 测试交接

新增artifact_guard_test验证目录包含、同前缀非子目录、../及symlink目标拒绝，无需Drogon。
未编译或运行。除单元测试外，必须验证正常前端资源200、插件文件通过公开入口404/拒绝、配置冲突启动失败、冲突热重载拒绝且旧配置保留。
扩展名测试应包含.so、manifest.json、manifest.sig、无扩展名、备份、gz/br，且覆盖匿名与登录用户。
