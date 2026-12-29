#include "../common/database_backend.h"
#include <iostream>
int main() {
    using namespace supervisor;
    std::string error;
    if (!requireImplementedBackend("postgresql", error)) return 1;
    if (!requireImplementedBackend("pg", error)) return 1;
    for (const char* type : {"mysql", "mongodb", "mondb", "", "unknown"})
        if (requireImplementedBackend(type, error) || error.empty()) return 1;
    const auto pg = backendCapabilities(PluginBackend::PostgreSQL);
    const auto mysql = backendCapabilities(PluginBackend::MySQL);
    const auto mongo = backendCapabilities(PluginBackend::MongoDB);
    if (!pg.row_level_security || !pg.transactional_ddl || !pg.sql) return 1;
    if (mysql.row_level_security || mysql.transactional_ddl || mysql.implemented) return 1;
    if (mongo.sql || mongo.row_level_security || mongo.transactional_ddl || !mongo.document_operations || mongo.implemented) return 1;
    std::cout << "database_backend_test: PASS\n";
}
