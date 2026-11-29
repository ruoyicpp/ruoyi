#include "native_driver.h"
#ifndef NATIVE_DEADLINE_TEST_ONLY
#include "../common/json.h"
#endif

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>
#include <utility>
#include <chrono>
#include <cerrno>
#include <poll.h>

namespace plugindb {
namespace detail {
using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
// One absolute deadline, including EINTR and spurious/partial readiness.
// HUP/ERR is readiness: libpq must consume any final buffered response/error.
bool waitSocket(int fd, short events, Deadline deadline) {
    if (fd < 0) return false;
    for (;;) {
        const auto remaining = deadline - Clock::now();
        if (remaining <= Clock::duration::zero()) return false;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(remaining);
        if (ms < remaining) ++ms; // Round up; never turn a sub-ms wait into a spin.
        const int timeout = static_cast<int>(std::min<long long>(INT_MAX, ms.count()));
        pollfd p{fd, events, 0};
        const int rc = ::poll(&p, 1, timeout);
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0 || (p.revents & POLLNVAL)) return false;
        if (Clock::now() >= deadline) return false;
        if (p.revents & (events | POLLERR | POLLHUP)) return true;
    }
}
} // namespace detail
} // namespace plugindb

#ifndef NATIVE_DEADLINE_TEST_ONLY
#ifdef HAVE_LIBPQ
#include <libpq-fe.h>
#endif
#ifdef HAVE_MARIADB
#include <mysql.h>
#endif
#ifdef HAVE_LIBMONGOC
#include <mongoc/mongoc.h>
#endif
#endif // NATIVE_DEADLINE_TEST_ONLY

