#pragma once
// =============================================================
// DatabaseServiceSoci.h — SOCI 数据库抽象层后端
// 当 CMake 选项 RUOYI_DB_SOCI=ON 时由 DatabaseService.h 分发引入。
// 公开 API（class DatabaseService / QueryResult / Transaction）
// 与 PG / MySQL / libpq 版本完全一致，所有控制器代码无需改动。
//
// 后端代号（DbBackend）：
//   kLegacyPg   = 0  原有 drogon/libpq PG 路径（本文件不使用）
//   kMysql      = 1  RUOYI_DB_MYSQL 编译的 MySQL 后端
//   kSociPg     = 10 SOCI + PostgreSQL
//   kSociMysql  = 11 SOCI + MySQL/MariaDB
//   kSociSqlite = 12 SOCI + SQLite（同时作为双写/回退库）
//
// 特性：
//   - 单连接 + 全局互斥锁；BEGIN/COMMIT/ROLLBACK 天然独占事务
//   - SQL 入口统一按 PostgreSQL 语法书写（$N 占位符），
//     执行前经 toSociSql() 转成 SOCI 的 :pN 绑定（? 也兼容）
//   - SQLite 双写/应急回退逻辑与其他后端一致（同样走 SOCI sqlite3 backend）
//   - 注意：SOCI sqlite3 后端不支持 sqlite3mc/文件级加密，
//     setCipherKey() 在本后端下仅记录并告警，不生效
// =============================================================
#include <string>
#include <vector>
#include <mutex>
#include <iostream>
#include <chrono>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <atomic>
#include <algorithm>
#include <ctime>
#include <soci/soci.h>
#ifdef RUOYI_SOCI_PG
#  include <soci/postgresql/soci-postgresql.h>
#endif
#ifdef RUOYI_SOCI_MYSQL
#  include <soci/mysql/soci-mysql.h>
#endif
#ifdef RUOYI_SOCI_SQLITE
#  include <soci/sqlite3/soci-sqlite3.h>
#endif
#include "common/SqliteCipher.h"
#include "DbMetricsHook.h"

class DatabaseService {
public:
    // --------------------------------------------------------
    // 后端代号（内部区分用；0 = 原有 drogon/libpq PG 路径）
    // --------------------------------------------------------
    enum class DbBackend : int {
        kLegacyPg   = 0,   // 原有 drogon/libpq PostgreSQL
        kMysql      = 1,   // RUOYI_DB_MYSQL 编译的 MySQL 同步后端
        kSociPg     = 10,  // SOCI + PostgreSQL
        kSociMysql  = 11,  // SOCI + MySQL/MariaDB
        kSociSqlite = 12,  // SOCI + SQLite
    };

    // --------------------------------------------------------
    // 通用结果集（与其他后端字段完全一致）
    // --------------------------------------------------------
    struct QueryResult {
        bool valid_ = false;
        std::vector<std::vector<std::string>> data_;
        std::vector<std::vector<bool>>        nulls_;
        int cols_ = 0;

        QueryResult() = default;
        bool ok()   const { return valid_; }
        int  rows() const { return (int)data_.size(); }
        int  cols() const { return cols_; }

        std::string str(int r, int c) const {
            if (r < 0 || r >= (int)data_.size()) return "";
            if (c < 0 || c >= (int)data_[r].size()) return "";
            return data_[r][c];
        }
        int  intVal(int r, int c)  const { auto s = str(r,c); return s.empty() ? 0  : std::atoi(s.c_str()); }
        long longVal(int r, int c) const { auto s = str(r,c); return s.empty() ? 0L : std::atol(s.c_str()); }
        bool boolVal(int r, int c) const {
            auto s = str(r,c);
            return s == "t" || s == "1" || s == "true" || s == "TRUE";
        }
        bool isNull(int r, int c) const {
            if (r < 0 || r >= (int)nulls_.size()) return true;
            if (c < 0 || c >= (int)nulls_[r].size()) return true;
            return nulls_[r][c];
        }
    };

