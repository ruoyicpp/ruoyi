#pragma once
// =============================================================
// DatabaseServiceMysql.h — MySQL/MariaDB 同步后端
// 当 CMake 选项 RUOYI_DB_MYSQL=ON 时由 DatabaseService.h 分发引入。
// 公开 API（class DatabaseService / QueryResult / Transaction）
// 与 PG / libpq 版本完全一致，所有控制器代码无需改动。
//
// 特性：
//   - 同步调用（mysql_query / mysql_real_escape_string），无异步、无 ORM
//   - 单连接 + 全局互斥锁；BEGIN/COMMIT/ROLLBACK 天然独占事务
//   - SQL 方言：入口统一按 PostgreSQL 语法书写，执行前经 toMysql()
//     转换（$N→?、ON CONFLICT→ON DUPLICATE KEY、去 RETURNING）
//   - 参数全部按字符串内联转义（与现有 vector<string> API 匹配）；
//     "true"/"false"/"t"/"f" 自动转 1/0
//   - SQLite 应急回退与双写逻辑与 PG 版本一致（复用 toSqlite）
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
#include <regex>
#include <mysql.h>
#include <sqlite3.h>
#include "common/SqliteCipher.h"

class DatabaseService {
public:
    // --------------------------------------------------------
    // 通用结果集（与 PG 版本字段完全一致）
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
            // MySQL TINYINT(1) 返回 "1"/"0"；兼容 PG 风格 "t"/"true"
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
        if (mysql_) { mysql_close(mysql_); mysql_ = nullptr; }
        if (lite_)  { sqlite3_close(lite_); lite_ = nullptr; }
    }

    // --------------------------------------------------------
    // 连接
    // --------------------------------------------------------
    // MySQL 主连接（同步）。connStr 版本保留签名但不再使用——
    // MySQL 需要结构化参数，调用方应使用 connectMysql()。
    bool connect(const std::string& /*connStr*/) {
        std::cout << "[DB] MySQL 后端请使用 connectMysql(host,port,db,user,pass)" << std::endl;
        return false;
    }

    bool connectMysql(const std::string& host, unsigned int port,
                      const std::string& dbname, const std::string& user,
                      const std::string& passwd) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (mysql_) {
            std::cout << "[DB] Already connected to MySQL, reusing." << std::endl;
            return true;
        }
        mysql_ = mysql_init(nullptr);
        if (!mysql_) {
            std::cout << "[DB] mysql_init failed" << std::endl;
            return false;
        }
        mysql_options(mysql_, MYSQL_SET_CHARSET_NAME, "utf8mb4");
        mysql_options(mysql_, MYSQL_OPT_RECONNECT, "1");
        // 连接 + 认证超时（秒），避免 MySQL 不可达时卡死启动
        unsigned int ct = 5;
        mysql_options(mysql_, MYSQL_OPT_CONNECT_TIMEOUT, &ct);
        mysql_options(mysql_, MYSQL_OPT_READ_TIMEOUT,    &ct);
        mysql_options(mysql_, MYSQL_OPT_WRITE_TIMEOUT,   &ct);

        if (!mysql_real_connect(mysql_, host.c_str(), user.c_str(), passwd.c_str(),
                                dbname.c_str(), port, nullptr, 0)) {
            std::cout << "[DB] MySQL 连接失败: " << mysql_error(mysql_)
                      << " (" << host << ":" << port << "/" << dbname << ")" << std::endl;
            mysql_close(mysql_); mysql_ = nullptr;
            return false;
        }
        mysql_set_character_set(mysql_, "utf8mb4");
        // 会话时区跟随连接
        mysql_query(mysql_, "SET NAMES utf8mb4");
        mysql_query(mysql_, "SET time_zone = '+08:00'");
        // 保存连接参数供断线重连
        host_ = host; port_ = port; dbname_ = dbname;
        user_ = user; passwd_ = passwd;
        useSqlite_ = false;
        std::cout << "[DB] Connected to MySQL: " << host << ":" << port
                  << "/" << dbname << " (server " << mysql_get_server_info(mysql_) << ")" << std::endl;
        return true;
    }

    bool connectSqlite(const std::string& path = "ruoyi.db") {
        sqlitePath_ = path;
        if (sqlite3_open(path.c_str(), &lite_) != SQLITE_OK) {
            std::cout << "[DB] SQLite 打开失败: " << sqlite3_errmsg(lite_) << std::endl;
            lite_ = nullptr;
            return false;
        }
#ifdef HAVE_SQLCIPHER
        if (!cipherKey_.empty()) {
            if (sqlite3_key(lite_, cipherKey_.data(), (int)cipherKey_.size()) != SQLITE_OK) {
                std::cout << "[DB] sqlite3_key 应用失败: " << sqlite3_errmsg(lite_) << std::endl;
                sqlite3_close(lite_); lite_ = nullptr;
                return false;
            }
            char* zerr = nullptr;
            if (sqlite3_exec(lite_, "SELECT count(*) FROM sqlite_master;",
                             nullptr, nullptr, &zerr) != SQLITE_OK) {
                std::string msg = zerr ? zerr : "key 验证失败";
                if (zerr) sqlite3_free(zerr);
                std::cout << "[DB] SQLite 密钥验证失败: " << msg << std::endl;
                sqlite3_close(lite_); lite_ = nullptr;
                return false;
            }
        }
#endif
        sqlite3_exec(lite_, "PRAGMA journal_mode=WAL;",      nullptr, nullptr, nullptr);
        sqlite3_exec(lite_, "PRAGMA synchronous=NORMAL;",    nullptr, nullptr, nullptr);
        sqlite3_exec(lite_, "PRAGMA foreign_keys=ON;",       nullptr, nullptr, nullptr);
        sqlite3_busy_timeout(lite_, 5000);
        std::cout << "[DB] Connected to SQLite: " << path << std::endl;
        return true;
    }

    void setCipherKey(const std::string& key, const SqliteCipher::KeyConfig& cfg) {
        std::lock_guard<std::mutex> lock(mutex_);
        cipherKey_ = key;
        cipherCfg_ = cfg;
    }

    void setSlowQueryThreshold(int warnMs, int errMs) {
        warnMs_ = warnMs > 0 ? warnMs : 200;
        errMs_  = errMs  > 0 ? errMs  : 1000;
    }

    bool isConnected() const {
        if (useSqlite_) return lite_ != nullptr;
        return mysql_ != nullptr;
    }
    bool hasSqlite() const     { return lite_ != nullptr; }
    bool isUsingSqlite() const { return useSqlite_; }
    bool isMysql() const       { return mysql_ != nullptr && !useSqlite_; }
    MYSQL* raw()               { return mysql_; }

    bool reconnect() {
        // connectMysql 内部自带互斥锁；先置空句柄再重连
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (mysql_) { mysql_close(mysql_); mysql_ = nullptr; }
        }
        return connectMysql(host_, port_, dbname_, user_, passwd_);
    }
    bool ensureConnection() {
        if (isConnected()) return true;
        if (!useSqlite_)   return reconnect();
        return lite_ != nullptr;
    }

    std::string backendInfo() const {
        if (!useSqlite_) {
            return mysql_ ? std::string("mysql(") + host_ + ":" +
                   std::to_string(port_) + "/" + dbname_ + ")" : "mysql";
        }
        return "sqlite(" + sqlitePath_ + ")";
    }
    size_t pendingCount() const {
        std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(mutex_));
        return pendingSync_.size();
    }

    void activateSqliteFallback() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lite_) {
            useSqlite_ = true;
            mysqlRetryAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            std::cout << "[DB] MySQL 启动失败，切换至 SQLite 应急模式" << std::endl;
        }
    }

    bool execSqliteDirect(const std::string& sql) {
        std::lock_guard<std::mutex> lock(mutex_);
        return execSqliteLocked(sql, {});
    }
    QueryResult querySqliteDirect(const std::string& sql, const std::vector<std::string>& params = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        return querySqliteLocked(sql, params);
    }

    // --------------------------------------------------------
    // 写入：MySQL 优先；不可用时切 SQLite + 入待回写队列
    // --------------------------------------------------------
    bool exec(const std::string& sql) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureMysqlOrFallbackLocked();
        if (!useSqlite_) {
            bool ok = execMysqlLocked(toMysql(sql), {});
            if (!ok && !mysql_) {
                switchToSqliteLocked();
                if (isDml(sql)) pendingSyncIfRoom({sql, {}});
                return execSqliteLocked(toSqlite(sql), {});
            }
            if (ok && isDml(sql) && lite_) execSqliteLocked(toSqlite(sql), {});
            return ok;
        } else {
            tryRecoverMysqlLocked();
            if (isDml(sql)) pendingSyncIfRoom({sql, {}});
            return execSqliteLocked(toSqlite(sql), {});
        }
    }

    bool execParams(const std::string& sql, const std::vector<std::string>& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureMysqlOrFallbackLocked();
        if (!useSqlite_) {
            bool ok = execMysqlLocked(toMysql(sql), params);
            if (!ok && !mysql_) {
                switchToSqliteLocked();
                pendingSyncIfRoom({sql, params});
                return execSqliteLocked(toSqlite(sql), params);
            }
            if (ok && isDml(sql) && lite_) execSqliteLocked(toSqlite(sql), params);
            return ok;
        } else {
            tryRecoverMysqlLocked();
            pendingSyncIfRoom({sql, params});
            return execSqliteLocked(toSqlite(sql), params);
        }
    }

    QueryResult query(const std::string& sql) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureMysqlOrFallbackLocked();
        if (!useSqlite_) {
            auto r = queryMysqlLocked(toMysql(sql), {});
            if (!r.ok() && !mysql_) {
                switchToSqliteLocked();
                return querySqliteLocked(toSqlite(sql), {});
            }
            return r;
        }
        tryRecoverMysqlLocked();
        return querySqliteLocked(toSqlite(sql), {});
    }

    QueryResult queryParams(const std::string& sql, const std::vector<std::string>& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureMysqlOrFallbackLocked();
        if (!useSqlite_) {
            auto r = queryMysqlLocked(toMysql(sql), params);
            if (!r.ok() && !mysql_) {
                switchToSqliteLocked();
                return querySqliteLocked(toSqlite(sql), params);
            }
            return r;
        }
        tryRecoverMysqlLocked();
        return querySqliteLocked(toSqlite(sql), params);
    }

    bool begin()    { return exec("BEGIN"); }
    bool commit()   { return exec("COMMIT"); }
    bool rollback() { return exec("ROLLBACK"); }