#ifndef NATIVE_DEADLINE_TEST_ONLY
namespace plugindb {
namespace {
using J = ryjson::Value;
constexpr std::size_t kRows = 1000;
constexpr std::size_t kCellBytes = 1024 * 1024;
constexpr std::size_t kOutputBytes = 16 * 1024 * 1024;

Result fail(const char* message, int code = 5201) {
    Result r; r.error = message; r.code = code; return r;
}
Result success(J value = J::makeObject()) {
    Result r; r.ok = true; r.code = 0; r.json = ryjson::dump(value); return r;
}
Result affected(std::uint64_t count) {
    J v = J::makeObject(); v.set("affected", J::makeNumber(static_cast<double>(count)));
    return success(std::move(v));
}
J rowSet() {
    J v = J::makeObject(); v.set("cols", J::makeArray());
    v.set("rows", J::makeArray()); v.set("truncated", J::makeBool(false)); return v;
}
bool noNul(const std::string& s) { return s.find('\0') == std::string::npos; }
bool validConfig(const ConnectionConfig& c) {
    return !c.host.empty() && !c.database.empty() && !c.user.empty() &&
        c.port > 0 && c.port <= 65535 && c.timeout_ms > 0 &&
        noNul(c.host) && noNul(c.database) && noNul(c.user) && noNul(c.password) &&
        noNul(c.tls_ca_file) && noNul(c.tls_cert_file) && noNul(c.tls_key_file);
}
bool validTls(const ConnectionConfig& c, std::string& error) {
    if (!c.tls_required) {
        if (!c.tls_ca_file.empty() || !c.tls_cert_file.empty() || !c.tls_key_file.empty()) {
            error = "TLS files require tls_required=true"; return false;
        }
        return true;
    }
    if (c.tls_ca_file.empty()) {
        error = "TLS required: explicit tls_ca_file is required (including local endpoints)"; return false;
    }
    if (c.backend == PostgreSQL &&
        (c.host.find('/') != std::string::npos || c.host.find('@') != std::string::npos)) {
        error = "TLS required: PostgreSQL Unix sockets are not supported"; return false;
    }
    if (c.backend == MongoDB) {
        if (!c.tls_key_file.empty() &&
            (c.tls_cert_file.empty() || c.tls_key_file != c.tls_cert_file)) {
            error = "MongoDB TLS requires a combined certificate/private-key PEM in tls_cert_file; separate key files are unsupported";
            return false;
        }
    } else if (c.tls_cert_file.empty() != c.tls_key_file.empty()) {
        error = "TLS client certificate and key must both be configured"; return false;
    }
    return true;
}
// Deliberately conservative transport classification, NOT an authorization guard.
// Reject comments/CTEs before the first keyword rather than risk accepting a
// transaction-control statement through execute. Full SQL policy stays upstream.
bool sqlRequest(const Request& r) {
    if ((r.op != "query" && r.op != "execute") || r.statement.empty() ||
        r.statement.size() > 65536 || !noNul(r.statement) || r.params.size() > 65535)
        return false;
    std::size_t p = 0;
    while (p < r.statement.size() && std::isspace(static_cast<unsigned char>(r.statement[p]))) ++p;
    std::string word;
    while (p < r.statement.size() && std::isalpha(static_cast<unsigned char>(r.statement[p])))
        word += static_cast<char>(std::tolower(static_cast<unsigned char>(r.statement[p++])));
    if (r.op == "query" ? word != "select" :
        (word != "insert" && word != "update" && word != "delete")) return false;
    for (const auto& s : r.params) if (!noNul(s) || s.size() > kCellBytes) return false;
    return true;
}
bool transactionRequest(const Request& r) {
    return (r.op == "begin" || r.op == "commit" || r.op == "rollback") &&
        r.statement.empty() && r.params.empty();
}

#ifdef HAVE_LIBPQ
using PgResult = std::unique_ptr<PGresult, decltype(&PQclear)>;
using detail::Clock;
using detail::Deadline;
// All PGconn instances below are nonblocking. PQgetResult is only legal here
// after PQisBusy == 0; nonblocking mode alone does NOT make PQgetResult safe.
class PgExchange {
    PGconn* db_;
    Deadline deadline_;
public:
    bool failed = false;
    bool sent = false;
    PgExchange(PGconn* db, Deadline deadline) : db_(db), deadline_(deadline) {}
    bool alive() {
        if (Clock::now() >= deadline_) failed = true;
        return !failed;
    }
    bool start(const char* sql, int n = 0, const char* const* args = nullptr, bool single = false) {
        if (!alive()) return false;
        // Even a failed send may have written a partial message. Never retry it.
        sent = true;
        if (!PQsendQueryParams(db_, sql, n, nullptr, args, nullptr, nullptr, 0) ||
            (single && !PQsetSingleRowMode(db_))) { failed = true; return false; }
        for (;;) {
            if (!alive()) return false;
            const int flush = PQflush(db_);
            if (flush == 0) return true;
            if (flush < 0 || !detail::waitSocket(PQsocket(db_), POLLIN | POLLOUT, deadline_) ||
                !PQconsumeInput(db_)) { failed = true; return false; }
        }
    }
    PGresult* next() {
        if (!alive()) return nullptr;
        while (PQisBusy(db_)) {
            if (!detail::waitSocket(PQsocket(db_), POLLIN, deadline_) || !PQconsumeInput(db_) || !alive()) {
                failed = true; return nullptr;
            }
        }
        PGresult* result = PQgetResult(db_);
        if (PQstatus(db_) != CONNECTION_OK) failed = true;
        return result;
    }
};
// Initialization queries also drain through the terminal null under the SAME
// connect deadline. Retain exactly one result, never an unbounded result vector.
PgResult pgOne(PGconn* db, Deadline deadline, const char* sql,
               int n = 0, const char* const* args = nullptr) {
    PgExchange io(db, deadline);
    PgResult result(nullptr, PQclear);
    if (!io.start(sql, n, args)) return result;
    result.reset(io.next());
    PgResult extra(io.next(), PQclear);
    if (io.failed || extra) result.reset();
    return result;
}
class PgConnection final : public NativeConnection {
    PGconn* db_;
    int timeout_;
    Deadline deadline_;
    bool explicit_ = false;
    bool broken_ = false;
    bool uncertain_ = false;
    bool sent_ = false;
    void discard(bool uncertain) {
        uncertain_ = uncertain_ || uncertain;
        broken_ = true; explicit_ = false;
        if (db_) PQfinish(db_);
        db_ = nullptr;
    }
    Result failure(const char* message) {
        Result r = fail(message); r.uncertain = uncertain_; return r;
    }
    bool command(const char* sql) {
        if (broken_) return false;
        PgExchange io(db_, deadline_);
        PgResult v(nullptr, PQclear), extra(nullptr, PQclear);
        if (io.start(sql)) {
            v.reset(io.next()); extra.reset(io.next());
        }
        sent_ = sent_ || io.sent;
        if (io.failed || extra || !v || PQresultStatus(v.get()) != PGRES_COMMAND_OK) {
            discard(sent_); return false;
        }
        return true;
    }
    bool rollback() {
        explicit_ = false;
        return command("ROLLBACK");
    }
public:
    PgConnection(PGconn* db, int timeout) : db_(db), timeout_(timeout) {}
    ~PgConnection() override { if (db_) PQfinish(db_); }
    Result execute(const Request& r) override {
        if (broken_ || !db_ || PQstatus(db_) != CONNECTION_OK) return failure("Database connection unavailable");
        deadline_ = Clock::now() + std::chrono::milliseconds(timeout_);
        sent_ = false;
        if (transactionRequest(r)) {
            if (r.op == "begin") {
                if (explicit_ || PQtransactionStatus(db_) != PQTRANS_IDLE)
                    return failure("Transaction already active");
                if (!command("BEGIN")) return failure("Transaction begin failed");
                explicit_ = true; return success();
            }
            if (!explicit_) return failure("No active transaction");
            if (r.op == "rollback") return rollback() ? success() : failure("Transaction rollback failed");
            if (PQtransactionStatus(db_) != PQTRANS_INTRANS) {
                rollback(); return failure("Transaction cannot be committed");
            }
            if (!command("COMMIT")) { rollback(); return failure("Transaction commit failed"); }
            explicit_ = false; return success();
        }
        if (!sqlRequest(r)) return fail("Invalid database request", 5102);
        const bool own = !explicit_;
        // Read-only automatic queries cannot disguise writes in SELECT functions.
        if (own && !command(r.op == "query" ? "BEGIN READ ONLY" : "BEGIN"))
            return failure("Transaction begin failed");
        std::vector<const char*> values;
        for (const auto& s : r.params) values.push_back(s.c_str());
        PgExchange io(db_, deadline_);
        if (!io.start(r.statement.c_str(), static_cast<int>(values.size()), values.data(), true)) {
            discard(sent_ || io.sent); return failure("Database operation failed or deadline exceeded");
        }
        sent_ = true;
        // Single-row mode bounds client result buffering; all results are drained
        // to preserve an explicit transaction and protocol synchronization.
        J out = rowSet();
        std::size_t rows = 0, bytes = 0;
        bool bad = false, tooLarge = false, completed = false;
        std::uint64_t count = 0;
        while (PGresult* raw = io.next()) {
            PgResult v(raw, PQclear);
            const auto status = PQresultStatus(raw);
            if (status == PGRES_SINGLE_TUPLE || status == PGRES_TUPLES_OK) {
                if (r.op == "query") {
                    if (PQnfields(raw) > 1024) tooLarge = true;
                    if (out.find("cols")->arr.empty() && !tooLarge) {
                        for (int col = 0; col < PQnfields(raw); ++col) {
                            const char* name = PQfname(raw, col);
                            const std::size_t len = name ? std::strlen(name) : 0;
                            if (len > kCellBytes || bytes + len > kOutputBytes) { tooLarge = true; break; }
                            bytes += len;
                            out.find("cols")->arr.push_back(J::makeString(name ? name : ""));
                        }
                    }
                    for (int row = 0; row < PQntuples(raw); ++row) {
                        if (rows < kRows && !tooLarge) {
                            J item = J::makeArray();
                            for (int col = 0; col < PQnfields(raw); ++col) {
                                if (PQgetisnull(raw, row, col)) item.arr.emplace_back();
                                else {
                                    const int len = PQgetlength(raw, row, col);
                                    if (len < 0 || static_cast<std::size_t>(len) > kCellBytes ||
                                        bytes + static_cast<std::size_t>(len) > kOutputBytes) {
                                        tooLarge = true; break;
                                    }
                                    bytes += static_cast<std::size_t>(len);
                                    item.arr.push_back(J::makeString(std::string(PQgetvalue(raw, row, col), len)));
                                }
                            }
                            if (!tooLarge) out.find("rows")->arr.push_back(std::move(item));
                        }
                        if (rows <= kRows) ++rows; // Saturate at 1001.
                    }
                }
                if (status == PGRES_TUPLES_OK) completed = true;
            } else if (status == PGRES_COMMAND_OK) {
                if (r.op == "query") bad = true;
                completed = true;
            } else bad = true;
            if (status == PGRES_COMMAND_OK || status == PGRES_TUPLES_OK) {
                const char* n = PQcmdTuples(raw);
                if (r.op == "execute") {
                    if (!n || !*n) bad = true;
                    else {
                        count = 0;
                        for (; *n; ++n) {
                            if (*n < '0' || *n > '9') { bad = true; break; }
                            count = std::min<std::uint64_t>(101, count * 10 + (*n - '0'));
                        }
                    }
                }
            }
            // COPY is forbidden by classification. In the unlikely event that
            // the server enters COPY anyway, close rather than reuse the session.
            if (status == PGRES_COPY_IN || status == PGRES_COPY_OUT || status == PGRES_COPY_BOTH) {
                discard(true);
                return failure("Unsupported database response");
            }
        }
        if (io.failed) {
            discard(true); return failure("Database operation failed or deadline exceeded");
        }
        if (bad || !completed || tooLarge || (r.op == "execute" && count > 100)) {
            rollback();
            discard(true);
            return failure(tooLarge ? "Database result too large" :
                (count > 100 ? "Affected row limit exceeded; connection discarded" : "Database operation failed"));
        }
        if (own && !command("COMMIT")) { rollback(); return failure("Transaction commit failed"); }
        if (r.op == "execute") return affected(count);
        out.set("truncated", J::makeBool(rows > kRows));
        return success(std::move(out));
    }
};
std::unique_ptr<NativeConnection> connectPg(const ConnectionConfig& c, std::string& error) {
    const Deadline deadline = Clock::now() + std::chrono::milliseconds(c.timeout_ms);
    const auto port = std::to_string(c.port);
    const auto seconds = std::to_string(std::max(2LL, (static_cast<long long>(c.timeout_ms) + 999) / 1000));
    // options is supplied separately, not concatenated with credentials.
    const auto options = "-c statement_timeout=" + std::to_string(c.timeout_ms) +
        " -c lock_timeout=" + std::to_string(c.timeout_ms) +
        " -c idle_in_transaction_session_timeout=" + std::to_string(c.timeout_ms);
    const char* keys[] = {"host", "port", "dbname", "user", "password", "connect_timeout", "options", "client_encoding",
        "sslmode", "sslrootcert", "sslcert", "sslkey", nullptr};
    const char* vals[] = {c.host.c_str(), port.c_str(), c.database.c_str(), c.user.c_str(),
        c.password.c_str(), seconds.c_str(), options.c_str(), "UTF8",
        c.tls_required ? "verify-full" : "disable", c.tls_ca_file.c_str(),
        c.tls_cert_file.c_str(), c.tls_key_file.c_str(), nullptr};
    // Never expand dbname as conninfo. libpq DNS resolution in connectStart /
    // connectPoll may still be synchronous; this deadline bounds socket waits,
    // not resolver/library CPU or filesystem work (see limitation in report).
    PGconn* db = PQconnectStartParams(keys, vals, 0);
    bool connected = false;
    while (db && Clock::now() < deadline) {
        const auto state = PQconnectPoll(db);
        if (state == PGRES_POLLING_OK) { connected = true; break; }
        if (state == PGRES_POLLING_FAILED) break;
        if (state == PGRES_POLLING_ACTIVE) continue;
        if (!detail::waitSocket(PQsocket(db),
                state == PGRES_POLLING_READING ? POLLIN : POLLOUT, deadline)) break;
    }
    if (!db || !connected || Clock::now() >= deadline || PQstatus(db) != CONNECTION_OK ||
        PQsetnonblocking(db, 1) != 0 || (c.tls_required && !PQsslInUse(db))) {
        if (db) PQfinish(db); error = "Database connection failed"; return nullptr;
    }
    PgResult role = pgOne(db, deadline,
        "SELECT rolsuper, rolbypassrls FROM pg_catalog.pg_roles WHERE rolname = current_user",
        0, nullptr);
    if (!role || PQresultStatus(role.get()) != PGRES_TUPLES_OK || PQntuples(role.get()) != 1 ||
        PQgetisnull(role.get(), 0, 0) || PQgetisnull(role.get(), 0, 1) ||
        std::strcmp(PQgetvalue(role.get(), 0, 0), "f") || std::strcmp(PQgetvalue(role.get(), 0, 1), "f")) {
        PQfinish(db); error = "Database role is not permitted"; return nullptr;
    }
    if (!c.plugin_id.empty()) {
        bool valid = c.plugin_id.size() >= 2 && c.plugin_id.size() <= 32;
        for (char ch : c.plugin_id)
            if (!(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9') && ch != '_' && ch != '-') valid = false;
        if (!valid || c.user != "plugin_" + c.plugin_id) {
            PQfinish(db); error = "Plugin database identity rejected"; return nullptr;
        }
        PgResult privilege = pgOne(db, deadline,
            "SELECT rolcanlogin AND NOT (rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls) "
            "AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_auth_members m WHERE m.member=r.oid) "
            "FROM pg_catalog.pg_roles r WHERE rolname=session_user",
            0, nullptr);
        if (!privilege || PQresultStatus(privilege.get()) != PGRES_TUPLES_OK || PQntuples(privilege.get()) != 1 ||
            std::strcmp(PQgetvalue(privilege.get(),0,0), "t") != 0) {
            PQfinish(db); error = "Plugin database privilege check failed"; return nullptr;
        }
        const std::string schema = "plugin_" + c.plugin_id;
        const std::string search = "\"" + schema + "\",pg_catalog";
        const char* args[] = {c.plugin_id.c_str(), search.c_str()};
        PgResult bound = pgOne(db, deadline,
            "SELECT pg_catalog.set_config('app.plugin_id',$1,false), pg_catalog.set_config('search_path',$2,false)",
            2, args);
        if (!bound || PQresultStatus(bound.get()) != PGRES_TUPLES_OK) {
            PQfinish(db); error = "Plugin database session binding failed"; return nullptr;
        }
        PgResult identity = pgOne(db, deadline,
            "SELECT current_database(),session_user,current_user,current_setting('app.plugin_id'),current_schema()",
            0, nullptr);
        const bool correct = bound && PQresultStatus(bound.get()) == PGRES_TUPLES_OK &&
            identity && PQresultStatus(identity.get()) == PGRES_TUPLES_OK && PQntuples(identity.get()) == 1 &&
            c.database == PQgetvalue(identity.get(),0,0) && c.user == PQgetvalue(identity.get(),0,1) &&
            c.user == PQgetvalue(identity.get(),0,2) && c.plugin_id == PQgetvalue(identity.get(),0,3) &&
            schema == PQgetvalue(identity.get(),0,4);
        if (!correct) { PQfinish(db); error = "Plugin database session binding failed"; return nullptr; }
    }
    return std::make_unique<PgConnection>(db, c.timeout_ms);
}
#endif

#ifdef HAVE_MARIADB
using Stmt = std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)>;
using MysqlResult = std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)>;
class MyConnection final : public NativeConnection {
    MYSQL* db_;
    bool explicit_ = false;
    bool broken_ = false;
    bool command(const char* sql) {
        return mysql_real_query(db_, sql, static_cast<unsigned long>(std::strlen(sql))) == 0;
    }
    bool rollback() {
        explicit_ = false;
        if (!command("ROLLBACK")) { broken_ = true; return false; }
        return true;
    }
    // Fail closed for nontransactional tables. The credential must additionally
    // deny cross-database access/DDL; triggers must only touch transactional data.
    bool transactionalTables() {
        if (!command("SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = DATABASE() AND table_type = 'BASE TABLE' AND (engine IS NULL OR engine <> 'InnoDB')")) return false;
        MysqlResult res(mysql_store_result(db_), mysql_free_result);
        if (!res) return false;
        MYSQL_ROW row = mysql_fetch_row(res.get());
        return row && row[0] && std::strcmp(row[0], "0") == 0;
    }
public:
    explicit MyConnection(MYSQL* db) : db_(db) {}
    ~MyConnection() override { mysql_close(db_); }
    Result execute(const Request& r) override {
        if (broken_) return fail("Database connection unavailable");
        if (transactionRequest(r)) {
            if (r.op == "begin") {
                if (explicit_) return fail("Transaction already active");
                if (!command("START TRANSACTION")) return fail("Transaction begin failed");
                explicit_ = true; return success();
            }
            if (!explicit_) return fail("No active transaction");
            if (r.op == "rollback") return rollback() ? success() : fail("Transaction rollback failed");
            if (!command("COMMIT")) { rollback(); return fail("Transaction commit failed"); }
            explicit_ = false; return success();
        }
        if (!sqlRequest(r)) return fail("Invalid database request", 5102);
        if (r.op == "execute" && !transactionalTables()) {
            if (explicit_) rollback();
            return fail("Transactional database tables are required");
        }
        const bool own = !explicit_;
        if (own && !command(r.op == "query" ? "START TRANSACTION READ ONLY" : "START TRANSACTION"))
            return fail("Transaction begin failed");
        Stmt stmt(mysql_stmt_init(db_), mysql_stmt_close);
        auto failed = [&]() { stmt.reset(); rollback(); return fail("Database operation failed"); };
        if (!stmt || mysql_stmt_prepare(stmt.get(), r.statement.data(), static_cast<unsigned long>(r.statement.size())) ||
            mysql_stmt_param_count(stmt.get()) != r.params.size()) return failed();
        std::vector<MYSQL_BIND> inputs(r.params.size());
        std::vector<unsigned long> lengths(r.params.size());
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            std::memset(&inputs[i], 0, sizeof(MYSQL_BIND));
            lengths[i] = static_cast<unsigned long>(r.params[i].size());
            inputs[i].buffer_type = MYSQL_TYPE_STRING;
            inputs[i].buffer = const_cast<char*>(r.params[i].data());
            inputs[i].buffer_length = lengths[i]; inputs[i].length = &lengths[i];
        }
        if ((!inputs.empty() && mysql_stmt_bind_param(stmt.get(), inputs.data())) || mysql_stmt_execute(stmt.get()))
            return failed();
        if (r.op == "execute") {
            // RETURNING/result-producing DML is not supported on this transport.
            if (mysql_stmt_field_count(stmt.get()) != 0) return failed();
            const my_ulonglong n = mysql_stmt_affected_rows(stmt.get());
            if (n == static_cast<my_ulonglong>(-1)) return failed();
            stmt.reset();
            if (n > 100) {
                rollback(); return fail("Affected row limit exceeded; transaction rolled back");
            }
            if (own && !command("COMMIT")) { rollback(); return fail("Transaction commit failed"); }
            return affected(n);
        }
        MysqlResult meta(mysql_stmt_result_metadata(stmt.get()), mysql_free_result);
        if (!meta || mysql_stmt_store_result(stmt.get())) return failed();
        const unsigned int fields = mysql_num_fields(meta.get());
        if (fields > 1024) {
            stmt.reset(); rollback(); return fail("Database result too large");
        }
        MYSQL_FIELD* names = mysql_fetch_fields(meta.get());
        std::vector<MYSQL_BIND> outputs(fields);
        std::vector<unsigned long> sizes(fields);
        std::vector<my_bool> nulls(fields), errors(fields);
        J out = rowSet();
        std::size_t bytes = 0;
        for (unsigned int i = 0; i < fields; ++i) {
            const std::size_t n = names[i].name_length;
            if (n > kCellBytes || bytes + n > kOutputBytes) {
                stmt.reset(); rollback(); return fail("Database result too large");
            }
            bytes += n;
            out.find("cols")->arr.push_back(J::makeString(std::string(names[i].name, n)));
            std::memset(&outputs[i], 0, sizeof(MYSQL_BIND));
            outputs[i].buffer_type = MYSQL_TYPE_STRING;
            outputs[i].length = &sizes[i]; outputs[i].is_null = &nulls[i]; outputs[i].error = &errors[i];
        }
        if (mysql_stmt_bind_result(stmt.get(), outputs.data())) return failed();
        std::size_t rows = 0;
        for (; rows <= kRows; ++rows) {
            const int status = mysql_stmt_fetch(stmt.get());
            if (status == MYSQL_NO_DATA) break;
            if (status != 0 && status != MYSQL_DATA_TRUNCATED) return failed();
            if (rows == kRows) { ++rows; break; }
            J row = J::makeArray();
            for (unsigned int i = 0; i < fields; ++i) {
                if (nulls[i]) { row.arr.emplace_back(); continue; }
                if (sizes[i] > kCellBytes || bytes + sizes[i] > kOutputBytes) {
                    stmt.reset(); rollback(); return fail("Database result too large");
                }
                bytes += sizes[i];
                std::string value(sizes[i], '\0');
                MYSQL_BIND cell{}; cell.buffer_type = MYSQL_TYPE_STRING;
                cell.buffer = value.empty() ? nullptr : &value[0];
                cell.buffer_length = sizes[i];
                if (mysql_stmt_fetch_column(stmt.get(), &cell, i, 0)) return failed();
                row.arr.push_back(J::makeString(std::move(value)));
            }
            out.find("rows")->arr.push_back(std::move(row));
        }
        out.set("truncated", J::makeBool(rows > kRows));
        stmt.reset();
        if (own && !command("COMMIT")) { rollback(); return fail("Transaction commit failed"); }
        return success(std::move(out));
    }
};
std::unique_ptr<NativeConnection> connectMy(const ConnectionConfig& c, std::string& error) {
    MYSQL* db = mysql_init(nullptr);
    if (!db) { error = "Database connection failed"; return nullptr; }
    const unsigned int seconds = static_cast<unsigned int>((static_cast<long long>(c.timeout_ms) + 999) / 1000);
    const my_bool reconnect = 0;
    const unsigned int local = 0;
    const my_bool tls = c.tls_required ? 1 : 0;
    // MariaDB Connector/C exposes these options as enum values, not macros:
    // do not #ifdef MYSQL_OPT_SSL_ENFORCE (that would silently skip enforcement).
    // Use mysql_ssl_set for the MariaDB-compatible client certificate API.
    const unsigned int protocol = MYSQL_PROTOCOL_TCP;
    if (mysql_options(db, MYSQL_OPT_SSL_ENFORCE, &tls) ||
        mysql_options(db, MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &tls) ||
        (c.tls_required &&
         (mysql_options(db, MYSQL_OPT_PROTOCOL, &protocol) ||
          mysql_ssl_set(db, c.tls_key_file.empty() ? nullptr : c.tls_key_file.c_str(),
                        c.tls_cert_file.empty() ? nullptr : c.tls_cert_file.c_str(),
                        c.tls_ca_file.c_str(), nullptr, nullptr)))) {
        mysql_close(db); error = "Database TLS configuration failed"; return nullptr;
    }
    if (mysql_options(db, MYSQL_OPT_CONNECT_TIMEOUT, &seconds) ||
        mysql_options(db, MYSQL_OPT_READ_TIMEOUT, &seconds) ||
        mysql_options(db, MYSQL_OPT_WRITE_TIMEOUT, &seconds) ||
        mysql_options(db, MYSQL_OPT_RECONNECT, &reconnect) ||
        mysql_options(db, MYSQL_OPT_LOCAL_INFILE, &local) ||
        mysql_options(db, MYSQL_SET_CHARSET_NAME, "utf8mb4") ||
        !mysql_real_connect(db, c.host.c_str(), c.user.c_str(), c.password.c_str(),
                            c.database.c_str(), static_cast<unsigned int>(c.port), nullptr, CLIENT_FOUND_ROWS)) {
        mysql_close(db); error = "Database connection failed"; return nullptr;
    }
    if (c.tls_required && !mysql_get_ssl_cipher(db)) {
        mysql_close(db); error = "Database TLS required but not negotiated"; return nullptr;
    }
    // No CLIENT_MULTI_STATEMENTS; prepared statements are single-statement too.
    return std::make_unique<MyConnection>(db);
}
#endif

#ifdef HAVE_LIBMONGOC
using Bson = std::unique_ptr<bson_t, decltype(&bson_destroy)>;
using Collection = std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)>;
using Cursor = std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)>;

