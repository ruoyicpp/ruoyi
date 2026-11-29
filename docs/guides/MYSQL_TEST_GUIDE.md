# MySQL 适配测试指南

> 说明：本项目默认使用 PostgreSQL（SQLite 自动降级）。MySQL 适配通过 `DatabaseAdapter` 运行时 SQL 方言转换实现，属可选验证路径。

## 前置条件

- 已完成项目编译（见 [编译说明](编译说明.md)）
- MySQL 5.7+ / 8.0 已安装并运行（默认端口 3306）

## 1. 创建数据库

```bash
mysql -u root -p
```

```sql
CREATE DATABASE ruoyi CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
-- 建议创建专用账号,不要用 root
CREATE USER 'ruoyi'@'localhost' IDENTIFIED BY '<MYSQL_PASSWORD>';
GRANT ALL PRIVILEGES ON ruoyi.* TO 'ruoyi'@'localhost';
FLUSH PRIVILEGES;
EXIT;
```

## 2. 导入初始化脚本

```bash
mysql -u ruoyi -p'<MYSQL_PASSWORD>' ruoyi < src/mysql/mysql.sql
```

## 3. 验证导入

```bash
mysql -u ruoyi -p'<MYSQL_PASSWORD>' ruoyi -e "SHOW TABLES;" | wc -l
mysql -u ruoyi -p'<MYSQL_PASSWORD>' ruoyi -e "SELECT COUNT(*) AS user_count FROM sys_user;"
```

## 4. 配置并启动

`config.json` 中 `database` 节切换为 MySQL：

```json
"database": {
  "type": "mysql",
  "host": "127.0.0.1",
  "port": 3306,
  "dbname": "ruoyi",
  "user": "ruoyi",
  "passwd": "<MYSQL_PASSWORD>"
}
```

启动服务，预期日志：

```
[DatabaseAdapter] Initialized with type: MySQL
[DatabaseAdapter] Initialized with type: MySQL, host: 127.0.0.1:3306, dbname: ruoyi
[info] Listening on 0.0.0.0:18080
```

## 5. 验证

- 浏览器访问 `http://localhost:18080`，应出现登录界面
- `SHOW PROCESSLIST;` 中应能看到来自 ruoyi-cpp 的连接

## 故障排查

| 错误 | 原因 | 处理 |
|---|---|---|
| `Connection refused` | MySQL 未启动 | 启动 MySQL 服务，确认 3306 监听 |
| `Access denied` | 账号/密码错误 | 核对 config.json 与实际授权 |
| `Unknown database` | 库未创建 | 执行建库语句 |
| `Table doesn't exist` | 脚本未导入 | 导入 `src/mysql/mysql.sql` |
| 日志无 `Initialized with type: MySQL` | `database.type` 未生效 | 检查 config.json `database` 节 |

## 安全提示

- 文档与配置文件中**不要写入真实密码**，使用环境变量或占位符
- 生产环境 MySQL 应绑定 `127.0.0.1` 或内网地址，勿对公网开放
