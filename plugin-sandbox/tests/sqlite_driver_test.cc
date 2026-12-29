#include "../database/native_driver.h"
#include <sqlite3.h>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>
#include <iostream>
int main(){
 char pattern[]="/tmp/plugin-sqlite-XXXXXX";char* d=mkdtemp(pattern);if(!d)return 1;
 const auto file=std::filesystem::path(d)/"hello.db";
 sqlite3* db=nullptr;
 if(sqlite3_open(file.c_str(),&db)!=SQLITE_OK)return 1;
 if(sqlite3_exec(db,"CREATE TABLE plugin_hello_items(id INTEGER PRIMARY KEY,name TEXT)",nullptr,nullptr,nullptr)!=SQLITE_OK)return 1;
 sqlite3_close(db);chmod(file.c_str(),0600);
 plugindb::ConnectionConfig c{};c.backend=plugindb::SQLite;c.database=file.string();c.timeout_ms=1000;c.plugin_id="hello";
 std::string error;auto connection=plugindb::connect(c,error);if(!connection)return 1;
 plugindb::Request r;r.op="execute";r.statement="INSERT INTO plugin_hello_items(name) VALUES(?)";r.params={"test"};
 bool ok=connection->execute(r).ok;
 r.op="query";r.statement="SELECT name FROM plugin_hello_items WHERE name=?";
 auto result=connection->execute(r);ok=ok&&result.ok&&result.json.find("test")!=std::string::npos;
 r.op="query";r.statement="SELECT 1; ATTACH '/tmp/other' AS other";r.params.clear();ok=ok&&!connection->execute(r).ok;
 r.op="execute";r.statement="DROP TABLE plugin_hello_items";ok=ok&&!connection->execute(r).ok;
 connection.reset();std::filesystem::remove_all(d);std::cout<<(ok?"PASS\n":"FAIL\n");return ok?0:1;
}