// These are the only accepted query/update operators. Everything else beginning
// with '$' (including executable expressions and extended-JSON code) fails closed.
bool safeBson(const bson_t* b, bool operators, unsigned depth = 0) {
    if (depth > 32) return false;
    static const std::set<std::string> allowed = {
        "$eq", "$ne", "$gt", "$gte", "$lt", "$lte", "$in", "$nin", "$and", "$or", "$nor", "$not",
        "$exists", "$type", "$all", "$elemMatch", "$size", "$regex", "$options",
        "$set", "$unset", "$inc", "$mul", "$min", "$max", "$rename", "$push", "$pull", "$addToSet",
        "$pop", "$each", "$position", "$slice", "$sort", "$currentDate", "$setOnInsert"
    };
    bson_iter_t it;
    if (!bson_iter_init(&it, b)) return false;
    std::set<std::string> seen;
    while (bson_iter_next(&it)) {
        std::string key = bson_iter_key(&it);
        if (key.empty() || !seen.insert(key).second ||
            (key[0] == '$' && (!operators || !allowed.count(key)))) return false;
        const auto type = bson_iter_type(&it);
        if (type == BSON_TYPE_CODE || type == BSON_TYPE_CODEWSCOPE || type == BSON_TYPE_DBPOINTER ||
            type == BSON_TYPE_UNDEFINED || type == BSON_TYPE_SYMBOL) return false;
        if (BSON_ITER_HOLDS_DOCUMENT(&it) || BSON_ITER_HOLDS_ARRAY(&it)) {
            const uint8_t* data = nullptr; uint32_t len = 0;
            if (BSON_ITER_HOLDS_DOCUMENT(&it)) bson_iter_document(&it, &len, &data);
            else bson_iter_array(&it, &len, &data);
            bson_t child;
            if (!bson_init_static(&child, data, len) || !safeBson(&child, operators, depth + 1)) return false;
        }
    }
    return true;
}
bool subdocument(const bson_t* b, const char* key, bson_t& out) {
    bson_iter_t it;
    if (!bson_iter_init_find(&it, b, key) || !BSON_ITER_HOLDS_DOCUMENT(&it)) return false;
    const uint8_t* data = nullptr; uint32_t len = 0;
    bson_iter_document(&it, &len, &data); return bson_init_static(&out, data, len);
}
bool mongoShape(const bson_t* b, const std::set<std::string>& keys) {
    bson_iter_t it; bson_iter_init(&it, b);
    std::set<std::string> seen;
    while (bson_iter_next(&it)) {
        const std::string key = bson_iter_key(&it);
        if (!keys.count(key) || !seen.insert(key).second || !BSON_ITER_HOLDS_DOCUMENT(&it)) return false;
    }
    return true;
}
class MongoConnection final : public NativeConnection {
    mongoc_client_t* client_;
    std::string database_;
    int timeout_;
public:
    MongoConnection(mongoc_client_t* c, std::string db, int timeout)
        : client_(c), database_(std::move(db)), timeout_(timeout) {}
    ~MongoConnection() override { mongoc_client_destroy(client_); }
    Result execute(const Request& r) override {
        if (r.op == "begin" || r.op == "commit" || r.op == "rollback")
            return fail("MongoDB transactions are unsupported", 5202);
        if ((r.op != "find" && r.op != "insert" && r.op != "update" && r.op != "delete") ||
            !r.statement.empty() || !r.params.empty() || r.collection.empty() || r.collection.size() > 120 ||
            !noNul(r.collection) || r.collection.find('$') != std::string::npos ||
            r.collection.rfind("system.", 0) == 0 || r.document_json.size() > kCellBytes || !noNul(r.document_json))
            return fail("Invalid MongoDB request", 5102);
        // libbson provides strict JSON/BSON parsing; ryjson is used for output.
        bson_error_t driverError{};
        Bson input(bson_new_from_json(reinterpret_cast<const uint8_t*>(r.document_json.data()),
                                      static_cast<ssize_t>(r.document_json.size()), &driverError), bson_destroy);
        if (!input) return fail("Invalid MongoDB document", 5102);
        const std::set<std::string> keys = r.op == "find" ? std::set<std::string>{"filter", "sort", "projection"} :
            r.op == "insert" ? std::set<std::string>{"document"} :
            r.op == "update" ? std::set<std::string>{"filter", "update"} : std::set<std::string>{"filter"};
        if (!mongoShape(input.get(), keys)) return fail("Invalid MongoDB document", 5102);
        bson_t filter, document, update, sort, projection;
        bson_t empty = BSON_INITIALIZER;
        const bool hasFilter = subdocument(input.get(), "filter", filter);
        if (hasFilter && !safeBson(&filter, true)) return fail("Forbidden MongoDB filter", 5102);
        Collection collection(mongoc_client_get_collection(client_, database_.c_str(), r.collection.c_str()), mongoc_collection_destroy);
        if (!collection) return fail("Database operation failed");
        Bson options(bson_new(), bson_destroy);
        if (!options) return fail("Database operation failed");
        if (r.op == "find") {
            BSON_APPEND_INT64(options.get(), "limit", 1001);
            BSON_APPEND_INT32(options.get(), "batchSize", 1001);
            BSON_APPEND_INT64(options.get(), "maxTimeMS", timeout_);
            if (subdocument(input.get(), "sort", sort)) {
                bson_iter_t it; bson_iter_init(&it, &sort);
                while (bson_iter_next(&it)) {
                    if (bson_iter_key(&it)[0] == '$' ||
                        (!BSON_ITER_HOLDS_INT32(&it) && !BSON_ITER_HOLDS_INT64(&it)) ||
                        (bson_iter_as_int64(&it) != 1 && bson_iter_as_int64(&it) != -1))
                        return fail("Invalid MongoDB sort", 5102);
                }
                if (!safeBson(&sort, false)) return fail("Invalid MongoDB sort", 5102);
                BSON_APPEND_DOCUMENT(options.get(), "sort", &sort);
            }
            if (subdocument(input.get(), "projection", projection)) {
                bson_iter_t it; bson_iter_init(&it, &projection);
                while (bson_iter_next(&it)) {
                    if (bson_iter_key(&it)[0] == '$' ||
                        (!BSON_ITER_HOLDS_INT32(&it) && !BSON_ITER_HOLDS_INT64(&it) && !BSON_ITER_HOLDS_BOOL(&it)) ||
                        (bson_iter_as_int64(&it) != 0 && bson_iter_as_int64(&it) != 1))
                        return fail("Invalid MongoDB projection", 5102);
                }
                if (!safeBson(&projection, false)) return fail("Invalid MongoDB projection", 5102);
                BSON_APPEND_DOCUMENT(options.get(), "projection", &projection);
            }
            Cursor cursor(mongoc_collection_find_with_opts(collection.get(), hasFilter ? &filter : &empty,
                                                           options.get(), nullptr), mongoc_cursor_destroy);
            if (!cursor) return fail("Database operation failed");
            J out = rowSet();
            const bson_t* doc = nullptr; std::size_t rows = 0, bytes = 0;
            while (mongoc_cursor_next(cursor.get(), &doc)) {
                if (++rows > kRows) break;
                size_t length = 0; char* text = bson_as_canonical_extended_json(doc, &length);
                if (!text) return fail("Database result encoding failed");
                if (length > kCellBytes || bytes + length > kOutputBytes) {
                    bson_free(text); return fail("Database result too large");
                }
                bytes += length;
                J value; const bool parsed = ryjson::parse(std::string(text, length), value);
                bson_free(text);
                if (!parsed) return fail("Database result encoding failed");
                out.find("rows")->arr.push_back(std::move(value));
            }
            if (mongoc_cursor_error(cursor.get(), &driverError)) return fail("Database operation failed");
            out.set("truncated", J::makeBool(rows > kRows));
            return success(std::move(out));
        }
        // No upsert, multi-write, replacement update, pipelines or arbitrary
        // command surface. Empty filters for writes are intentionally rejected.
        if (r.op != "insert" && (!hasFilter || bson_empty(&filter)))
            return fail("MongoDB writes require a nonempty filter", 5102);
        if (r.op == "insert" && (!subdocument(input.get(), "document", document) || !safeBson(&document, false)))
            return fail("Invalid MongoDB document", 5102);
        if (r.op == "update") {
            if (!subdocument(input.get(), "update", update) || bson_empty(&update) || !safeBson(&update, true))
                return fail("Invalid MongoDB update", 5102);
            static const std::set<std::string> updates = {"$set", "$unset", "$inc", "$mul", "$min", "$max",
                "$rename", "$push", "$pull", "$addToSet", "$pop", "$currentDate", "$setOnInsert"};
            bson_iter_t it; bson_iter_init(&it, &update);
            while (bson_iter_next(&it))
                if (!updates.count(bson_iter_key(&it)) || !BSON_ITER_HOLDS_DOCUMENT(&it))
                    return fail("Invalid MongoDB update", 5102);
        }
        bson_t reply = BSON_INITIALIZER;
        bool ok = false;
        if (r.op == "insert") ok = mongoc_collection_insert_one(collection.get(), &document, options.get(), &reply, &driverError);
        else if (r.op == "update") ok = mongoc_collection_update_one(collection.get(), &filter, &update, options.get(), &reply, &driverError);
        else ok = mongoc_collection_delete_one(collection.get(), &filter, options.get(), &reply, &driverError);
        std::int64_t count = r.op == "insert" ? 1 : 0;
        bson_iter_t it;
        if (ok && r.op != "insert") {
            const char* field = r.op == "update" ? "matchedCount" : "deletedCount";
            if (!bson_iter_init_find(&it, &reply, field) ||
                (!BSON_ITER_HOLDS_INT32(&it) && !BSON_ITER_HOLDS_INT64(&it))) ok = false;
            else count = bson_iter_as_int64(&it);
        }
        bson_destroy(&reply);
        if (!ok || count < 0 || count > 1) return fail("Database operation failed");
        return affected(static_cast<std::uint64_t>(count));
    }
};
std::unique_ptr<NativeConnection> connectMongo(const ConnectionConfig& c, std::string& error) {
    // Process-wide driver initialization, intentionally no global cleanup while
    // other connections/threads may still use libmongoc.
    static std::once_flag once;
    std::call_once(once, [] { mongoc_init(); });
    // Host syntax is validated before constructing the address-only URI.
    // Credentials and database names are always assigned through setters.
    using Uri = std::unique_ptr<mongoc_uri_t, decltype(&mongoc_uri_destroy)>;
    bson_error_t driverError{};
    // IPv6 literals must be supplied without brackets.
    for (unsigned char ch : c.host) {
        if (!std::isalnum(ch) && ch != '.' && ch != '-' && ch != ':' && ch != '_') {
            error = "Invalid database configuration"; return nullptr;
        }
    }
    const std::string address = (c.host.find(':') == std::string::npos ? c.host : "[" + c.host + "]") + ":" + std::to_string(c.port);
    Uri uri(mongoc_uri_new(("mongodb://" + address + "/").c_str()), mongoc_uri_destroy);
    if (!uri ||
        !mongoc_uri_set_database(uri.get(), c.database.c_str()) ||
        !mongoc_uri_set_auth_source(uri.get(), c.database.c_str()) ||
        !mongoc_uri_set_username(uri.get(), c.user.c_str()) ||
        !mongoc_uri_set_password(uri.get(), c.password.c_str()) ||
        !mongoc_uri_set_option_as_int32(uri.get(), "connectTimeoutMS", c.timeout_ms) ||
        !mongoc_uri_set_option_as_int32(uri.get(), "socketTimeoutMS", c.timeout_ms) ||
        !mongoc_uri_set_option_as_int32(uri.get(), "serverSelectionTimeoutMS", c.timeout_ms) ||
        !mongoc_uri_set_option_as_bool(uri.get(), "retryWrites", false) ||
        !mongoc_uri_set_option_as_bool(uri.get(), "tls", c.tls_required) ||
        (c.tls_required &&
         (!mongoc_uri_set_option_as_bool(uri.get(), "tlsAllowInvalidCertificates", false) ||
          !mongoc_uri_set_option_as_bool(uri.get(), "tlsAllowInvalidHostnames", false) ||
          !mongoc_uri_set_option_as_utf8(uri.get(), "tlsCAFile", c.tls_ca_file.c_str()) ||
          (!c.tls_cert_file.empty() &&
           !mongoc_uri_set_option_as_utf8(uri.get(), "tlsCertificateKeyFile", c.tls_cert_file.c_str()))))) {
        error = "Invalid database configuration"; return nullptr;
    }
    mongoc_client_t* client = mongoc_client_new_from_uri(uri.get());
    if (!client) { error = "Database connection failed"; return nullptr; }
    mongoc_client_set_error_api(client, 2);
    // Explicit acknowledged writes; never accept credentials/URI defaults w=0.
    mongoc_write_concern_t* wc = mongoc_write_concern_new();
    mongoc_write_concern_set_w(wc, 1);
    mongoc_write_concern_set_wtimeout_int64(wc, c.timeout_ms);
    mongoc_client_set_write_concern(client, wc);
    mongoc_write_concern_destroy(wc);
    bson_t ping = BSON_INITIALIZER;
    BSON_APPEND_INT32(&ping, "ping", 1);
    const bool ok = mongoc_client_command_simple(client, c.database.c_str(), &ping, nullptr, nullptr, &driverError);
    bson_destroy(&ping);
    if (!ok) { mongoc_client_destroy(client); error = "Database connection failed"; return nullptr; }
    return std::make_unique<MongoConnection>(client, c.database, c.timeout_ms);
}
#endif
} // namespace

