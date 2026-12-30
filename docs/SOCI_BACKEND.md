# SOCI 数据库后端

ruoyi-cpp 支持通过 CMake 选项 `RUOYI_DB_SOCI` 切换到底层由
[SOCI](https://github.com/SOCILabs/soci)（Simple Open Call Interface）
驱动的数据库抽象层。SOCI 是编译进项目的静态库（`soci-master/`，4.2.0），
支持 PostgreSQL / MySQL / MariaDB / SQLite 三个后端。

## 与其他后端的关系

`src/services/DatabaseService.h` 顶部按编译宏二选一分发，**对外 API 完全
一致**，所有 controller/service 代码无需改动：

| 编译选项 | 实现文件 | 说明 |
|---|---|---|
| （默认） | `DatabaseService.h` 内建实现 | libpq / drogon_pg_driver，代号 `0` |
| `RUOYI_DB_MYSQL=ON` | `DatabaseServiceMysql.h` | 同步 libmariadb/mysqlclient |
| `RUOYI_USE_PG_DRIVER=ON` | `DatabaseServicePg.h` | 自研连接池 + 熔断 |
| `RUOYI_DB_SOCI=ON` | `DatabaseServiceSoci.h` | SOCI 抽象层 |

`DatabaseServiceSoci.h` 内部用 `DbBackend` 枚举区分实际后端：

| 代号 | 后端 |
|---|---|
| `kLegacyPg = 0` | 原有 drogon/libpq PG 路径 |
| `kMysql = 1` | `RUOYI_DB_MYSQL` 编译的 MySQL 后端 |
| `kSociPg = 10` | SOCI + PostgreSQL |
| `kSociMysql = 11` | SOCI + MySQL/MariaDB |
| `kSociSqlite = 12` | SOCI + SQLite |

## 编译

```bash
# 需要对应后端的开发库：
#   PostgreSQL → libpq-dev / libpq-devel / postgresql-devel
#   MySQL      → libmysqlclient-dev / default-libmysqlclient-dev / mysql-devel
#   SQLite     → libsqlite3-dev / sqlite-devel
cmake -S . -B build -DRUOYI_DB_SOCI=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

- `RUOYI_DB_SOCI` 默认 **OFF**，不影响现有构建。
- SOCI 后端按 AUTO 探测：系统里有哪个开发库就编译进哪个 backend
  （`RUOYI_SOCI_PG` / `RUOYI_SOCI_MYSQL` / `RUOYI_SOCI_SQLITE` 宏）。
- 只想要部分后端时，先装对应开发库即可，无需额外开关。
- Windows 暂不支持（CMake 条件自动排除，回落默认 libpq 构建）。
- SOCI 自身源码在 `soci-master/`（已含 fmt 与 sqlite3 amalgamation
  子模块内容，离线可编译）。

## 运行时配置

`config.json` 的 `database` 段与其他后端完全一致，见
`config.soci.example.json`：

```json
"database": {
  "type": "mysql",        // postgresql / mysql / mariadb / sqlite
  "host": "127.0.0.1",
  "port": 3306,
  "dbname": "ruoyi",
  "user": "root",
  "passwd": "",
  "sqlite_path": ""       // SQLite 双写/回退库，空则用系统临时目录
}
```

行为与其他后端一致：

- 主库可用 → 读写主库；DML 同时双写 SQLite。
- 主库不可用 → 自动切 SQLite 回退，DML 进入 `pendingSync_` 队列，
  主库恢复后自动回写（最多重试 3 次，超限进死信）。
- `type=mysql/mariadb` 时跳过 PG 方言 DDL，与 `RUOYI_DB_MYSQL` 后端相同，
  需手动导入 `sql/mysql_schema.sql` 建表。

## SQL 方言

代码里 SQL 统一按 **PostgreSQL 语法**书写（`$1`/`$2` 或 `?` 占位符、
`RETURNING`、`ILIKE` 等），`DatabaseServiceSoci.h` 在执行前把占位符
改写成 SOCI 的 `:pN` 命名参数。注意：

- **方言差异仍在 SQL 文本层**——SOCI 只负责连接/绑定/取值，
  `ILIKE`、`::` 转换、PG 专有函数在 MySQL/SQLite 后端上仍会语法报错，
  需要按 `database.type` 分支或保持兼容写法。
- SQLite 双写库与回退库同样走 SOCI `sqlite3` backend。

## 已知限制

- **SQLite 加密不支持**：SOCI sqlite3 backend 不支持 sqlcipher /
  sqlite3mc 文件级加密，`setCipherKey()` 在本后端下仅告警忽略。
- SOCI 为同步阻塞模型（单连接 + 全局互斥锁），与
  `DatabaseServiceMysql.h` 的并发模型一致；高并发场景吞吐低于
  libpq 异步池。
- `soci::session` 单连接，事务（`BEGIN`/`COMMIT`/`ROLLBACK`）期间
  由同一把互斥锁独占。

## CI 构建产物

`.github/workflows/build-distros.yml` 的 `build-soci` job 在
ubuntu:24.04 容器里以 `-DRUOYI_DB_SOCI=ON` 构建，产物
`ruoyi-cpp-soci-ubuntu-24.04.tar.gz` 随 nightly Release 发布。
该 job 为 best-effort（`continue-on-error`），失败不阻塞其他构建。
