#include "../common/schema_plan.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {
void check(bool ok, const std::string& label) {
    if (!ok) { std::cerr << "FAIL: " << label << '\n'; std::exit(1); }
}
std::string replace(std::string s, const std::string& from, const std::string& to) {
    const auto p = s.find(from);
    check(p != std::string::npos, "test replacement found");
    s.replace(p, from.size(), to);
    return s;
}
const std::string manifest = R"({"id":"demo-x","schema_version":"1","tables":["plugin_demo-x_items"],"resources":{"table_count":1}})";
const std::string schema = R"SCHEMA({"version":"1","comment":"metadata only","tables":[{"name":"plugin_demo-x_items","comment":"items","columns":[{"name":"id","type":"bigserial","primary_key":true},{"name":"title","type":"varchar(128)","not_null":true,"default":"O'Reilly\\'; DROP TABLE victim;--"},{"name":"amount","type":"numeric(12,2)","default":1.25},{"name":"active","type":"boolean","default":true},{"name":"created_at","type":"timestamptz","default":{"function":"now"}},{"name":"extra","type":"jsonb","default":null}],"indexes":[{"columns":["title"],"unique":true}],"rls":{"enabled":true,"scope":"own"}}],"migrations":[]})SCHEMA";
void reject(const std::string& s, const std::string& m, const std::string& label,
            const std::string& id = "demo-x", const std::string& target = "tenant_data",
            const std::string& error_part = "") {
    supervisor::SchemaPlan plan;
    plan.statements = {"unchanged SQL"}; plan.version = "unchanged version"; plan.tables = {"unchanged table"};
    std::string err;
    check(!supervisor::compileSchema(s, m, id, target, plan, err), label + " rejected");
    check(!err.empty() && (error_part.empty() || err.find(error_part) != std::string::npos), label + " diagnostic");
    check(plan.statements == std::vector<std::string>{"unchanged SQL"} && plan.version == "unchanged version" && plan.tables == std::vector<std::string>{"unchanged table"}, label + " output unchanged");
}
} // namespace

