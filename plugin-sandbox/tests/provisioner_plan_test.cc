#include "../database/provisioner.h"
#include "../common/json.h"
#include <cassert>
#include <string>

using namespace plugindb;
namespace {
const std::string manifest=R"({"id":"demo","schema_version":"1","tables":["plugin_demo_items"],"resources":{"table_count":1}})";
const std::string pg=R"({"version":"1","backend":"postgresql","tables":[{"name":"plugin_demo_items","columns":[{"name":"id","type":"bigserial","primary_key":true},{"name":"label","type":"text"}],"indexes":[{"columns":["label"]}]}]})";
const std::string my=R"MYSQL({"version":"1","backend":"mysql","tables":[{"name":"plugin_demo_items","engine":"InnoDB","columns":[{"name":"id","type":"bigint","primary_key":true},{"name":"label","type":"varchar(128)","default":"safe'quoted"}],"indexes":[{"columns":["label"],"unique":true}]}]})MYSQL";
const std::string mongo=R"({"version":"1","backend":"mongodb","collections":[{"name":"plugin_demo_items","validator":{"$jsonSchema":{"bsonType":"object","required":["label"],"properties":{"label":{"bsonType":"string"}}}},"indexes":[{"keys":{"label":1},"unique":true}]}]})";
std::string changed(const std::string& raw,const std::string& from,const std::string& to) {
    auto at=raw.find(from); assert(at!=std::string::npos); std::string s=raw; s.replace(at,from.size(),to); return s;
}
void rejected(Backend b,const std::string& s,const std::string& m=manifest,const std::string& id="demo") {
    auto p=buildProvisionPlan(b,id,s,m); assert(!p.ok); assert(!p.error.empty()); assert(p.steps.empty());
}
ProvisionConfig config(Backend b,const std::string& schema) {
    ProvisionConfig c; c.plugin_id="demo"; c.schema_json=schema; c.manifest_json=manifest;
    c.admin.backend=c.runtime.backend=b; c.admin.host=c.runtime.host="localhost";
    c.admin.port=c.runtime.port=b==PostgreSQL?5432:b==MySQL?3306:27017;
    c.admin.database=c.runtime.database="plugin_demo";
    c.admin.user="db_owner"; c.runtime.user="plugin_demo"; return c;
}
}
int main() {
    const auto p=buildProvisionPlan(PostgreSQL,"demo",pg,manifest);
    assert(p.ok&&p.steps.size()==1&&p.steps[0].kind=="postgresql_schema");
    std::string sql; for(const auto& s:p.steps[0].statements)sql+=s;
    assert(sql.find("CREATE SCHEMA \"plugin_demo\"")!=std::string::npos);
    assert(sql.find("CREATE TABLE")!=std::string::npos);
    assert(sql.find("CREATE INDEX")!=std::string::npos);
    assert(sql.find("FORCE ROW LEVEL SECURITY")!=std::string::npos);
    assert(sql.find("CREATE POLICY")!=std::string::npos);
    assert(sql.find("GRANT SELECT, INSERT, UPDATE, DELETE")!=std::string::npos);
    assert(sql.find("IF NOT EXISTS")==std::string::npos);
    assert(p.schema_digest.size()==64&&p.source_digest.size()==64);
    assert(buildProvisionPlan(PostgreSQL,"demo",pg,manifest).schema_digest==p.schema_digest);
    auto old=changed(pg,"\"backend\":\"postgresql\",","");
    assert(buildProvisionPlan(PostgreSQL,"demo",old,manifest).ok);
    rejected(PostgreSQL,changed(pg,"bigserial","bigint); DROP TABLE public.users; --"));
    rejected(PostgreSQL,pg,manifest,"../demo");
    rejected(PostgreSQL,pg,changed(manifest,"\"id\":\"demo\"","\"id\":\"other\""));
    rejected(PostgreSQL,pg,changed(manifest,"\"resources\"","\"shared_tables\":[\"users\"],\"resources\""));
    auto m=buildProvisionPlan(MySQL,"demo",my,manifest); assert(m.ok&&m.steps.size()==2);
    assert(m.steps[0].kind=="mysql_database"&&m.steps[1].kind=="mysql_table");
    assert(m.steps[1].statements[0].find("ENGINE=InnoDB")!=std::string::npos);
    assert(m.steps[1].statements[0].find("safe''quoted")!=std::string::npos);
    assert(m.steps[1].statements[0].find("UNIQUE INDEX")!=std::string::npos);
    rejected(MySQL,changed(my,"InnoDB","MyISAM"));
    rejected(MySQL,changed(my,"bigint","bigint;SELECT SLEEP(9)"));
    rejected(MySQL,changed(my,"\"safe'quoted\"","{\"function\":\"now\"}"));
    rejected(MySQL,changed(my,"\"safe'quoted\"","\"unsafe\\\\value\""));
    rejected(MySQL,changed(my,"\"version\":\"1\"","\"version\":\"1\",\"migrations\":[\"DROP DATABASE other\"]"));
    rejected(MySQL,changed(my,"\"backend\":\"mysql\"","\"backend\":\"mysql\",\"sql\":\"DROP DATABASE other\""));
    rejected(MySQL,changed(my,"\"engine\":\"InnoDB\"","\"engine\":\"InnoDB\",\"engine\":\"MyISAM\""));
    rejected(MySQL,changed(my,"\"version\":\"1\"","\"version\":01"));
    rejected(MySQL,changed(my,"\"plugin_demo_items\"","\"users\""));
    assert(!buildProvisionPlan(MySQL,"demo",my,manifest,"shared").ok);
    assert(!buildProvisionPlan(MySQL,"demo",my,changed(manifest,"\"resources\"","\"database\":{\"type\":\"mongodb\"},\"resources\"")).ok);
    auto n=buildProvisionPlan(MongoDB,"demo",mongo,manifest); assert(n.ok&&n.steps.size()==1);
    ryjson::Value payload; assert(ryjson::parse(n.steps[0].options_json,payload));
    assert(payload.find("options")&&payload.find("indexes")&&payload.find("indexes")->arr.size()==1);
    rejected(MongoDB,changed(mongo,"\"keys\":{\"label\":1}","\"keys\":{\"label\":\"text\"}"));
    rejected(MongoDB,changed(mongo,"\"bsonType\":\"string\"","\"bsonType\":\"javascript\""));
    rejected(MongoDB,changed(mongo,"\"validator\":{","\"validator\":{\"$where\":\"evil()\","));
    rejected(MongoDB,changed(mongo,"\"version\":\"1\"","\"version\":\"1\",\"command\":{\"dropDatabase\":1}"));
    rejected(MongoDB,changed(mongo,"\"keys\":{\"label\":1}","\"keys\":{\"label\":1},\"partialFilterExpression\":{\"$where\":\"evil()\"}"));
    rejected(MongoDB,changed(mongo,"\"label\":1","\"label\":1e999"));
    auto c=config(MySQL,my); const auto first=buildProvisionPlan(c); assert(first.ok);
    c.admin.password="not-journaled-admin-secret"; c.runtime.password="not-journaled-runtime-secret";
    auto second=buildProvisionPlan(c); assert(second.ok&&first.source_digest==second.source_digest&&first.schema_digest==second.schema_digest);
    c.runtime.user="central_runtime"; assert(buildProvisionPlan(c).ok);
    c=config(MongoDB,mongo); c.runtime.user="central_runtime"; assert(buildProvisionPlan(c).ok);
    c=config(PostgreSQL,pg); c.runtime.user="central_runtime"; assert(!buildProvisionPlan(c).ok);
    c=config(MySQL,my); c.runtime.host="different"; assert(!buildProvisionPlan(c).ok);
    c=config(MySQL,my); c.schema_json+=" "; assert(buildProvisionPlan(c).schema_digest!=first.schema_digest);
    // No provision() calls: these are pure plan tests and must never contact DB.
    return 0;
}
