#include "sqlite_provisioner.h"
#include "../common/json.h"
#include <openssl/evp.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <initializer_list>
#include <locale>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>
#if defined(HAVE_SQLITE3) && defined(__linux__)
#include <sqlite3.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace plugindb {
namespace {
using V = ryjson::Value;
using T = V::Type;
void need(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }
std::string frame(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
std::string hash(const std::string& s) {
    unsigned char bytes[EVP_MAX_MD_SIZE]; unsigned n = 0;
    need(EVP_Digest(s.data(), s.size(), bytes, &n, EVP_sha256(), nullptr) == 1 && n == 32, "SHA256 unavailable");
    const char* hex = "0123456789abcdef"; std::string out;
    for (unsigned i = 0; i < n; ++i) { out += hex[bytes[i] >> 4]; out += hex[bytes[i] & 15]; }
    return out;
}
bool ident(const std::string& s, size_t max = 63) {
    if (s.empty() || s.size() > max || s[0] < 'a' || s[0] > 'z') return false;
    for (char c : s) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}
std::string safeId(const std::string& id) {
    need(id.size() >= 2 && id.size() <= 32 && id[0] >= 'a' && id[0] <= 'z', "invalid plugin id");
    std::string safe = id;
    for (char& c : safe) { if (c == '-') c = '_'; need((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_', "invalid plugin id"); }
    return safe;
}
std::string qi(const std::string& s) { return "\"" + s + "\""; }
// ryjson accepts some non-JSON numbers; validate grammar, bounds and duplicate
// keys before using its decoded values. ASCII strings are intentional here.
class Reader {
    const std::string& s; size_t p = 0;
    void ws() { while (p < s.size() && (s[p]==' ' || s[p]=='\n' || s[p]=='\r' || s[p]=='\t')) ++p; }
    bool eat(char c) { ws(); if (p < s.size() && s[p] == c) { ++p; return true; } return false; }
    std::string str() {
        ws(); size_t start = p; need(p < s.size() && s[p++] == '"', "expected JSON string");
        bool end = false;
        while (p < s.size()) { char c = s[p++]; if (c == '"') { end = true; break; } if (c == '\\') { need(p < s.size(), "truncated escape"); ++p; } }
        V v; need(end && ryjson::parse(s.substr(start, p-start), v) && v.isString(), "invalid JSON string");
        for (unsigned char c : v.str) need(c >= 32 && c < 127, "non-ASCII/control string unsupported");
        return v.str;
    }
    V value(unsigned depth) {
        ws(); need(depth <= 32 && p < s.size(), "invalid/deep JSON"); char c = s[p];
        if (c == '{' || c == '[') {
            ++p; bool obj = c == '{'; char close = obj ? '}' : ']'; V v = obj ? V::makeObject() : V::makeArray();
            std::set<std::string> seen; if (eat(close)) return v;
            for (;;) { std::string k; if (obj) { k = str(); need(seen.insert(k).second, "duplicate JSON key"); need(eat(':'), "expected colon"); }
                V x = value(depth + 1); if (obj) v.obj.emplace_back(k, std::move(x)); else v.arr.push_back(std::move(x));
                if (eat(close)) return v; need(eat(','), "expected comma"); }
        }
        if (c == '"') return V::makeString(str());
        size_t start = p;
        while (p < s.size() && s[p]!=',' && s[p]!=']' && s[p]!='}' && s[p]!=' ' && s[p]!='\n' && s[p]!='\r' && s[p]!='\t') ++p;
        std::string token = s.substr(start, p-start);
        static const std::regex number("-?(0|[1-9][0-9]*)(\\.[0-9]+)?([eE][+-]?[0-9]+)?");
        need(token == "null" || token == "true" || token == "false" || std::regex_match(token, number), "invalid JSON scalar");
        V v; need(ryjson::parse(token, v) && (!v.isNumber() || std::isfinite(v.num)), "invalid JSON number"); return v;
    }
public:
    explicit Reader(const std::string& raw) : s(raw) {}
    V parse() { need(s.size() <= 256*1024, "JSON too large"); V v = value(0); ws(); need(p == s.size(), "trailing JSON"); return v; }
};
const V& field(const V& v, const char* k, T t) {
    const V* x = v.find(k); need(x && x->type == t, std::string("missing/invalid ") + k); return *x;
}
void keys(const V& v, std::initializer_list<const char*> allowed) {
    need(v.isObject(), "expected object");
    for (const auto& kv : v.obj) { bool found = false; for (const char* k : allowed) if (kv.first == k) found = true; need(found, "unknown field: " + kv.first); }
}
bool flag(const V& v, const char* k) { const V* x = v.find(k); need(!x || x->type == T::Bool, std::string("invalid flag: ") + k); return x && x->b; }
void emptyArray(const V& v, const char* k) { if (const V* x = v.find(k)) need(x->isArray() && x->arr.empty(), std::string(k) + " unsupported unless empty"); }
std::string literal(const V& v) {
    if (v.type == T::Null) return "NULL";
    if (v.type == T::Bool) return v.b ? "1" : "0";
    if (v.isNumber()) {
        need(std::fabs(v.num) <= 9007199254740991.0, "default outside exact JSON numeric range");
        std::ostringstream os; os.imbue(std::locale::classic()); os << std::setprecision(17) << v.num; return os.str();
    }
    need(v.isString(), "default functions/objects/arrays forbidden (including now)");
    std::string out = "'"; for (char c : v.str) { if (c == '\'') out += '\''; out += c; } return out + "'";
}
std::string type(const std::string& t, unsigned& length) {
    length = 0;
    if (t == "INTEGER" || t == "integer" || t == "bigint" || t == "boolean") return "INTEGER";
    if (t == "REAL" || t == "real" || t == "double precision") return "REAL";
    if (t == "TEXT" || t == "text") return "TEXT";
    if (t == "BLOB" || t == "blob" || t == "bytea") return "BLOB";
    std::smatch m; static const std::regex varchar("varchar\\(([1-9][0-9]{0,3})\\)");
    need(std::regex_match(t, m, varchar), "unsupported SQLite type (serial is never converted)");
    length = static_cast<unsigned>(std::stoul(m[1])); need(length <= 4096, "varchar length must be 1..4096"); return "TEXT";
}
std::vector<std::string> pathParts(const std::string& path) {
    need(path.size() > 1 && path[0] == '/' && path.find('\0') == std::string::npos && path.find('\\') == std::string::npos, "absolute POSIX path required");
    std::vector<std::string> parts; size_t start = 1;
    while (start <= path.size()) { size_t end = path.find('/', start); if (end == std::string::npos) end = path.size();
        std::string part = path.substr(start, end-start); need(!part.empty() && part != "." && part != "..", "non-canonical path"); parts.push_back(part); start = end+1; }
    return parts;
}
} // namespace

ProvisionPlan buildSqlitePlan(const ProvisionConfig& c) {
    ProvisionPlan p; p.backend = SQLite; p.plugin_id = c.plugin_id; p.database = c.runtime.database;
    try {
        std::string safe = safeId(c.plugin_id), prefix = "plugin_" + safe + "_";
        need(c.runtime.backend == SQLite, "runtime backend must be SQLite");
        auto parts = pathParts(p.database);
        need(parts.size() >= 2 && (parts.back() == c.plugin_id + ".db" || parts.back() == "plugin_" + c.plugin_id + ".db"), "filename must be {id}.db or plugin_{id}.db after expansion");
        V schema = Reader(c.schema_json).parse(), manifest = Reader(c.manifest_json).parse();
        keys(schema, {"backend", "version", "tables", "migrations", "shared_tables", "shared_tables_provide"});
        need(manifest.isObject() && field(manifest, "id", T::String).str == c.plugin_id, "manifest id mismatch");
        // Other manifest fields belong to the host's manifest validator, not this
        // schema compiler; they deliberately do not enter schema_digest.
        if (const V* db = manifest.find("database")) { keys(*db, {"type"}); need(field(*db, "type", T::String).str == "sqlite", "manifest backend mismatch"); }
        need(field(schema, "backend", T::String).str == "sqlite", "schema.backend must be sqlite");
        std::string version = field(schema, "version", T::String).str;
        need((version == "0" || version == "1") && field(manifest, "schema_version", T::String).str == version, "schema version mismatch");
        emptyArray(schema, "migrations"); emptyArray(manifest, "migrations");
        for (const char* k : {"shared_tables", "shared_tables_provide"}) { emptyArray(schema, k); emptyArray(manifest, k); }
        const auto& tables = field(schema, "tables", T::Array).arr;
        const auto& declared = field(manifest, "tables", T::Array).arr;
        double count = field(field(manifest, "resources", T::Object), "table_count", T::Number).num;
        need(count >= 0 && count <= 8 && std::floor(count) == count && count == tables.size() && declared.size() == tables.size(), "table_count mismatch");
        need((version == "0") == tables.empty(), "version/table count mismatch");
        std::set<std::string> expected, actual;
        for (const V& n : declared) need(n.isString() && expected.insert(n.str).second, "invalid/duplicate manifest table");
        for (const V& table : tables) {
            keys(table, {"name", "columns", "indexes"});
            const std::string name = field(table, "name", T::String).str;
            need(ident(name) && name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0 && expected.count(name) && actual.insert(name).second, "table prefix/manifest mismatch");
            ProvisionStep step; step.kind = "sqlite_table"; step.name = name; step.parent = p.database;
            const auto& cols = field(table, "columns", T::Array).arr;
            need(!cols.empty() && cols.size() <= 128, "columns must contain 1..128 entries");
            std::set<std::string> names; unsigned pk = 0; std::string sql = "CREATE TABLE " + qi(name) + " (";
            for (const V& col : cols) {
                keys(col, {"name", "type", "primary_key", "not_null", "unique", "default", "autoIncrement"});
                std::string n = field(col, "name", T::String).str, raw = field(col, "type", T::String).str;
                need(ident(n) && names.insert(n).second, "invalid/duplicate column"); unsigned length = 0; std::string mapped = type(raw, length);
                bool primary = flag(col, "primary_key"), autoInc = flag(col, "autoIncrement");
                need(!primary || ++pk <= 1, "multiple primary keys");
                need(!autoInc || (primary && (raw == "INTEGER" || raw == "integer") && !col.find("default")), "autoIncrement requires integer primary_key without default");
                if (names.size() > 1) sql += ", "; sql += qi(n) + " " + mapped;
                if (primary) sql += " PRIMARY KEY";
                if (autoInc) sql += " AUTOINCREMENT";
                if (primary || flag(col, "not_null")) sql += " NOT NULL";
                if (flag(col, "unique")) sql += " UNIQUE";
                if (const V* d = col.find("default")) { need(!(d->type == T::Null && (primary || flag(col, "not_null"))), "NULL default on NOT NULL column"); sql += " DEFAULT " + literal(*d); }
                if (length) sql += " CHECK (length(" + qi(n) + ") <= " + std::to_string(length) + ")";
            }
            sql += ")"; step.statements.push_back(sql);
            if (const V* indexes = table.find("indexes")) {
                need(indexes->isArray() && indexes->arr.size() <= 16, "invalid indexes"); size_t ix = 0;
                for (const V& index : indexes->arr) {
                    keys(index, {"columns", "unique"}); const auto& columns = field(index, "columns", T::Array).arr;
                    need(!columns.empty() && columns.size() <= 16, "invalid index columns"); std::set<std::string> used;
                    // Host namespace avoids collisions with any package table.
                    std::string q = std::string("CREATE ") + (flag(index, "unique") ? "UNIQUE " : "") + "INDEX " + qi("__plugindb_idx_" + name + "_" + std::to_string(ix++)) + " ON " + qi(name) + " (";
                    for (const V& n : columns) { need(n.isString() && names.count(n.str) && used.insert(n.str).second, "unknown/duplicate index column"); if (used.size() > 1) q += ", "; q += qi(n.str); }
                    step.statements.push_back(q + ")");
                }
            }
            p.steps.push_back(std::move(step));
        }
        std::sort(p.steps.begin(), p.steps.end(), [](const ProvisionStep& a, const ProvisionStep& b) { return a.name < b.name; });
        std::string canonical = frame("sqlite-plan-v1") + frame(version);
        for (const auto& step : p.steps) for (const auto& sql : step.statements) canonical += frame(sql);
        p.schema_digest = hash(canonical);
        p.source_digest = hash(frame("sqlite-source-v1") + frame(c.plugin_id) + frame(p.database)); p.ok = true;
    } catch (const std::exception& e) { p.error = std::string("SQLite plan: ") + e.what(); p.steps.clear(); }
    return p;
}

#if defined(HAVE_SQLITE3) && defined(__linux__)
namespace {
struct Fd {
    int fd = -1;
    explicit Fd(int f = -1) : fd(f) {}
    ~Fd() { if (fd >= 0) ::close(fd); }
    Fd(const Fd&) = delete; Fd& operator=(const Fd&) = delete;
};
void secureFile(int fd) {
    struct stat st{}; need(fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1 && (st.st_mode & 07777) == 0600, "file must be host-owned 0600 regular single-link");
}
int openDir(const std::string& path) {
    auto parts = pathParts(path); Fd current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)); need(current.fd >= 0, "open root failed");
    for (const auto& part : parts) {
        int next = openat(current.fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        need(next >= 0, "directory traversal/symlink rejected"); ::close(current.fd); current.fd = next;
    }
    struct stat st{};
    need(!fstat(current.fd, &st) && st.st_uid == geteuid() && (st.st_mode & 07777) == 0700, "parent/state directory must be host-owned 0700");
    int out = current.fd; current.fd = -1; return out;
}
std::string directoryPath(int dir) {
    const std::string link = "/proc/self/fd/" + std::to_string(dir);
    std::string path(4096, '\0');
    const ssize_t size = ::readlink(link.c_str(), &path[0], path.size());
    need(size > 0 && static_cast<size_t>(size) < path.size(), "directory path unavailable");
    path.resize(static_cast<size_t>(size));
    need(path.front() == '/' && path.find(" (deleted)") == std::string::npos,
         "directory was removed or renamed");
    // SQLite must see a real pathname: its NOFOLLOW VFS rejects the proc fd
    // symlink itself. Re-walk every component and compare against our held fd.
    Fd checked(openDir(path));
    struct stat held{}, reopened{};
    need(!fstat(dir, &held) && !fstat(checked.fd, &reopened) &&
         held.st_dev == reopened.st_dev && held.st_ino == reopened.st_ino,
         "SQLite parent directory identity changed");
    return path;
}
using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)>;
using Stmt = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
Db openDb(int dir, const std::string& name, int fd, bool readonly) {
    sqlite3* raw = nullptr;
    int flags = (readonly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE) | SQLITE_OPEN_FULLMUTEX;
#ifdef SQLITE_OPEN_NOFOLLOW
    flags |= SQLITE_OPEN_NOFOLLOW;
#endif
    const std::string path = directoryPath(dir) + "/" + name;
    int rc = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr); Db db(raw, sqlite3_close_v2);
    need(rc == SQLITE_OK && raw, "SQLite open failed (code " + std::to_string(rc) + ")");
    struct stat a{}, b{}, actual{};
    need(!fstat(fd, &a) && !fstatat(dir, name.c_str(), &b, AT_SYMLINK_NOFOLLOW) &&
         !lstat(path.c_str(), &actual) && S_ISREG(actual.st_mode) &&
         a.st_dev == b.st_dev && a.st_ino == b.st_ino &&
         a.st_dev == actual.st_dev && a.st_ino == actual.st_ino,
         "SQLite file identity changed");
    sqlite3_enable_load_extension(raw, 0); sqlite3_busy_timeout(raw, 5000);
    return db;
}
void exec(sqlite3* db, const std::string& sql) { need(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "SQLite statement failed"); }
Stmt prepare(sqlite3* db, const std::string& sql) {
    sqlite3_stmt* raw = nullptr; int rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
    Stmt stmt(raw, sqlite3_finalize); need(rc == SQLITE_OK && raw, "SQLite prepare failed"); return stmt;
}
std::string cell(sqlite3_stmt* s, int c) {
    need(sqlite3_column_type(s,c) == SQLITE_TEXT, "invalid metadata/catalog cell");
    const auto* data = sqlite3_column_text(s,c); int n = sqlite3_column_bytes(s,c);
    need(data && n >= 0 && n <= 1024*1024, "invalid catalog length"); return std::string(reinterpret_cast<const char*>(data), static_cast<size_t>(n));
}
std::string structure(sqlite3* db) {
    // rootpage and all row data (including sqlite_sequence values) are excluded.
    // sqlite_master SQL is SQLite's stored normalized DDL; rows are framed and
    // BINARY ordered, including implicit indexes, metadata and sqlite_sequence.
    auto s = prepare(db, "SELECT type,name,tbl_name,coalesce(sql,'') FROM sqlite_master ORDER BY type COLLATE BINARY,name COLLATE BINARY,tbl_name COLLATE BINARY,sql COLLATE BINARY");
    std::string canonical; int rc; size_t rows = 0;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) { need(++rows <= 4096, "catalog too large"); for (int i=0;i<4;++i) canonical += frame(cell(s.get(),i)); }
    need(rc == SQLITE_DONE, "catalog read failed"); return hash(canonical);
}
void putMetadata(sqlite3* db, const ProvisionPlan& p) {
    exec(db, "CREATE TABLE __plugindb_host_metadata (singleton INTEGER PRIMARY KEY CHECK(singleton=1), plugin_id TEXT NOT NULL, source_digest TEXT NOT NULL, schema_digest TEXT NOT NULL, structure_digest TEXT NOT NULL)");
    std::string fingerprint = structure(db);
    auto s = prepare(db, "INSERT INTO __plugindb_host_metadata VALUES (1,?1,?2,?3,?4)");
    const std::string* values[] = {&p.plugin_id, &p.source_digest, &p.schema_digest, &fingerprint};
    for (int i=0;i<4;++i) need(sqlite3_bind_text(s.get(),i+1,values[i]->c_str(),-1,SQLITE_TRANSIENT)==SQLITE_OK,"metadata bind failed");
    need(sqlite3_step(s.get()) == SQLITE_DONE, "metadata write failed");
}
void verify(sqlite3* db, const ProvisionPlan& p) {
    auto s = prepare(db, "SELECT singleton,plugin_id,source_digest,schema_digest,structure_digest FROM __plugindb_host_metadata");
    need(sqlite3_step(s.get()) == SQLITE_ROW && sqlite3_column_type(s.get(),0) == SQLITE_INTEGER && sqlite3_column_int(s.get(),0) == 1, "missing host metadata");
    need(cell(s.get(),1) == p.plugin_id && cell(s.get(),2) == p.source_digest && cell(s.get(),3) == p.schema_digest, "existing database identity/schema mismatch");
    std::string fingerprint = cell(s.get(),4); need(sqlite3_step(s.get()) == SQLITE_DONE, "extra metadata rows");
    need(structure(db) == fingerprint, "existing SQLite structure changed");
}
void writeAll(int fd, const std::string& text) {
    size_t offset=0; while (offset < text.size()) { ssize_t n = ::write(fd,text.data()+offset,text.size()-offset); if (n<0 && errno==EINTR) continue; need(n>0,"journal write failed"); offset+=static_cast<size_t>(n); }
    need(!fsync(fd), "journal fsync failed");
}
std::string readJournal(int fd) {
    struct stat st{}; need(!fstat(fd,&st) && st.st_size <= 4096, "journal too large");
    std::string out; char buf[512];
    for (;;) { ssize_t n = ::read(fd,buf,sizeof buf); if(n<0 && errno==EINTR) continue; need(n>=0,"journal read failed"); if(!n) return out; out.append(buf,static_cast<size_t>(n)); need(out.size()<=4096,"journal too large"); }
}
// Only a name created with O_EXCL by this invocation is eligible for cleanup.
struct Temporary {
    int dir; std::string name; bool owned = false;
    ~Temporary() { if (owned) { unlinkat(dir,name.c_str(),0); unlinkat(dir,(name+"-journal").c_str(),0); } }
};
} // namespace
#endif

