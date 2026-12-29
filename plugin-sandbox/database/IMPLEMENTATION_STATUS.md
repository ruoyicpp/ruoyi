# 数据库能力补齐进度（未编译/未运行）

## 本轮已编码

- 可选文档C SDK：abi/plugin_document_sdk.h。插件额外导出plugin_bind_document_services，拷贝版本1/struct_size表，在plugin_load前绑定；不改变基础ServiceTable与七个OPS。
- document_operation(op,collection,json,&out)经fd4转宿主；只允许find/insert/update/delete，继续受配置插件身份、操作和collection授权；返回内存由扩展表sdk_free释放。
- runtime native与provisioner admin/runtime连接统一TLS默认开启、校验证书与主机名；需要tls.ca_file。PG verify-full、MySQL enforce+verify、Mongo TLS+CA/合并PEM。
- sources允许tls={required,ca_file,cert_file,key_file}，明确required=false才允许测试环境明文；旧配置缺TLS现在拒绝，需要迁移。
- Mongo客户端证书和私钥须合并PEM，cert_file指向该文件；PG/MySQL需cert/key配对。
- 配置单元测试夹具显式required=false，仅本地策略测试，不访问网络。

## 五项尚未全部完成

1. 自动创建受限账号：未实现，仍要求管理员预建；不能为了自动化默认用超管，也不能只生成密码而不安全持久化。
2. Mongo文档SDK已编码但无插件示例/真实集成验证；不要声明生产可用。
3. 网页配置写入/在线重载、公平连接池：未实现；现服务粗粒度锁仍串行。TLS源码已实现待验证。
4. MySQL/Mongo已有持久journal及漂移检查，pending对象仍可能需人工复核；不存在可靠整体事务回滚。
5. 数据库与插件发布仍不是分布式事务；尚未实现持久化安装协调器/启动恢复协调。

## Devin验证

先全量重配并构建；运行已有database_config_test/provisioner_plan_test/schema_plan_test，再单独验证真实驱动与安装器的CA错误/主机名错误/有效TLS，确认required=false不会静默被配置忽略。
基础SDK回归和Mongo扩展均需测试；不得拿旧测试通过结果替代本轮验证。
密钥、密码、连接URI和私钥内容不能贴进测试日志。