#ifdef HAVE_SQLITE3
std::unique_ptr<NativeConnection> connectSqlite(const ConnectionConfig&, std::string&);
#endif
bool driverAvailable(Backend backend) {
    switch (backend) {
#ifdef HAVE_SQLITE3
    case SQLite: return true;
#endif
#ifdef HAVE_LIBPQ
    case PostgreSQL: return true;
#endif
#ifdef HAVE_MARIADB
    case MySQL: return true;
#endif
#ifdef HAVE_LIBMONGOC
    case MongoDB: return true;
#endif
    default: return false;
    }
}
std::unique_ptr<NativeConnection> connect(const ConnectionConfig& config, std::string& error) {
    error.clear();
    if (config.backend == SQLite) {
#ifdef HAVE_SQLITE3
        return connectSqlite(config, error);
#else
        error = "SQLite driver is not available"; return nullptr;
#endif
    }
    if (!validConfig(config)) { error = "Invalid database configuration"; return nullptr; }
    if (!validTls(config, error)) return nullptr;
    switch (config.backend) {
#ifdef HAVE_LIBPQ
    case PostgreSQL: return connectPg(config, error);
#endif
#ifdef HAVE_MARIADB
    case MySQL: return connectMy(config, error);
#endif
#ifdef HAVE_LIBMONGOC
    case MongoDB: return connectMongo(config, error);
#endif
    default: error = "Database driver is not available"; return nullptr;
    }
}
} // namespace plugindb
#endif // NATIVE_DEADLINE_TEST_ONLY