private:
    MYSQL*      mysql_      = nullptr;
    std::string host_, dbname_, user_, passwd_;
    unsigned int port_      = 3306;
    sqlite3*    lite_       = nullptr;
    std::string sqlitePath_ = "ruoyi.db";
    std::string cipherKey_;
    SqliteCipher::KeyConfig cipherCfg_;
    std::mutex  mutex_;
    bool        useSqlite_  = false;
    int         warnMs_     = 200;
    int         errMs_      = 1000;
    std::chrono::steady_clock::time_point mysqlRetryAt_{};

    struct PendingWrite { std::string sql; std::vector<std::string> params; };
    std::vector<PendingWrite> pendingSync_;
    static constexpr size_t PENDING_MAX = 10000;
    void pendingSyncIfRoom(PendingWrite pw) {
        if (pendingSync_.size() < PENDING_MAX) pendingSync_.push_back(std::move(pw));
        else if ((pendingSync_.size() % 1000) == 0)
            std::cout << "[DB] pendingSync 超过 " << PENDING_MAX << "，丢弃后续" << std::endl;
    }

    // --------------------------------------------------------
    // 内部状态管理
    // --------------------------------------------------------
    void ensureMysqlOrFallbackLocked() {
        if (useSqlite_) return;
        if (mysql_) {
            if (mysql_ping(mysql_) == 0) return;
            std::cout << "[DB] MySQL ping 失败，准备切换 SQLite" << std::endl;
            mysql_close(mysql_); mysql_ = nullptr;
        }
        if (lite_) switchToSqliteLocked();
    }

    void switchToSqliteLocked() {
        if (!lite_) { useSqlite_ = false; return; }
        useSqlite_ = true;
        mysqlRetryAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        std::cout << "[DB] MySQL 不可用，切换至 SQLite 模式" << std::endl;
    }

    void tryRecoverMysqlLocked() {
        auto now = std::chrono::steady_clock::now();
        if (now < mysqlRetryAt_) return;
        mysqlRetryAt_ = now + std::chrono::seconds(5);
        MYSQL* m = mysql_init(nullptr);
        if (!m) return;
        mysql_options(m, MYSQL_SET_CHARSET_NAME, "utf8mb4");
        if (mysql_real_connect(m, host_.c_str(), user_.c_str(), passwd_.c_str(),
                               dbname_.c_str(), port_, nullptr, 0)) {
            mysql_set_character_set(m, "utf8mb4");
            mysql_ = m;
            useSqlite_ = false;
            std::cout << "[DB] MySQL recovered, replaying "
                      << pendingSync_.size() << " pending writes..." << std::endl;
            replaySyncLocked();
        } else {
            mysql_close(m);
        }
    }

    void replaySyncLocked() {
        int ok = 0, fail = 0;
        for (auto& pw : pendingSync_) {
            bool r = pw.params.empty()
                ? execMysqlLocked(toMysql(pw.sql), {})
                : execMysqlLocked(toMysql(pw.sql), pw.params);
            r ? ++ok : ++fail;
        }
        pendingSync_.clear();
        std::cout << "[DB] 离线写入回写完成: 成功=" << ok << " 失败=" << fail << std::endl;
    }

    // --------------------------------------------------------
    // MySQL 执行（mutex 已持有）— 同步、参数转义内联
    // --------------------------------------------------------
    // 连接级错误判定：关闭连接让上层走 SQLite 回退
    bool isConnFatal() const {
        unsigned int e = mysql_errno(const_cast<MYSQL*>(mysql_));
        return e == CR_SERVER_GONE_ERROR || e == CR_SERVER_LOST ||
               e == CR_CONN_HOST_ERROR || e == CR_CONNECTION_ERROR;
    }
    void dropConnOnFatal() {
        if (isConnFatal()) { mysql_close(mysql_); mysql_ = nullptr; }
    }

    // --------------------------------------------------------
    // 参数归一化 + 预处理语句支持
    // --------------------------------------------------------
    // 把 PG 风格参数值归一化为 MySQL 友好形式：
    //   "true"/"t"/"yes" → "1"，"false"/"f"/"no" → "0"
    static std::string normParam(const std::string& p) {
        if (p == "true" || p == "TRUE" || p == "t" || p == "T" || p == "yes") return "1";
        if (p == "false" || p == "FALSE" || p == "f" || p == "F" || p == "no")  return "0";
        return p;
    }

    // prepare + bind 参数（normsOut 由调用方持有，保证 bind 指针在
    // execute 期间有效）。失败返回 nullptr 并打印错误。
    MYSQL_STMT* prepareStmtLocked(const std::string& sql,
                                  const std::vector<std::string>& params,
                                  std::vector<std::string>& normsOut) {
        MYSQL_STMT* stmt = mysql_stmt_init(mysql_);
        if (!stmt) return nullptr;
        if (mysql_stmt_prepare(stmt, sql.c_str(), (unsigned long)sql.size()) != 0) {
            std::cout << "[DB] stmt prepare error: " << mysql_stmt_error(stmt)
                      << " SQL: " << sql.substr(0, 300) << std::endl;
            mysql_stmt_close(stmt);
            return nullptr;
        }
        normsOut.resize(params.size());
        if (!params.empty()) {
            std::vector<MYSQL_BIND> binds(params.size());
            for (size_t i = 0; i < params.size(); ++i) {
                normsOut[i] = normParam(params[i]);
                memset(&binds[i], 0, sizeof(MYSQL_BIND));
                binds[i].buffer_type   = MYSQL_TYPE_STRING;
                binds[i].buffer        = (char*)normsOut[i].data();
                binds[i].buffer_length = (unsigned long)normsOut[i].size();
                // length 指针留空：字符串类型用 buffer_length 即可
            }
            if (mysql_stmt_bind_param(stmt, binds.data()) != 0) {
                std::cout << "[DB] stmt bind error: " << mysql_stmt_error(stmt) << std::endl;
                mysql_stmt_close(stmt);
                return nullptr;
            }
        }
        return stmt;
    }

    bool execMysqlLocked(const std::string& sql, const std::vector<std::string>& params) {
        if (!mysql_) return false;
        auto t0 = std::chrono::steady_clock::now();
        bool ok = false;
        if (params.empty()) {
            // 无参数：直接 mysql_query（快路径）
            ok = (mysql_query(mysql_, sql.c_str()) == 0);
            if (!ok) {
                std::cout << "[DB] exec error: " << mysql_error(mysql_)
                          << " SQL: " << sql.substr(0, 300) << std::endl;
                dropConnOnFatal();
            }
        } else {
            // 有参数：预处理语句，? 真绑定，零转义风险
            std::vector<std::string> norms;
            MYSQL_STMT* stmt = prepareStmtLocked(sql, params, norms);
            if (!stmt) return false;
            ok = (mysql_stmt_execute(stmt) == 0);
            if (!ok) {
                std::cout << "[DB] execParams error: " << mysql_stmt_error(stmt)
                          << " SQL: " << sql.substr(0, 300) << std::endl;
                // stmt 级连接错误 → 关闭主连接
                unsigned int e = mysql_stmt_errno(stmt);
                mysql_stmt_close(stmt);
                if (e == CR_SERVER_GONE_ERROR || e == CR_SERVER_LOST ||
                    e == CR_CONN_HOST_ERROR || e == CR_CONNECTION_ERROR) {
                    mysql_close(mysql_); mysql_ = nullptr;
                }
                return false;
            }
            mysql_stmt_close(stmt);
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (ms > warnMs_)
            std::cout << "[DB][slow] exec " << ms << "ms SQL: "
                      << sql.substr(0, 200) << std::endl;
        return ok;
    }

    // stmt 结果集抓取：按列 metadata 分配缓冲，逐行 fetch_column
    QueryResult fetchStmtResult(MYSQL_STMT* stmt) {
        QueryResult qr;
        qr.valid_ = true;
        MYSQL_RES* meta = mysql_stmt_result_metadata(stmt);
        if (!meta) { qr.valid_ = false; return qr; }
        int nc = (int)mysql_num_fields(meta);
        qr.cols_ = nc;
        std::vector<MYSQL_FIELD*> fields(nc);
        for (int c = 0; c < nc; ++c) fields[c] = mysql_fetch_field_direct(meta, c);

        // 每列缓冲：取字段声明长度，封顶 16MB（LONGTEXT 边界值截断可接受）
        const size_t CAP = 16u * 1024u * 1024u;
        std::vector<std::vector<char>> bufs(nc);
        auto isNullBuf = std::make_unique<bool[]>(nc);
        bool* isNull = isNullBuf.get();   // vector<bool> 是位集不能取地址
        std::vector<unsigned long> outLen(nc, 0);
        for (int c = 0; c < nc; ++c) {
            size_t need = fields[c] ? (size_t)fields[c]->length + 1 : 4096;
            if (need > CAP) need = CAP;
            bufs[c].assign(need, 0);
        }
        std::vector<MYSQL_BIND> rb(nc);
        for (int c = 0; c < nc; ++c) {
            memset(&rb[c], 0, sizeof(MYSQL_BIND));
            rb[c].buffer_type   = MYSQL_TYPE_STRING;
            rb[c].buffer        = bufs[c].data();
            rb[c].buffer_length = (unsigned long)bufs[c].size();
            rb[c].is_null       = &isNull[c];
            rb[c].length        = &outLen[c];
        }
        if (mysql_stmt_bind_result(stmt, rb.data()) != 0) {
            mysql_free_result(meta);
            qr.valid_ = false;
            return qr;
        }
        while (mysql_stmt_fetch(stmt) == 0) {
            std::vector<std::string> outRow;
            std::vector<bool>        nullRow;
            outRow.reserve(nc); nullRow.reserve(nc);
            for (int c = 0; c < nc; ++c) {
                if (isNull[c]) { nullRow.push_back(true);  outRow.push_back(""); }
                else           { nullRow.push_back(false); outRow.emplace_back(bufs[c].data(), outLen[c]); }
            }
            qr.data_.push_back(std::move(outRow));
            qr.nulls_.push_back(std::move(nullRow));
        }
        mysql_free_result(meta);
        return qr;
    }

    QueryResult queryMysqlLocked(const std::string& sql,
                                 const std::vector<std::string>& params) {
        QueryResult qr;
        if (!mysql_) return qr;
        auto t0 = std::chrono::steady_clock::now();
        if (!params.empty()) {
            // 有参数：预处理语句
            std::vector<std::string> norms;
            MYSQL_STMT* stmt = prepareStmtLocked(sql, params, norms);
            if (!stmt) return qr;
            if (mysql_stmt_execute(stmt) != 0) {
                std::cout << "[DB] queryParams error: " << mysql_stmt_error(stmt)
                          << " SQL: " << sql.substr(0, 300) << std::endl;
                unsigned int e = mysql_stmt_errno(stmt);
                mysql_stmt_close(stmt);
                if (e == CR_SERVER_GONE_ERROR || e == CR_SERVER_LOST ||
                    e == CR_CONN_HOST_ERROR || e == CR_CONNECTION_ERROR) {
                    mysql_close(mysql_); mysql_ = nullptr;
                }
                return qr;
            }
            mysql_stmt_store_result(stmt);
            qr = fetchStmtResult(stmt);
            mysql_stmt_close(stmt);
        } else {
            // 无参数：mysql_query 快路径
            if (mysql_query(mysql_, sql.c_str()) != 0) {
                std::cout << "[DB] query error: " << mysql_error(mysql_)
                          << " SQL: " << sql.substr(0, 300) << std::endl;
                dropConnOnFatal();
                return qr;
            }
            MYSQL_RES* res = mysql_store_result(mysql_);
            if (!res) {
                if (mysql_field_count(mysql_) == 0) { qr.valid_ = true; return qr; }
                std::cout << "[DB] store_result error: " << mysql_error(mysql_) << std::endl;
                return qr;
            }
            qr.valid_ = true;
            int nc = (int)mysql_num_fields(res);
            qr.cols_  = nc;
            MYSQL_ROW row;
            unsigned long* lens = nullptr;
            while ((row = mysql_fetch_row(res)) != nullptr) {
                lens = mysql_fetch_lengths(res);
                std::vector<std::string> outRow;
                std::vector<bool>        nullRow;
                outRow.reserve(nc); nullRow.reserve(nc);
                for (int c = 0; c < nc; ++c) {
                    if (!row[c]) {
                        nullRow.push_back(true);
                        outRow.push_back("");
                    } else {
                        nullRow.push_back(false);
                        outRow.emplace_back(row[c], lens ? (size_t)lens[c] : strlen(row[c]));
                    }
                }
                qr.data_.push_back(std::move(outRow));
                qr.nulls_.push_back(std::move(nullRow));
            }
            mysql_free_result(res);
            while (mysql_next_result(mysql_) == 0) {
                MYSQL_RES* r2 = mysql_store_result(mysql_);
                if (r2) mysql_free_result(r2);
            }
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (ms > warnMs_)
            std::cout << "[DB][slow] query " << ms << "ms rows="
                      << (long long)qr.rows() << std::endl;
        return qr;
    }

    // --------------------------------------------------------
    // SQLite 执行（mutex 已持有）— 与 PG 版本相同实现
    // --------------------------------------------------------
    bool execSqliteLocked(const std::string& sql, const std::vector<std::string>& params) {
        if (!lite_) return false;
        sqlite3_stmt* stmt = nullptr;
        int prc = sqlite3_prepare_v2(lite_, sql.c_str(), -1, &stmt, nullptr);
        if (prc != SQLITE_OK) {
            closeSqliteOnFatal(prc, "prepare");
            return false;
        }
        for (int i = 0; i < (int)params.size(); ++i)
            sqlite3_bind_text(stmt, i+1, params[i].c_str(), -1, SQLITE_TRANSIENT);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc == SQLITE_DONE || rc == SQLITE_ROW) return true;
        closeSqliteOnFatal(rc, "exec");
        if (lite_)
            std::cout << "[DB][SQLite] exec error: " << sqlite3_errmsg(lite_) << std::endl;
        return false;
    }

    QueryResult querySqliteLocked(const std::string& sql, const std::vector<std::string>& params) {
        QueryResult qr;
        if (!lite_) return qr;
        sqlite3_stmt* stmt = nullptr;
        int prc = sqlite3_prepare_v2(lite_, sql.c_str(), -1, &stmt, nullptr);
        if (prc != SQLITE_OK) {
            closeSqliteOnFatal(prc, "query-prepare");
            return qr;
        }
        for (int i = 0; i < (int)params.size(); ++i)
            sqlite3_bind_text(stmt, i+1, params[i].c_str(), -1, SQLITE_TRANSIENT);
        qr.valid_ = true;
        int nc = sqlite3_column_count(stmt);
        qr.cols_ = nc;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            std::vector<std::string> row;
            std::vector<bool>        nrow;
            for (int c = 0; c < nc; ++c) {
                bool isNull = (sqlite3_column_type(stmt, c) == SQLITE_NULL);
                nrow.push_back(isNull);
                const char* v = isNull ? nullptr : (const char*)sqlite3_column_text(stmt, c);
                row.push_back(v ? v : "");
            }
            qr.data_.push_back(std::move(row));
            qr.nulls_.push_back(std::move(nrow));
        }
        sqlite3_finalize(stmt);
        return qr;
    }

    void closeSqliteOnFatal(int rc, const char* ctx) {
        int base = rc & 0xFF;
        if (base == SQLITE_IOERR || base == SQLITE_CORRUPT || base == SQLITE_NOTADB) {
            std::cout << "[DB][SQLite] Fatal error (" << ctx << "): "
                      << sqlite3_errmsg(lite_) << " — SQLite disabled until restart" << std::endl;
            sqlite3_close(lite_);
            lite_ = nullptr;
        }
    }

    // --------------------------------------------------------
    // SQL 方言：PG → MySQL
    //   $N → ? ；ON CONFLICT → ON DUPLICATE KEY / INSERT IGNORE；
    //   去 RETURNING（MySQL8.0 无此语法；LAST_INSERT_ID() 由业务侧处理）
    // --------------------------------------------------------
    static std::string toMysql(const std::string& sql) {
        std::string result = sql;

        // 1) $N → ?（跳过字符串字面量）
        {
            std::string out; out.reserve(result.size());
            bool inStr = false, inDq = false;
            for (size_t i = 0; i < result.size(); ++i) {
                char c = result[i];
                if (inStr) {
                    out += c;
                    if (c == '\\' && i + 1 < result.size()) { out += result[++i]; continue; }
                    if (c == '\'') inStr = false;
                    continue;
                }
                if (inDq) {
                    out += c;
                    if (c == '\\' && i + 1 < result.size()) { out += result[++i]; continue; }
                    if (c == '"') inDq = false;
                    continue;
                }
                if (c == '\'') { inStr = true; out += c; continue; }
                if (c == '"')  { inDq  = true; out += c; continue; }
                if (c == '$' && i + 1 < result.size() &&
                    std::isdigit((unsigned char)result[i+1])) {
                    out += '?';
                    ++i;
                    while (i + 1 < result.size() &&
                           std::isdigit((unsigned char)result[i+1])) ++i;
                    continue;
                }
                out += c;
            }
            result.swap(out);
        }

        // 2) ON CONFLICT (cols) DO NOTHING → 整体移除 + INSERT→INSERT IGNORE
        {
            std::regex doNothing(
                R"(\s+ON\s+CONFLICT\s*\([^)]*\)\s+DO\s+NOTHING)",
                std::regex::icase);
            if (std::regex_search(result, doNothing)) {
                result = std::regex_replace(result, doNothing, "");
                // 仅当语句以 INSERT 开头时改写为 INSERT IGNORE
                std::string head;
                size_t p = result.find_first_not_of(" \t\r\n");
                if (p != std::string::npos) head = result.substr(p, 6);
                std::string hl = head;
                std::transform(hl.begin(), hl.end(), hl.begin(), ::tolower);
                if (hl == "insert") {
                    result.replace(p, 6, "INSERT IGNORE");
                }
            }
        }

        // 3) ON CONFLICT (cols) DO UPDATE SET a = EXCLUDED.a
        //    → ON DUPLICATE KEY UPDATE a = VALUES(a)
        {
            std::regex conflictPattern(
                R"(ON\s+CONFLICT\s*\([^)]*\)\s+DO\s+UPDATE\s+SET)",
                std::regex::icase);
            result = std::regex_replace(result, conflictPattern,
                                        "ON DUPLICATE KEY UPDATE");
            std::regex excludedPattern(R"(EXCLUDED\.(\w+))", std::regex::icase);
            result = std::regex_replace(result, excludedPattern, "VALUES($1)");
        }

        // 4) 去 RETURNING 子句（到语句结尾或分号）
        {
            std::regex returningPattern(R"(\s+RETURNING\s+[^;]*;?)",
                                        std::regex::icase);
            result = std::regex_replace(result, returningPattern, ";");
            result = std::regex_replace(result, std::regex(R"(;+)"), ";");
        }

        return result;
    }

    // --------------------------------------------------------
    // SQLite 方言转换（与 PG 版本相同：NOW()→CURRENT_TIMESTAMP，$N→?）
    // --------------------------------------------------------
    static bool isDml(const std::string& sql) {
        std::string s; s.reserve(sql.size());
        for (char c : sql) s += (char)std::tolower((unsigned char)c);
        size_t i = 0; while (i < s.size() && std::isspace((unsigned char)s[i])) ++i;
        return s.compare(i, 6, "insert") == 0 ||
               s.compare(i, 6, "update") == 0 ||
               s.compare(i, 6, "delete") == 0;
    }

    static std::string toSqlite(const std::string& sql) {
        std::string out; out.reserve(sql.size());
        for (size_t i = 0; i < sql.size(); ) {
            if (sql[i] == '$' && i + 1 < sql.size() && std::isdigit((unsigned char)sql[i+1])) {
                out += '?';
                ++i;
                while (i < sql.size() && std::isdigit((unsigned char)sql[i])) ++i;
            } else if ((sql[i] == 'N' || sql[i] == 'n') && i + 4 < sql.size()
                       && (sql.compare(i, 5, "NOW()") == 0 || sql.compare(i, 5, "now()") == 0)) {
                out += "CURRENT_TIMESTAMP";
                i += 5;
            } else {
                out += sql[i++];
            }
        }
        return out;
    }
};
