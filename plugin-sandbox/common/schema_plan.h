#pragma once

#include <string>
#include <vector>

namespace supervisor {

struct SchemaPlan {
    std::vector<std::string> statements;
    std::string version;
    std::vector<std::string> tables;
};

// Pure compiler: no database/filesystem access. Each JSON input is <=256 KiB,
// nesting <=32, with duplicate keys rejected (including escaped spellings).
// schema fields: version, tables, migrations (empty only), comment.
// Tables: name, columns, indexes, comment, rls {enabled:true, scope:"own"}.
// Columns: name, type, primary_key, not_null, unique, default, comment.
// Indexes: columns, unique, comment. Names are generated, never supplied as SQL.
// Manifest must contain id, schema_version, tables[], resources.table_count.
// Other manifest metadata belongs to the separate installation gate; this API
// validates only the schema-relevant contract, not signatures or the full manifest.
// Role plugin_{id} and target schema must already exist and be DBA-controlled.
// Plans are for fresh provisioning only, not idempotent upgrades. An executor
// must use a trusted search_path and one transaction, with no plugin-owned schema
// or superuser/BYPASSRLS plugin role. No schema grants or broad sequence grants.
// out is replaced only on success; err is cleared on success.
bool compileSchema(const std::string& schema_raw,
                   const std::string& manifest_raw,
                   const std::string& plugin_id,
                   const std::string& target_schema,
                   SchemaPlan& out, std::string& err);

}  // namespace supervisor
