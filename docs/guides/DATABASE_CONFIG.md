# 数据库配置指南

## 📋 概述

项目支持 **MySQL 和 PostgreSQL** 两种数据库，通过 `config.json` 的 `database.type` 字段进行配置。

## 🔧 配置方式

### PostgreSQL（默认推荐）

**config.json:**
```json
{
  "database": {
    "type": "postgresql",
    "host": "127.0.0.1",
    "port": 5432,
    "dbname": "ruoyi",
    "user": "postgres",
    "passwd": "password",
    "charset": "utf8mb4"
  }
}
```

### MySQL

**config.json:**
```json
{
  "database": {
    "type": "mysql",
    "host": "127.0.0.1",
    "port": 3306,
    "dbname": "ruoyi",
    "user": "root",
    "passwd": "password",
    "charset": "utf8mb4"
  }
}
```

## 📊 配置参数说明

| 参数 | 说明 | PostgreSQL 默认值 | MySQL 默认值 |
|------|------|------------------|-------------|
| `type` | 数据库类型 | `postgresql` | `mysql` |
| `host` | 数据库主机 | `127.0.0.1` | `127.0.0.1` |
| `port` | 数据库端口 | `5432` | `3306` |
| `dbname` | 数据库名称 | `ruoyi` | `ruoyi` |
| `user` | 数据库用户 | `postgres` | `root` |
| `passwd` | 数据库密码 | `password` | `password` |
| `charset` | 字符集 | `utf8mb4` | `utf8mb4` |

## 🚀 快速开始

### 1. PostgreSQL 配置

```bash
# 创建数据库
createdb -U postgres ruoyi

# 导入数据
psql -U postgres -d ruoyi -f src/mysql/postgresql.sql

# 启动服务
./ruoyi-cpp
```

### 2. MySQL 配置

```bash
# 创建数据库
mysql -u root -p -e "CREATE DATABASE ruoyi CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;"

# 导入数据
mysql -u root -p ruoyi < src/mysql/mysql.sql

# 启动服务
./ruoyi-cpp
```

## 📁 配置文件

| 文件 | 说明 |
|------|------|
| `config.json` | 主配置文件（PostgreSQL） |
| `config.mysql.json` | MySQL 配置示例 |

### 使用 MySQL 配置

```bash
# 方式 1：复制配置文件
cp config.mysql.json config.json

# 方式 2：修改现有配置
# 编辑 config.json，将 "type": "postgresql" 改为 "type": "mysql"
```

## 🔄 运行时切换

无需重新编译，只需修改 `config.json` 中的 `database.type` 字段：

```bash
# 从 PostgreSQL 切换到 MySQL
# 1. 修改 config.json
# 2. 重启服务

# 从 MySQL 切换到 PostgreSQL
# 1. 修改 config.json
# 2. 重启服务
```

## 🧪 测试连接

### PostgreSQL

```bash
# 测试连接
psql -h 127.0.0.1 -U postgres -d ruoyi -c "SELECT version();"

# 查看表
psql -h 127.0.0.1 -U postgres -d ruoyi -c "\dt"
```

### MySQL

```bash
# 测试连接
mysql -h 127.0.0.1 -u root -p ruoyi -e "SELECT VERSION();"

# 查看表
mysql -h 127.0.0.1 -u root -p ruoyi -e "SHOW TABLES;"
```

## 📊 数据库初始化

### PostgreSQL

```bash
# 创建数据库和用户
sudo -u postgres psql << EOF
CREATE DATABASE ruoyi;
CREATE USER ruoyi WITH PASSWORD 'password';
ALTER ROLE ruoyi SET client_encoding TO 'utf8';
ALTER ROLE ruoyi SET default_transaction_isolation TO 'read committed';
ALTER ROLE ruoyi SET default_transaction_deferrable TO on;
ALTER ROLE ruoyi SET default_transaction_read_only TO off;
ALTER ROLE ruoyi SET timezone TO 'UTC';
GRANT ALL PRIVILEGES ON DATABASE ruoyi TO ruoyi;
EOF

# 导入数据
psql -U ruoyi -d ruoyi -f src/mysql/postgresql.sql
```

