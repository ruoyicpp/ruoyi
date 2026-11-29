#pragma once

#include "native_driver.h"
#include <cstddef>
#include <string>
#include <vector>

namespace plugindb {

struct ProvisionResult {
    bool ok = false;
    bool needs_admin = false;
    std::string error;
    std::size_t completed_steps = 0;
};

struct ProvisionConfig {
    ConnectionConfig admin;
    ConnectionConfig runtime;
    std::string plugin_id;
    std::string schema_json;
    std::string manifest_json;
    // Trusted host-owned, existing private directory, never a package directory.
    std::string state_dir;
};

struct ProvisionStep {
    // postgresql_schema (one atomic transaction), mysql_database, mysql_table,
    // mysql_index, mongo_collection, mongo_index. No caller-supplied SQL.
    std::string kind;
    std::string name;
    std::string parent;
    std::vector<std::string> statements;
    std::string options_json;
};

struct ProvisionPlan {
    bool ok = false;
    std::string error;
    Backend backend = PostgreSQL;
    std::string plugin_id;
    std::string database;
    std::string source_digest;
    std::string schema_digest;
    std::vector<ProvisionStep> steps;
};

// Pure compiler: no filesystem, environment, network or credential generation.
// PostgreSQL uses compileSchema; the dedicated schema is plugin_{id}.
// MySQL schema: {backend:"mysql",version,tables:[{name,engine:"InnoDB",
// columns:[{name,type,primary_key?,not_null?,unique?,default?}],indexes?:
// [{columns:[name],unique?:bool}]}],migrations?:[]}.
// Mongo schema: {backend:"mongodb",version,collections:[{name,validator?:
// {$jsonSchema:{bsonType:"object",required?:[field],properties?:
// {field:{bsonType:<allowlisted scalar>}},additionalProperties?:bool}},
// indexes?:[{keys:{field:1|-1},unique?:bool}]}],migrations?:[]}.
// Mongo manifest uses tables[]/resources.table_count for collection declarations.
// Names must have plugin_{id}_ prefix. Unknown schema fields are rejected.
ProvisionPlan buildProvisionPlan(const ProvisionConfig&);
// Installation-gate overload: validates documents without connection credentials.
// An empty database selects plugin_{id}; execution still requires full config.
ProvisionPlan buildProvisionPlan(Backend, const std::string& plugin_id,
                                 const std::string& schema_json,
                                 const std::string& manifest_json,
                                 const std::string& database = "");

// Never creates credentials/roles. PG runtime role must already exist, be a
// LOGIN without administrative attributes or role memberships. Existing objects
// without this journal's confirmed fingerprint require manual intervention.
// Journal stores no credentials. POSIX secure journal primitives are required;
// platforms without them fail closed, before connecting or changing a database.
ProvisionResult provision(const ProvisionConfig&);

} // namespace plugindb