// Self-contained main; link with common/schema_plan.cc and the existing json.h.
// Deliberately not wired into a build system by this change.
int main() {
    supervisor::SchemaPlan plan;
    std::string err = "old error";
    check(supervisor::compileSchema(schema, manifest, "demo-x", "tenant_data", plan, err), "normal plan: " + err);
    check(err.empty() && plan.version == "1" && plan.tables == std::vector<std::string>{"plugin_demo-x_items"}, "normal metadata");
    std::string sql;
    for (const auto& stmt : plan.statements) sql += stmt + "\n";
    for (const auto& part : {"CREATE TABLE \"tenant_data\".\"plugin_demo-x_items\"", "ENABLE ROW LEVEL SECURITY", "FORCE ROW LEVEL SECURITY", "USING (\"plugin_id\" = ", "WITH CHECK (\"plugin_id\" = ", "TO \"plugin_demo-x\"", "GRANT USAGE, SELECT ON SEQUENCE \"tenant_data\".", "\"pg_catalog\".\"now\"()", "DEFAULT TRUE", "DEFAULT NULL", "E'O''Reilly"}) check(sql.find(part) != std::string::npos, part);
    check(sql.find("ALL SEQUENCES") == std::string::npos && sql.find("GRANT ALL") == std::string::npos, "no broad grants");
    for (const std::string& type : {"varchar(1)", "varchar(4096)", "numeric(1,0)", "numeric(38,38)", "text", "double precision"}) {
        check(supervisor::compileSchema(replace(schema, "varchar(128)", type), manifest, "demo-x", "tenant_data", plan, err), "safe type " + type);
    }
    for (const std::string& type : {"varchar(0)", "varchar(4097)", "varchar(1);DROP TABLE x;--", "varchar(12junk)", "numeric(39,0)", "numeric(2,3)", "numeric(2,0);SELECT(1)", "numeric(1+1,0)", "text[]", "public.text", "TEXT", "varchar"}) reject(replace(schema, "varchar(128)", type), manifest, "type " + type);
    reject(replace(schema, "\"version\":\"1\"", "\"version\":\"1\",\"backend\":\"mysql\""), manifest, "mysql not passed to PG compiler");
    reject(replace(schema, "\"version\":\"1\"", "\"version\":\"1\",\"backend\":\"mongodb\""), manifest, "mongodb not passed to PG compiler");
    reject(schema, manifest, "plugin identifier injection", "demo-x;--");
    reject(schema, manifest, "schema identifier injection", "demo-x", "tenant\";--");
    reject(schema, manifest, "schema uppercase", "demo-x", "Tenant");
    reject(replace(schema, "plugin_demo-x_items", "plugin_demo-x_items;--"), manifest, "table injection");
    reject(replace(schema, "\"title\"", "\"title;--\""), manifest, "column injection");
    reject(replace(schema, "\"title\"", "\"plugin_id\""), manifest, "reserved column");
    reject(replace(schema, "\"title\"", "\"id\""), manifest, "duplicate column");
    reject(replace(schema, "\"not_null\":true", "\"not_null\":1"), manifest, "strict bool");
    reject(replace(schema, "\"unique\":true", "\"unique\":\"true\""), manifest, "strict index bool");
    reject(replace(schema, "\"not_null\":true", "\"not_null\":true,\"primary_key\":true"), manifest, "multiple pk");
    reject(replace(schema, "\"columns\":[\"title\"]", "\"columns\":[\"missing\"]"), manifest, "missing indexed column");
    reject(replace(schema, "\"columns\":[\"title\"]", "\"columns\":[\"title\",\"title\"]"), manifest, "duplicate indexed column");
    reject(replace(schema, "\"function\":\"now\"", "\"function\":\"now();DROP TABLE x;--\""), manifest, "default function injection");
    reject(replace(schema, "\"type\":\"timestamptz\"", "\"type\":\"text\""), manifest, "function type restriction");
    reject(replace(schema, "\"function\":\"now\"", "\"function\":\"now\",\"sql\":\"evil\""), manifest, "function unknown key");
    reject(replace(schema, "\"default\":true", "\"default\":[]"), manifest, "default array");
    reject(replace(schema, "\"default\":1.25", "\"default\":1e9999"), manifest, "nonfinite default");
    reject(replace(schema, "\"default\":1.25", "\"default\":01"), manifest, "strict JSON number");
    reject(replace(schema, "\"default\":1.25", "\"default\":1."), manifest, "strict JSON fraction");
    reject(replace(schema, "\"default\":1.25", "\"default\":\"\\u0000\""), manifest, "NUL default");
    reject(replace(schema, "\"default\":1.25", "\"default\":\"\\ud800\""), manifest, "lone surrogate");
    reject(replace(schema, "\"version\":\"1\"", "\"version\":\"1\",\"version\":\"1\""), manifest, "duplicate schema key");
    reject(replace(schema, "\"not_null\":true", "\"not_null\":true,\"not_\\u006eull\":true"), manifest, "escaped nested duplicate");
    reject(schema, replace(manifest, "\"table_count\":1", "\"table_count\":1,\"table_count\":1"), "duplicate manifest key");
    for (const std::string& count : {"1.0", "1e0", "-0", "-1", "1.5", "9", "true", "\"1\""}) reject(schema, replace(manifest, "\"table_count\":1", "\"table_count\":" + count), "table_count " + count);
    reject(schema, replace(manifest, "plugin_demo-x_items", "plugin_demo-x_other"), "manifest table mismatch");
    reject(schema, replace(manifest, "\"schema_version\":\"1\"", "\"schema_version\":\"0\""), "manifest version mismatch");
    reject(schema, replace(manifest, "\"id\":\"demo-x\"", "\"id\":\"other\""), "manifest id mismatch");
    reject(replace(schema, "\"comment\":\"metadata only\"", "\"unknown\":true"), manifest, "unknown schema field");
    reject(replace(schema, "\"not_null\":true", "\"nullable\":true"), manifest, "unknown column field");
    reject(replace(schema, "\"enabled\":true", "\"enabled\":false"), manifest, "cannot disable RLS");
    reject(replace(schema, "\"scope\":\"own\"", "\"scope\":\"shared\""), manifest, "shared", "demo-x", "tenant_data", "DBA");
    reject(replace(schema, "\"migrations\":[]", "\"migrations\":[{\"add_columns\":[]}]"), manifest, "migrations", "demo-x", "tenant_data", "manual approval");
    reject(std::string(256 * 1024 + 1, ' '), manifest, "schema size");
    reject(schema, std::string(256 * 1024 + 1, ' '), "manifest size");
    reject(std::string(33, '[') + "0" + std::string(33, ']'), manifest, "depth bound", "demo-x", "tenant_data", "nesting");
    std::string nested = "0";
    for (int i = 0; i < 31; ++i) nested = "[" + nested + "]";
    const std::string at_limit = replace(manifest, "\"id\":", "\"metadata\":" + nested + ",\"id\":");
    check(supervisor::compileSchema(schema, at_limit, "demo-x", "tenant_data", plan, err), "depth 32 accepted");
    const std::string empty_manifest = R"({"id":"demo-x","schema_version":"0","tables":[],"resources":{"table_count":0}})";
    check(supervisor::compileSchema(R"({"version":"0","tables":[]})", empty_manifest, "demo-x", "tenant_data", plan, err) && plan.statements.empty() && plan.tables.empty(), "zero table plan");
    const auto string_now = replace(schema, "{\"function\":\"now\"}", "\"now()\"");
    check(supervisor::compileSchema(string_now, manifest, "demo-x", "tenant_data", plan, err), "string default accepted as literal");
    sql.clear(); for (const auto& stmt : plan.statements) sql += stmt;
    check(sql.find("DEFAULT E'now()'") != std::string::npos, "string default never raw SQL");
    // Resource boundaries, including host-added plugin_id (not counted as a user column).
    const std::string table_head = R"({"version":"1","tables":[{"name":"plugin_demo-x_items","columns":[)";
    std::string many_columns;
    for (int i = 0; i < 128; ++i) {
        if (i) many_columns += ",";
        many_columns += "{\"name\":\"c" + std::to_string(i) + "\",\"type\":\"integer\"}";
    }
    check(supervisor::compileSchema(table_head + many_columns + "]}]}", manifest, "demo-x", "tenant_data", plan, err), "128 columns accepted");
    reject(table_head + many_columns + R"(,{"name":"overflow","type":"text"}]}]})", manifest, "129 columns rejected");
    std::string many_indexes;
    for (int i = 0; i < 16; ++i) {
        if (i) many_indexes += ",";
        many_indexes += R"({"columns":["c0"]})";
    }
    const std::string index_head = table_head + R"({"name":"c0","type":"integer"}],"indexes":[)";
    check(supervisor::compileSchema(index_head + many_indexes + "]}]}", manifest, "demo-x", "tenant_data", plan, err), "16 indexes accepted");
    reject(index_head + many_indexes + R"(,{"columns":["c0"]}]}]})", manifest, "17 indexes rejected");
    const std::string long_table = "plugin_demo-x_" + std::string(50, 'a');
    check(long_table.size() == 64, "long table fixture");
    reject(replace(schema, "plugin_demo-x_items", long_table), replace(manifest, "plugin_demo-x_items", long_table), "table byte length");
    reject(schema, replace(manifest, "[\"plugin_demo-x_items\"]", "[\"plugin_demo-x_items\",\"plugin_demo-x_items\"]"), "manifest duplicate set member");
    std::string table_set, manifest_set;
    for (int i = 0; i < 8; ++i) {
        if (i) { table_set += ","; manifest_set += ","; }
        const std::string tn = "plugin_demo-x_t" + std::to_string(i);
        table_set += "{\"name\":\"" + tn + "\",\"columns\":[{\"name\":\"id\",\"type\":\"integer\"}]}";
        manifest_set += "\"" + tn + "\"";
    }
    const std::string eight_schema = "{\"version\":\"1\",\"tables\":[" + table_set + "]}";
    const std::string eight_manifest = "{\"id\":\"demo-x\",\"schema_version\":\"1\",\"tables\":[" + manifest_set + "],\"resources\":{\"table_count\":8}}";
    check(supervisor::compileSchema(eight_schema, eight_manifest, "demo-x", "tenant_data", plan, err) && plan.tables.size() == 8, "eight table boundary");
    std::cout << "schema_plan_test passed\n";
    return 0;
}