### MySQL

```bash
# 创建数据库和用户
mysql -u root -p << EOF
CREATE DATABASE ruoyi CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
CREATE USER 'ruoyi'@'localhost' IDENTIFIED BY 'password';
GRANT ALL PRIVILEGES ON ruoyi.* TO 'ruoyi'@'localhost';
FLUSH PRIVILEGES;
EOF

# 导入数据
mysql -u ruoyi -p ruoyi < src/mysql/mysql.sql
```

## 🔍 常见问题

### Q: 如何检查当前使用的数据库？

**A:** 查看 `config.json` 中的 `database.type` 字段，或查看启动日志：

```
[INFO] [DatabaseAdapter] Initialized with type: PostgreSQL
```

### Q: 如何从 PostgreSQL 迁移到 MySQL？

**A:**
1. 修改 `config.json` 中的 `database.type` 为 `mysql`
2. 修改数据库连接参数（host、port、user、passwd）
3. 在 MySQL 中创建数据库并导入 `src/mysql/mysql.sql`
4. 重启服务

### Q: 两个数据库可以同时使用吗？

**A:** 不可以。一个服务实例只能连接一个数据库。如果需要同时使用两个数据库，需要启动两个服务实例。

### Q: 如何备份数据库？

**A:**

PostgreSQL:
```bash
pg_dump -U postgres ruoyi > backup.sql
```

MySQL:
```bash
mysqldump -u root -p ruoyi > backup.sql
```

### Q: 如何恢复数据库？

**A:**

PostgreSQL:
```bash
psql -U postgres ruoyi < backup.sql
```

MySQL:
```bash
mysql -u root -p ruoyi < backup.sql
```

## 📝 配置示例

### 本地开发环境

```json
{
  "database": {
    "type": "postgresql",
    "host": "localhost",
    "port": 5432,
    "dbname": "ruoyi_dev",
    "user": "postgres",
    "passwd": "dev_password",
    "charset": "utf8mb4"
  }
}
```

### 生产环境（PostgreSQL）

```json
{
  "database": {
    "type": "postgresql",
    "host": "db.example.com",
    "port": 5432,
    "dbname": "ruoyi_prod",
    "user": "ruoyi_user",
    "passwd": "secure_password",
    "charset": "utf8mb4"
  }
}
```

### 生产环境（MySQL）

```json
{
  "database": {
    "type": "mysql",
    "host": "db.example.com",
    "port": 3306,
    "dbname": "ruoyi_prod",
    "user": "ruoyi_user",
    "passwd": "secure_password",
    "charset": "utf8mb4"
  }
}
```

## 🔐 安全建议

1. **不要在 config.json 中硬编码密码**
   - 使用环境变量
   - 使用 Vault 密钥管理
   - 使用 .env 文件（仅开发环境）

2. **使用强密码**
   - 至少 12 个字符
   - 包含大小写字母、数字、特殊字符

3. **限制数据库访问**
   - 仅允许应用服务器 IP 访问
   - 使用防火墙规则
   - 启用 SSL/TLS 连接

4. **定期备份**
   - 每天自动备份
   - 存储在安全位置
   - 定期测试恢复

## 📚 相关文件

- `config.json` - 主配置文件
- `config.mysql.json` - MySQL 配置示例
- `src/mysql/db_sql_map.h` - SQL 宏定义
- `src/mysql/DatabaseAdapter.h` - 数据库适配器
- `src/mysql/mysql.sql` - MySQL 初始化脚本
- `src/mysql/postgresql.sql` - PostgreSQL 初始化脚本

## 🚀 下一步

1. ✅ 选择数据库（PostgreSQL 或 MySQL）
2. ✅ 修改 `config.json` 配置
3. ✅ 创建数据库并导入初始化脚本
4. ✅ 启动服务
5. ✅ 访问 http://localhost:18080

---

**数据库配置完成！** 🎉