ProvisionResult provisionSqlite(const ProvisionConfig& c) {
    ProvisionResult r;
#if !defined(HAVE_SQLITE3) || !defined(__linux__)
    (void)c; r.error = "SQLite provisioning unsupported: HAVE_SQLITE3 and Linux secure POSIX primitives required"; r.needs_admin = true;
#else
    try {
        ProvisionPlan p = buildSqlitePlan(c); need(p.ok, p.error);
        const size_t slash = p.database.rfind('/'); std::string parent = p.database.substr(0,slash), name = p.database.substr(slash+1);
        Fd dir(openDir(parent)), state(openDir(c.state_dir));
        std::string journalName = "sqlite_" + c.plugin_id + ".journal";
        Fd journal(openat(state.fd,journalName.c_str(),O_RDWR|O_CREAT|O_APPEND|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK,0600));
        secureFile(journal.fd); need(!flock(journal.fd,LOCK_EX|LOCK_NB),"SQLite provisioning already locked");
        const std::string intent = "intent " + p.plugin_id + " " + p.source_digest + " " + p.schema_digest + "\n";
        std::string record = readJournal(journal.fd);
        need(record.empty() || record == intent || record == intent + "completed\n", "journal identity/schema mismatch or incomplete record");
        need(!fsync(state.fd),"state directory fsync failed");
        Fd target(openat(dir.fd,name.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
        if (target.fd >= 0) {
            secureFile(target.fd); need(!record.empty(), "existing target without journal intent refused");
            auto db = openDb(dir.fd,name,target.fd,true); verify(db.get(),p);
            need(!fsync(dir.fd),"database directory recovery fsync failed");
            if (record == intent) writeAll(journal.fd,"completed\n");
        } else {
            need(errno == ENOENT, "target symlink/unavailable");
            need(record != intent + "completed\n", "completed database is missing; manual recovery required");
            if (record.empty()) { writeAll(journal.fd,intent); need(!fsync(state.fd),"state directory fsync failed"); }
            // A stale temporary from a killed process is never adopted or deleted.
            Temporary temp{dir.fd,"",false}; Fd file;
            for (unsigned attempt=0;attempt<128;++attempt) {
                temp.name = ".plugindb_" + c.plugin_id + "_" + std::to_string(getpid()) + "_" + std::to_string(attempt) + ".tmp";
                file.fd = openat(dir.fd,temp.name.c_str(),O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
                if (file.fd>=0) { temp.owned=true; break; } need(errno==EEXIST,"temporary creation failed");
            }
            need(temp.owned,"temporary name exhaustion"); secureFile(file.fd);
            {
                auto db = openDb(dir.fd,temp.name,file.fd,false);
                exec(db.get(),"PRAGMA journal_mode=DELETE"); exec(db.get(),"PRAGMA synchronous=FULL");
                exec(db.get(),"BEGIN IMMEDIATE");
                for (const auto& step : p.steps) for (const auto& sql : step.statements) exec(db.get(),sql);
                putMetadata(db.get(),p); exec(db.get(),"COMMIT"); verify(db.get(),p);
            }
            need(!fsync(file.fd),"database fsync failed"); secureFile(file.fd);
            need(!linkat(dir.fd,temp.name.c_str(),dir.fd,name.c_str(),0),"atomic publication refused (target exists or link failed)");
            // From this point on no error path removes the published name.
            need(!unlinkat(dir.fd,temp.name.c_str(),0),"temporary unlink failed after publication"); temp.owned=false;
            need(!fsync(dir.fd),"database directory fsync failed"); writeAll(journal.fd,"completed\n");
        }
        r.ok=true; r.completed_steps=p.steps.size();
    } catch (const std::exception& e) { r.needs_admin=true; r.error=std::string("SQLite provision: ")+e.what(); }
#endif
    return r;
}
} // namespace plugindb
