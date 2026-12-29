#include "native_driver.h"
#include "../common/json.h"
#include <sqlite3.h>
#include <filesystem>
#include <chrono>
#include <cstring>
#include <cctype>
#include <memory>
#include <algorithm>
#include <sys/stat.h>
namespace plugindb {
namespace {
using J=ryjson::Value;
Result failure(const char* message,int code=5201){Result r;r.error=message;r.code=code;return r;}
Result okay(J v=J::makeObject()){Result r;r.ok=true;r.code=0;r.json=ryjson::dump(v);return r;}
class SqliteConnection final:public NativeConnection {
    sqlite3* db_; bool transaction_=false;
    std::chrono::steady_clock::time_point deadline_;
    static int progress(void* p){return std::chrono::steady_clock::now()>=static_cast<SqliteConnection*>(p)->deadline_;}
    bool command(const char* sql){return sqlite3_exec(db_,sql,nullptr,nullptr,nullptr)==SQLITE_OK;}
    std::string table_prefix_;
    static int authorize(void* context,int action,const char* table,const char*,const char*,const char*) {
        if (action == SQLITE_READ || action == SQLITE_INSERT || action == SQLITE_UPDATE || action == SQLITE_DELETE) {
            const auto* self = static_cast<SqliteConnection*>(context);
            if (!table || self->table_prefix_.empty() || std::string(table).rfind(self->table_prefix_, 0) != 0)
                return SQLITE_DENY;
        }
        switch(action){
        case SQLITE_ATTACH: case SQLITE_DETACH: case SQLITE_PRAGMA:
        case SQLITE_CREATE_TABLE: case SQLITE_DROP_TABLE: case SQLITE_ALTER_TABLE:
        case SQLITE_CREATE_INDEX: case SQLITE_DROP_INDEX: case SQLITE_CREATE_TRIGGER:
        case SQLITE_DROP_TRIGGER: case SQLITE_CREATE_VIEW: case SQLITE_DROP_VIEW:
        case SQLITE_CREATE_VTABLE: case SQLITE_DROP_VTABLE:
            return SQLITE_DENY;
        default:return SQLITE_OK;
        }
    }
public:
    SqliteConnection(sqlite3* db, const std::string& plugin_id):db_(db),table_prefix_("plugin_"+plugin_id+"_") {
        std::replace(table_prefix_.begin(), table_prefix_.end(), '-', '_');
    }
    ~SqliteConnection() override {sqlite3_close_v2(db_);}
    Result execute(const Request& r) override {
        deadline_=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        sqlite3_progress_handler(db_,1000,&progress,this);
        struct Clear {sqlite3* db;~Clear(){sqlite3_set_authorizer(db,nullptr,nullptr);sqlite3_progress_handler(db,0,nullptr,nullptr);}} clear{db_};
        if(r.op=="begin") {
            if(transaction_)return failure("transaction already active",5102);
            if(!command("BEGIN IMMEDIATE"))return failure("SQLite begin failed");
            transaction_=true;return okay();
        }
        if(r.op=="commit"||r.op=="rollback") {
            if(!transaction_)return failure("no active transaction",5102);
            if(!command(r.op=="commit"?"COMMIT":"ROLLBACK"))return failure("SQLite transaction completion failed");
            transaction_=false;return okay();
        }
        if((r.op!="query"&&r.op!="execute")||r.statement.empty()||r.statement.size()>65536||r.statement.find('\0')!=std::string::npos)
            return failure("invalid SQLite request",5102);
        std::string first;for(char c:r.statement){if(std::isalpha(static_cast<unsigned char>(c)))first+=char(std::toupper(static_cast<unsigned char>(c)));else break;}
        if((r.op=="query"&&first!="SELECT")||(r.op=="execute"&&first!="INSERT"&&first!="UPDATE"&&first!="DELETE"))
            return failure("SQLite statement category rejected",5102);
        sqlite3_set_authorizer(db_,authorize,this);
        sqlite3_stmt* raw=nullptr;const char* tail=nullptr;
        if(sqlite3_prepare_v2(db_,r.statement.c_str(),static_cast<int>(r.statement.size()),&raw,&tail)!=SQLITE_OK||!raw)
            return failure("SQLite prepare failed");
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
        for(;tail&&*tail;++tail)if(!std::isspace(static_cast<unsigned char>(*tail)))return failure("multiple SQLite statements rejected",5102);
        if(sqlite3_bind_parameter_count(raw)!=static_cast<int>(r.params.size()))return failure("SQLite parameter count mismatch",5102);
        for(size_t i=0;i<r.params.size();++i)
            if(r.params[i].size()>1024*1024||sqlite3_bind_text(raw,static_cast<int>(i+1),r.params[i].data(),static_cast<int>(r.params[i].size()),SQLITE_TRANSIENT)!=SQLITE_OK)
                return failure("SQLite parameter rejected",5102);
        const bool query=r.op=="query";
        if(query&&!sqlite3_stmt_readonly(raw))return failure("SQLite query is not read-only",5102);
        // Host-only transaction commands run with the authorizer disabled.
        sqlite3_set_authorizer(db_,nullptr,nullptr);
        const bool wrapped=!query&&!transaction_;
        if(wrapped&&!command("BEGIN IMMEDIATE"))return failure("SQLite write transaction failed");
        sqlite3_set_authorizer(db_,authorize,this);
        J output=J::makeObject(),cols=J::makeArray(),rows=J::makeArray();
        int ncols=sqlite3_column_count(raw),rc=SQLITE_OK;size_t count=0,bytes=0;bool truncated=false;
        if(ncols>1024)return failure("SQLite column limit",5101);
        for(int i=0;i<ncols;++i)cols.arr.push_back(J::makeString(sqlite3_column_name(raw,i)));
        while((rc=sqlite3_step(raw))==SQLITE_ROW) {
            if(++count>1000){truncated=true;break;}
            J row=J::makeArray();
            for(int i=0;i<ncols;++i){
                const int length=sqlite3_column_bytes(raw,i);bytes+=static_cast<size_t>(length);
                if(length>1024*1024||bytes>16*1024*1024){sqlite3_reset(raw);sqlite3_set_authorizer(db_,nullptr,nullptr);if(wrapped||transaction_)command("ROLLBACK");transaction_=false;return failure("SQLite output limit",5101);}
                if(sqlite3_column_type(raw,i)==SQLITE_NULL)row.arr.push_back(J{});
                else {const auto* value=sqlite3_column_text(raw,i);row.arr.push_back(J::makeString(std::string(reinterpret_cast<const char*>(value),static_cast<size_t>(sqlite3_column_bytes(raw,i)))));}
            }
            rows.arr.push_back(std::move(row));
        }
        sqlite3_reset(raw);sqlite3_set_authorizer(db_,nullptr,nullptr);
        if(rc!=SQLITE_DONE&&!truncated){if(wrapped||transaction_)command("ROLLBACK");transaction_=false;return failure("SQLite execution failed");}
        if(!query){
            const int affected=sqlite3_changes(db_);
            if(affected>100){command("ROLLBACK");transaction_=false;return failure("SQLite affected-row limit; rolled back",5203);}
            if(wrapped&&!command("COMMIT")){command("ROLLBACK");return failure("SQLite commit failed");}
            output.set("affected",J::makeNumber(affected));
        } else {output.set("cols",std::move(cols));output.set("rows",std::move(rows));output.set("truncated",J::makeBool(truncated));}
        return okay(std::move(output));
    }
};
}
std::unique_ptr<NativeConnection> connectSqlite(const ConnectionConfig& c,std::string& error){
    namespace fs=std::filesystem;
    try {
        const fs::path path(c.database);
        if(!path.is_absolute()||path.filename().empty()||c.database.find('\0')!=std::string::npos)throw 1;
        for(auto p=path;!p.empty();){if(fs::is_symlink(fs::symlink_status(p)))throw 1;auto parent=p.parent_path();if(parent==p)break;p=parent;}
        struct stat st{};
        // Runtime never creates a DB; provisioning/administrator must create it.
        if(::stat(c.database.c_str(),&st)||!S_ISREG(st.st_mode)||st.st_nlink!=1||(st.st_mode&0007))throw 1;
        sqlite3* db=nullptr;
        if(sqlite3_open_v2(c.database.c_str(),&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_FULLMUTEX,nullptr)!=SQLITE_OK){if(db)sqlite3_close_v2(db);throw 1;}
        sqlite3_extended_result_codes(db,1);sqlite3_busy_timeout(db,std::min(c.timeout_ms,5000));
        sqlite3_enable_load_extension(db,0);
#ifdef SQLITE_DBCONFIG_DEFENSIVE
        sqlite3_db_config(db,SQLITE_DBCONFIG_DEFENSIVE,1,nullptr);
#endif
        sqlite3_limit(db,SQLITE_LIMIT_SQL_LENGTH,65536);sqlite3_limit(db,SQLITE_LIMIT_LENGTH,16*1024*1024);
        error.clear();return std::make_unique<SqliteConnection>(db,c.plugin_id);
    } catch(...) {error="SQLite private database unavailable; pre-provision a private regular file";return nullptr;}
}
} // namespace plugindb