    // --------------------------------------------------------
    // 事务 RAII（单连接 + 互斥锁，事务期间独占连接）
    // --------------------------------------------------------
    class Transaction {
        DatabaseService& db_;
        bool committed_ = false;
    public:
        explicit Transaction(DatabaseService& db) : db_(db) { db_.begin(); }
        ~Transaction() { if (!committed_) db_.rollback(); }
        void commit() { db_.commit(); committed_ = true; }
    };

    static DatabaseService& instance() {
        static DatabaseService inst;
        return inst;
    }

    DatabaseService() = default;
    ~DatabaseService() {
        delete sql_;  sql_  = nullptr;
        delete lite_; lite_ = nullptr;
    }

    // --------------------------------------------------------
    // 连接
    // --------------------------------------------------------
    // SOCI + PostgreSQL：connStr 为 libpq 关键字格式
    //   "host=.. port=.. dbname=.. user=.. password=.."（SOCI 原样转发给 libpq）
    bool connect(const std::string& connStr) {
        return connectBackend(DbBackend::kSociPg, "postgresql", connStr);
    }

    // SOCI + MySQL/MariaDB：conninfo 为 key=value 格式
    bool connectMysql(const std::string& host, unsigned int port,
                      const std::string& dbname, const std::string& user,
                      const std::string& passwd) {
        std::ostringstream cs;
        cs << "host=" << host << " port=" << port << " db=" << dbname
           << " user=" << user << " password=" << passwd;
        return connectBackend(DbBackend::kSociMysql, "mysql", cs.str());
    }

