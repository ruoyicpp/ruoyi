// Standalone source-only tests: link sqlite_provisioner.cc, SQLite3 and
// OpenSSL::Crypto with HAVE_SQLITE3=1 on Linux. No Drogon, no service dispatch.
#include "../database/sqlite_provisioner.h"
#include "../common/json.h"
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#if defined(HAVE_SQLITE3) && defined(__linux__)
#include <sqlite3.h>
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
namespace {
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
plugindb::ProvisionConfig config(const std::string& base) {
    plugindb::ProvisionConfig c{};
    c.runtime.backend = plugindb::SQLite;
    c.plugin_id = "demo";
    c.runtime.database = base + "/db/demo.db";
    c.state_dir = base + "/state";
    // No admin username, password, network endpoint or TLS configuration.
    c.schema_json = R"SQLITE({"backend":"sqlite","version":"1","tables":[{"name":"plugin_demo_items","columns":[{"name":"id","type":"integer","primary_key":true,"autoIncrement":true},{"name":"value","type":"varchar(64)","not_null":true,"default":"safe"}],"indexes":[{"columns":["value"],"unique":true}]}]})SQLITE";
    c.manifest_json = R"({"id":"demo","version":"1.0.0","schema_version":"1","database":{"type":"sqlite"},"tables":["plugin_demo_items"],"resources":{"table_count":1},"shared_tables":[]})";
    return c;
}
void replace(std::string& s, const std::string& from, const std::string& to) {
    auto pos = s.find(from); check(pos != std::string::npos,"test replacement missing"); s.replace(pos,from.size(),to);
}
void planTests() {
    auto c = config("/private/test");
    auto plan = plugindb::buildSqlitePlan(c); check(plan.ok,plan.error.c_str());
    check(plan.backend == plugindb::SQLite && plan.steps.size() == 1,"plan fields");
    auto changed = c; replace(changed.manifest_json,"1.0.0","2.0.0");
    check(plugindb::buildSqlitePlan(changed).schema_digest == plan.schema_digest,"manifest update changes schema digest");
    for (const char* bad : {"serial","bigserial","integer; DROP TABLE x","VARCHAR(64)","varchar(0)","varchar(4097)","varchar(01)","timestamp"}) {
        changed=c; replace(changed.schema_json,"varchar(64)",bad);
        check(!plugindb::buildSqlitePlan(changed).ok,"bad type accepted");
    }
    for (const char* good : {"INTEGER","REAL","TEXT","BLOB","integer","bigint","text","boolean","real","double precision","blob","bytea","varchar(4096)"}) {
        changed=c; replace(changed.schema_json,"varchar(64)",good);
        check(plugindb::buildSqlitePlan(changed).ok,"allowlisted type rejected");
    }
    changed=c; replace(changed.schema_json,R"("default":"safe")",R"("default":{"function":"now"})");
    check(!plugindb::buildSqlitePlan(changed).ok,"function default accepted");
    changed=c; replace(changed.schema_json,R"("default":"safe")",R"("default":"'); DROP TABLE plugin_demo_items; --")");
    auto quoted=plugindb::buildSqlitePlan(changed); check(quoted.ok,"literal SQL-looking string rejected");
    check(quoted.steps[0].statements[0].find("DEFAULT '''); DROP TABLE") != std::string::npos,"default not SQL quoted");
    changed=c; replace(changed.schema_json,R"("columns":["value"])",R"("columns":["missing"])");
    check(!plugindb::buildSqlitePlan(changed).ok,"unknown index column accepted");
    changed=c; replace(changed.schema_json,R"("columns":["value"])",R"("columns":["value","value"])");
    check(!plugindb::buildSqlitePlan(changed).ok,"duplicate index column accepted");
    changed=c; replace(changed.schema_json,R"("backend":"sqlite")",R"("backend":"sqlite","unknown":true)");
    check(!plugindb::buildSqlitePlan(changed).ok,"unknown schema key accepted");
    changed=c; replace(changed.schema_json,R"("primary_key":true)",R"("primary_key":true,"auto_increment":true)");
    check(!plugindb::buildSqlitePlan(changed).ok,"unknown column key accepted");
    changed=c; replace(changed.schema_json,R"("version":"1")",R"("version":"1","version":"1")");
    check(!plugindb::buildSqlitePlan(changed).ok,"duplicate JSON key accepted");
    changed=c; replace(changed.manifest_json,R"("table_count":1)",R"("table_count":1.0e+)");
    check(!plugindb::buildSqlitePlan(changed).ok,"invalid JSON number accepted");
    changed=c; replace(changed.manifest_json,R"("table_count":1)",R"("table_count":2)");
    check(!plugindb::buildSqlitePlan(changed).ok,"table count mismatch accepted");
    changed=c; replace(changed.schema_json,R"("version":"1")",R"("version":"0")");
    check(!plugindb::buildSqlitePlan(changed).ok,"version mismatch accepted");
    changed=c; replace(changed.schema_json,R"("tables":[)",R"("migrations":[{}],"tables":[)");
    check(!plugindb::buildSqlitePlan(changed).ok,"migrations accepted");
    changed=c; replace(changed.manifest_json,R"("shared_tables":[])",R"("shared_tables":["plugin_shared_x"])");
    check(!plugindb::buildSqlitePlan(changed).ok,"shared tables accepted");
    changed=c; changed.runtime.database="/private/test/db/demo_other.db";
    check(!plugindb::buildSqlitePlan(changed).ok,"wrong filename accepted");
    changed=c; changed.runtime.database="/private/test/db/{id}.db";
    check(!plugindb::buildSqlitePlan(changed).ok,"unexpanded filename accepted");
    changed=c; replace(changed.schema_json,"plugin_demo_items","__plugindb_host_metadata");
    check(!plugindb::buildSqlitePlan(changed).ok,"host table name accepted");
    changed=c; changed.schema_json=R"({"backend":"sqlite","version":"0","tables":[]})";
    changed.manifest_json=R"({"id":"demo","schema_version":"0","tables":[],"resources":{"table_count":0}})";
    check(plugindb::buildSqlitePlan(changed).ok,"empty v0 rejected");
}
#if defined(HAVE_SQLITE3) && defined(__linux__)
struct Directory {
    std::string path;
    Directory() { char name[]="/tmp/sqlite_provisioner_XXXXXX"; char* p=mkdtemp(name); check(p,"mkdtemp"); path=p;
        check(!mkdir((path+"/db").c_str(),0700) && !mkdir((path+"/state").c_str(),0700),"mkdir"); }
    ~Directory() { std::error_code ec; std::filesystem::remove_all(path,ec); }
};
struct Database {
    sqlite3* db=nullptr;
    explicit Database(const std::string& path) { check(sqlite3_open_v2(path.c_str(),&db,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK,"test open"); }
    ~Database() { if(db) sqlite3_close(db); }
    void exec(const std::string& sql) { check(sqlite3_exec(db,sql.c_str(),nullptr,nullptr,nullptr)==SQLITE_OK,"test SQL"); }
    int scalar(const std::string& sql) { sqlite3_stmt* s=nullptr; check(sqlite3_prepare_v2(db,sql.c_str(),-1,&s,nullptr)==SQLITE_OK,"test prepare");
        int rc=sqlite3_step(s); int n=rc==SQLITE_ROW?sqlite3_column_int(s,0):-1; sqlite3_finalize(s); check(rc==SQLITE_ROW,"test row"); return n; }
};
void integrationTests() {
    Directory d; auto c=config(d.path); auto result=plugindb::provisionSqlite(c);
    check(result.ok,result.error.c_str()); check(result.completed_steps==1,"completed steps");
    struct stat st{}; check(!lstat(c.runtime.database.c_str(),&st) && (st.st_mode&0777)==0600 && st.st_nlink==1,"database permissions");
    {
        Database db(c.runtime.database);
        db.exec("INSERT INTO plugin_demo_items(value) VALUES ('persisted')");
        db.exec("UPDATE plugin_demo_items SET value='retained'");
        check(db.scalar("SELECT count(*) FROM sqlite_master WHERE type='index' AND tbl_name='plugin_demo_items'")==1,"real index missing");
    }
    result=plugindb::provisionSqlite(c); check(result.ok,result.error.c_str());
    auto update=c; replace(update.manifest_json,"1.0.0","2.0.0"); check(plugindb::provisionSqlite(update).ok,"manifest update rejected");
    { Database db(c.runtime.database); check(db.scalar("SELECT count(*) FROM plugin_demo_items WHERE value='retained'")==1,"data lost on replay"); }
    auto changed=c; replace(changed.schema_json,"varchar(64)","varchar(65)");
    check(!plugindb::provisionSqlite(changed).ok,"changed schema accepted");
    { Database db(c.runtime.database); check(db.scalar("SELECT count(*) FROM plugin_demo_items")==1,"failure deleted data"); }
    // Simulate crash after publication, before completed record.
    std::string journal=c.state_dir+"/sqlite_demo.journal";
    int fd=open(journal.c_str(),O_RDWR); check(fd>=0,"journal open");
    off_t length=lseek(fd,0,SEEK_END); check(length>10 && !ftruncate(fd,length-10) && !fsync(fd),"truncate completed"); close(fd);
    check(plugindb::provisionSqlite(c).ok,"intent-only recovery rejected");
    // Real DDL, unlike DML, invalidates the persisted structural digest.
    { Database db(c.runtime.database); db.exec("CREATE TABLE unexpected(value TEXT)"); }
    check(!plugindb::provisionSqlite(c).ok,"catalog tampering accepted");
    Directory inj; auto injection=config(inj.path);
    replace(injection.schema_json,R"("default":"safe")",R"("default":"'); DROP TABLE plugin_demo_items; --")");
    check(plugindb::provisionSqlite(injection).ok,"quoted injection literal failed");
    { Database db(injection.runtime.database); db.exec("INSERT INTO plugin_demo_items DEFAULT VALUES"); check(db.scalar("SELECT count(*) FROM plugin_demo_items")==1,"literal default executed SQL"); }
    Directory links; auto symlinkConfig=config(links.path);
    check(!symlink(d.path.c_str(),(links.path+"/alias").c_str()),"create directory symlink");
    symlinkConfig.runtime.database=links.path+"/alias/demo.db";
    check(!plugindb::provisionSqlite(symlinkConfig).ok,"directory symlink accepted");
    symlinkConfig=config(links.path);
    check(!symlink(c.runtime.database.c_str(),symlinkConfig.runtime.database.c_str()),"create target symlink");
    check(!plugindb::provisionSqlite(symlinkConfig).ok,"target symlink accepted");
    check(!unlink(symlinkConfig.runtime.database.c_str()),"unlink test symlink");
    // The target-symlink rejection above legitimately creates an empty journal
    // before checking the target. Use a fresh tree so this test reaches the
    // journal O_NOFOLLOW check rather than failing to create its fixture (EEXIST).
    Directory journalLinks; auto journalSymlinkConfig=config(journalLinks.path);
    check(!symlink(journal.c_str(),(journalSymlinkConfig.state_dir+"/sqlite_demo.journal").c_str()),"create journal symlink");
    check(!plugindb::provisionSqlite(journalSymlinkConfig).ok,"journal symlink accepted");
    Directory untracked; auto unknown=config(untracked.path);
    int raw=open(unknown.runtime.database.c_str(),O_CREAT|O_EXCL|O_RDWR,0600); check(raw>=0,"untracked target"); close(raw);
    check(!plugindb::provisionSqlite(unknown).ok,"target without intent accepted");
    check(!lstat(unknown.runtime.database.c_str(),&st),"failure removed existing target");
}
#endif
} // namespace
int main() {
    try {
        planTests();
#if defined(HAVE_SQLITE3) && defined(__linux__)
        integrationTests();
#else
        auto r=plugindb::provisionSqlite(config("/private/test"));
        check(!r.ok && r.needs_admin && r.error.find("unsupported")!=std::string::npos,"unsupported build must fail closed");
#endif
        std::cout << "sqlite_provisioner tests passed\n"; return 0;
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