    // SQLite 双写/回退库（SOCI sqlite3 backend；文件路径直传）
    bool connectSqlite(const std::string& path = "ruoyi.db") {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lite_) { delete lite_; lite_ = nullptr; }
        sqlitePath_ = path;
        lite_ = openSession("sqlite3", path);
        if (!lite_) return false;
        useSqlite_ = (sql_ == nullptr);   // 无主库时直接以 SQLite 为主
        if (useSqlite_) backend_ = DbBackend::kSociSqlite;
        std::cout << "[DB] Connected via SOCI sqlite3: " << path << std::endl;
        return true;
    }

    // 加密开关：SOCI sqlite3 后端不支持 sqlcipher/文件级加密，仅告警
    void setCipherKey(const std::string& key, const SqliteCipher::KeyConfig& = {}) {
        if (!key.empty()) {
            std::cout << "[DB][SOCI][WARN] sqlite 加密在 SOCI 后端下不支持，encrypt_key 已忽略" << std::endl;
        }
    }

    DbBackend backend() const { return backend_; }

    bool isConnected() const {
        if (useSqlite_) return lite_ != nullptr;
        return sql_ != nullptr;
    }
    bool hasSqlite() const { return lite_ != nullptr; }
    bool isUsingSqlite() const { return useSqlite_; }

    bool reconnect() {
        if (!mainConnStr_.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            return connectBackendLocked(backend_, mainBackend_, mainConnStr_);
        }
        return isConnected();
    }
    bool ensureConnection() {
        if (isConnected()) return true;
        return reconnect();
    }

    std::string backendInfo() const {
        if (useSqlite_) return "sqlite(" + sqlitePath_ + ")";
        if (sql_) return "soci-" + mainBackend_;
        return "disconnected";
    }
    size_t pendingCount() const {
        std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(mutex_));
        return pendingSync_.size();
    }

    void activateSqliteFallback() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lite_) {
            useSqlite_ = true;
            std::cout << "[DB][SOCI] SQLite fallback activated" << std::endl;
        }
    }

    // 直接在 SQLite 上执行（建表/迁移用；SOCI sqlite3 session）
    bool execSqliteDirect(const std::string& sql) {
        std::lock_guard<std::mutex> lock(mutex_);
        return execSociLocked(lite_, toSociSql(sql), {});
    }
    bool execSqliteDirect(const std::string& sql,
                          const std::vector<std::string>& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        return execSociLocked(lite_, toSociSql(sql), params);
    }
    QueryResult querySqliteDirect(const std::string& sql,
                                  const std::vector<std::string>& params = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        return querySociLocked(lite_, toSociSql(sql), params);
    }

    void setSlowQueryThreshold(int warnMs, int errMs) {
        warnMs_ = warnMs > 0 ? warnMs : 200;
        errMs_  = errMs  > 0 ? errMs  : 1000;
    }

    // --------------------------------------------------------
    // exec：DML / DDL（无返回行）
    //   主库可用：写主库；DML 同时双写 SQLite
    //   主库不可用：写 SQLite，并将 DML 存入 pendingSync_
    // --------------------------------------------------------
    bool exec(const std::string& sql) {
        auto t0 = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex_);

        bool ret;
        if (!useSqlite_) {
            bool ok = sql_ && execSociLocked(sql_, toSociSql(sql), {});
            if (!ok && !sql_) {
                switchToSqliteLocked();
                if (isDml(sql)) pendingSyncIfRoom({sql, {}});
                ret = lite_ && execSociLocked(lite_, toSociSql(sql), {});
            } else {
                if (ok && isDml(sql) && lite_) execSociLocked(lite_, toSociSql(sql), {});
                ret = ok;
            }
        } else {
            tryRecoverMainLocked();
            if (isDml(sql)) pendingSyncIfRoom({sql, {}});
            ret = lite_ && execSociLocked(lite_, toSociSql(sql), {});
        }
        long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        logSlow("exec", sql, ms);
        DbMetricsHook::notify(ms, ret, true);
        return ret;
    }

    bool execParams(const std::string& sql, const std::vector<std::string>& params) {
        auto t0 = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex_);

        bool ret;
        if (!useSqlite_) {
            bool ok = sql_ && execSociLocked(sql_, toSociSql(sql), params);
            if (!ok && !sql_) {
                switchToSqliteLocked();
                pendingSyncIfRoom({sql, params});
                ret = lite_ && execSociLocked(lite_, toSociSql(sql), params);
            } else {
                if (ok && isDml(sql) && lite_) execSociLocked(lite_, toSociSql(sql), params);
                ret = ok;
            }
        } else {
            tryRecoverMainLocked();
            pendingSyncIfRoom({sql, params});
            ret = lite_ && execSociLocked(lite_, toSociSql(sql), params);
        }
        long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        logSlow("execParams", sql, ms);
        DbMetricsHook::notify(ms, ret, true);
        return ret;
    }

    // --------------------------------------------------------
    // query：SELECT（返回行集）
    // --------------------------------------------------------
    QueryResult query(const std::string& sql) {
        auto t0 = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex_);

        QueryResult ret;
        if (!useSqlite_) {
            ret = sql_ ? querySociLocked(sql_, toSociSql(sql), {}) : QueryResult{};
            if (!ret.ok() && !sql_) {
                switchToSqliteLocked();
                ret = lite_ ? querySociLocked(lite_, toSociSql(sql), {}) : QueryResult{};
            }
        } else {
            tryRecoverMainLocked();
            ret = lite_ ? querySociLocked(lite_, toSociSql(sql), {}) : QueryResult{};
        }
        long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        logSlow("query", sql, ms);
        DbMetricsHook::notify(ms, ret.ok(), false);
        return ret;
    }

    QueryResult queryParams(const std::string& sql, const std::vector<std::string>& params) {
        auto t0 = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex_);

        QueryResult ret;
        if (!useSqlite_) {
            ret = sql_ ? querySociLocked(sql_, toSociSql(sql), params) : QueryResult{};
            if (!ret.ok() && !sql_) {
                switchToSqliteLocked();
                ret = lite_ ? querySociLocked(lite_, toSociSql(sql), params) : QueryResult{};
            }
        } else {
            tryRecoverMainLocked();
            ret = lite_ ? querySociLocked(lite_, toSociSql(sql), params) : QueryResult{};
        }
        long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        logSlow("queryParams", sql, ms);
        DbMetricsHook::notify(ms, ret.ok(), false);
        return ret;
    }

    bool begin()    { return exec("BEGIN"); }
    bool commit()   { return exec("COMMIT"); }
    bool rollback() { return exec("ROLLBACK"); }

private:
    // --------------------------------------------------------
    // 状态
    // --------------------------------------------------------
    soci::session* sql_        = nullptr;   // 主库（postgresql/mysql）
    soci::session* lite_       = nullptr;   // SQLite 双写/回退
    DbBackend       backend_   = DbBackend::kSociPg;
    std::string     mainBackend_;           // "postgresql" / "mysql"
    std::string     mainConnStr_;           // 最近一次主库连接 串（重连用）
    std::string     sqlitePath_ = "ruoyi.db";
    bool            useSqlite_ = false;
    std::mutex      mutex_;
    int             warnMs_ = 200;
    int             errMs_  = 1000;
    std::chrono::steady_clock::time_point mainRetryAt_{};

    struct PendingWrite {
        std::string sql;
        std::vector<std::string> params;
        int retries = 0;
    };
    std::vector<PendingWrite> pendingSync_;
    static constexpr size_t MAX_PENDING = 10000;
    static constexpr int    MAX_REPLAY_RETRIES = 3;
    std::atomic<uint64_t>   syncDropped_{0};
    std::atomic<uint64_t>   syncDead_{0};

    // --------------------------------------------------------
    // SOCI 基础设施（静态链接：直接传 backend_factory 构造 session）
    // --------------------------------------------------------
    static soci::session* openSession(const std::string& backend,
                                      const std::string& connStr) {
        try {
            if (backend == "postgresql") {
#ifdef RUOYI_SOCI_PG
                return new soci::session(soci::postgresql, connStr);
#else
                std::cout << "[DB][SOCI] postgresql backend not compiled in" << std::endl;
                return nullptr;
#endif
            }
            if (backend == "mysql") {
#ifdef RUOYI_SOCI_MYSQL
                return new soci::session(soci::mysql, connStr);
#else
                std::cout << "[DB][SOCI] mysql backend not compiled in" << std::endl;
                return nullptr;
#endif
            }
            if (backend == "sqlite3") {
#ifdef RUOYI_SOCI_SQLITE
                return new soci::session(soci::sqlite3, connStr);
#else
                std::cout << "[DB][SOCI] sqlite3 backend not compiled in" << std::endl;
                return nullptr;
#endif
            }
            std::cout << "[DB][SOCI] unknown backend: " << backend << std::endl;
            return nullptr;
        } catch (const soci::soci_error& e) {
            std::cout << "[DB][SOCI] " << backend << " connect failed: "
                      << e.what() << std::endl;
            return nullptr;
        } catch (const std::exception& e) {
            std::cout << "[DB][SOCI] " << backend << " connect failed: "
                      << e.what() << std::endl;
            return nullptr;
        }
    }

    // mutex_ 内使用；成功后记录重连参数
    bool connectBackendLocked(DbBackend be, const std::string& backend,
                              const std::string& connStr) {
        soci::session* s = openSession(backend, connStr);
        if (!s) return false;
        delete sql_; sql_ = s;
        backend_       = be;
        mainBackend_   = backend;
        mainConnStr_   = connStr;
        useSqlite_     = false;
        mainRetryAt_   = {};
        std::cout << "[DB] Connected via SOCI (" << backend << ")" << std::endl;
        return true;
    }

    bool connectBackend(DbBackend be, const std::string& backend,
                        const std::string& connStr) {
        std::lock_guard<std::mutex> lock(mutex_);
        return connectBackendLocked(be, backend, connStr);
    }

    // $N / ? → :pN / :pK（SOCI 命名参数；SOCI 各后端自行翻译为原生占位符）
    static std::string toSociSql(const std::string& sql) {
        std::string out;
        out.reserve(sql.size() + 8);
        int qSeq = 0;
        for (size_t i = 0; i < sql.size(); ++i) {
            char c = sql[i];
            if (c == '$' && i + 1 < sql.size() && std::isdigit((unsigned char)sql[i+1])) {
                out += ":p";
                while (i + 1 < sql.size() && std::isdigit((unsigned char)sql[i+1]))
                    out += sql[++i];
            } else if (c == '?') {
                out += ":p" + std::to_string(++qSeq);
            } else {
                out += c;
            }
        }
        return out;
    }

    // 构造绑定好参数的 prepare_temp_type（调用方已把 $N/? 转成 :pN）。
    // 注意：use/into 必须在 statement 构造前通过 operator, 累积进 prep，
    // statement_impl 构造时会立即 define_and_bind，事后 exchange 会错位。
    static soci::details::prepare_temp_type bindSql(
            soci::session* s, const std::string& sql,
            const std::vector<std::string>& params) {
        auto prep = s->prepare << sql;
        for (size_t i = 0; i < params.size(); ++i) {
            // params[i] 对应 SQL 中第 i+1 个占位符 :p(i+1)
            prep = (prep, soci::use(params[i], "p" + std::to_string(i + 1)));
        }
        return prep;
    }

    // --------------------------------------------------------
    // SOCI 执行（mutex 已持有）
    // --------------------------------------------------------
    bool execSociLocked(soci::session* s, const std::string& sql,
                        const std::vector<std::string>& params) {
        if (!s) return false;
        try {
            soci::details::prepare_temp_type prep = bindSql(s, sql, params);
            soci::statement st(prep);
            // 必须传 true：sqlite3 backend 在 num=0 时走 load_rowset(0)，
            // 不会执行 sqlite3_step，导致无参数 DDL/DML 静默跳过
            st.execute(true);
            return true;
        } catch (const soci::soci_error& e) {
            std::cout << "[DB][SOCI] exec error: " << e.what()
                      << " SQL: " << sql.substr(0, 200) << std::endl;
            return false;
        } catch (const std::exception& e) {
            std::cout << "[DB][SOCI] exec error: " << e.what() << std::endl;
            return false;
        }
    }

    QueryResult querySociLocked(soci::session* s, const std::string& sql,
                                const std::vector<std::string>& params) {
        QueryResult qr;
        if (!s) return qr;
        try {
            soci::details::prepare_temp_type prep = bindSql(s, sql, params);
            soci::rowset<soci::row> rs(prep);
            qr.valid_ = true;
            for (const soci::row& row : rs) {
                std::vector<std::string> outRow;
                std::vector<bool>        nullRow;
                outRow.reserve(row.size());
                nullRow.reserve(row.size());
                for (size_t c = 0; c < row.size(); ++c) {
                    if (row.get_indicator(c) == soci::i_null) {
                        nullRow.push_back(true);
                        outRow.push_back("");
                    } else {
                        nullRow.push_back(false);
                        outRow.push_back(cellToString(row, c));
                    }
                }
                qr.data_.push_back(std::move(outRow));
                qr.nulls_.push_back(std::move(nullRow));
            }
            qr.cols_ = qr.data_.empty() ? 0 : (int)qr.data_[0].size();
        } catch (const soci::soci_error& e) {
            std::cout << "[DB][SOCI] query error: " << e.what()
                      << " SQL: " << sql.substr(0, 200) << std::endl;
            qr.valid_ = false;
            qr.data_.clear();
            qr.nulls_.clear();
        } catch (const std::exception& e) {
            std::cout << "[DB][SOCI] query error: " << e.what() << std::endl;
            qr.valid_ = false;
        }
        return qr;
    }

    // 任意列值 → 字符串。SOCI row.get<T> 在数值类型间可自动转换，
    // 但与 string/date/blob 不互通，按可能性逐个尝试。
    static std::string cellToString(const soci::row& row, size_t c) {
        try { return row.get<std::string>(c); }        catch (...) {}
        try { return std::to_string(row.get<long long>(c)); }        catch (...) {}
        try { return std::to_string(row.get<unsigned long long>(c)); } catch (...) {}
        try { return std::to_string(row.get<double>(c)); }           catch (...) {}
        try { return std::to_string(row.get<int>(c)); }              catch (...) {}
        try { return std::to_string(row.get<unsigned int>(c)); }     catch (...) {}
        try {
            std::tm t = row.get<std::tm>(c);
            char buf[32];
            if (std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &t)) return buf;
        } catch (...) {}
        try {
            auto b = row.get<std::vector<char>>(c);
            return std::string(b.begin(), b.end());
        } catch (...) {}
        return "";
    }

    // --------------------------------------------------------
    // 慢查询 / 待回写（与其他后端一致）
    // --------------------------------------------------------
    void logSlow(const char* op, const std::string& sql, long ms) const {
        if (ms < warnMs_) return;
        std::string snippet = sql.size() > 200 ? sql.substr(0, 200) + "..." : sql;
        if (ms >= errMs_) {
            std::cout << "[SlowSQL][ERR][" << op << "] " << ms << "ms SQL: " << snippet << std::endl;
        } else {
            std::cout << "[SlowSQL][WARN][" << op << "] " << ms << "ms SQL: " << snippet << std::endl;
        }
        // 异步落库钩子（回调须 O(1)，SlowLogQueue::push 仅入队）
        DbMetricsHook::notifySlow(op, sql, ms);
    }

    static bool isDml(const std::string& sql) {
        size_t i = 0;
        while (i < sql.size() && std::isspace((unsigned char)sql[i])) ++i;
        if (sql.compare(i, 6, "INSERT") == 0 ||
            sql.compare(i, 6, "UPDATE") == 0 ||
            sql.compare(i, 6, "DELETE") == 0 ||
            sql.compare(i, 4, "MERGE") == 0) return true;
        // WITH ... INSERT/UPDATE/DELETE（PG 12+ 数据修改 CTE）
        if (sql.compare(i, 4, "WITH") == 0) {
            std::string u = sql;
            std::transform(u.begin(), u.end(), u.begin(), ::toupper);
            return u.find("INSERT") != std::string::npos ||
                   u.find("UPDATE") != std::string::npos ||
                   u.find("DELETE") != std::string::npos;
        }
        return false;
    }

    // 调用方必须已持有 mutex_
    void pendingSyncIfRoom(PendingWrite pw) {
        if (pendingSync_.size() < MAX_PENDING) {
            pendingSync_.push_back(std::move(pw));
        } else {
            ++syncDropped_;
            std::cout << "[DB][SOCI][Sync] pending queue full, dropped DML" << std::endl;
        }
    }

    // --------------------------------------------------------
    // 故障转移（mutex_ 内）
    // --------------------------------------------------------
    void switchToSqliteLocked() {
        if (useSqlite_) return;
        useSqlite_ = true;
        mainRetryAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        std::cout << "[DB][SOCI] 主库不可用，切换到 SQLite 回退" << std::endl;
    }

    void tryRecoverMainLocked() {
        if (!useSqlite_ || mainConnStr_.empty()) return;
        auto now = std::chrono::steady_clock::now();
        if (now < mainRetryAt_) return;
        mainRetryAt_ = now + std::chrono::seconds(5);
        if (connectBackendLocked(backend_, mainBackend_, mainConnStr_)) {
            useSqlite_ = false;
            std::cout << "[DB][SOCI] 主库恢复，回写 "
                      << pendingSync_.size() << " 条待同步写入..." << std::endl;
            replaySyncLocked();
        }
    }

    void replaySyncLocked() {
        int ok = 0, fail = 0;
        for (auto& pw : pendingSync_) {
            bool r = pw.params.empty()
                ? (sql_ && execSociLocked(sql_, toSociSql(pw.sql), {}))
                : (sql_ && execSociLocked(sql_, toSociSql(pw.sql), pw.params));
            if (r) { ++ok; continue; }
            if (++pw.retries >= MAX_REPLAY_RETRIES) {
                ++syncDead_;
                std::cout << "[DB][SOCI][Sync] 死信丢弃: "
                          << pw.sql.substr(0, 120) << std::endl;
            } else {
                ++fail;
            }
        }
        pendingSync_.erase(
            std::remove_if(pendingSync_.begin(), pendingSync_.end(),
                [](const PendingWrite& p) { return p.retries >= MAX_REPLAY_RETRIES; }),
            pendingSync_.end());
        if (ok || fail)
            std::cout << "[DB][SOCI][Sync] 回写完成 ok=" << ok << " fail=" << fail << std::endl;
    }
};
