#pragma once
#include <string>
namespace supervisor {
enum class PluginBackend { PostgreSQL, MySQL, MongoDB, Invalid };
inline PluginBackend parsePluginBackend(const std::string& name) {
    if (name == "postgresql" || name == "pg") return PluginBackend::PostgreSQL;
    if (name == "mysql") return PluginBackend::MySQL;
    if (name == "mongodb") return PluginBackend::MongoDB;
    return PluginBackend::Invalid;
}
struct BackendCapabilities {
    bool sql;
    bool row_level_security;
    bool transactional_ddl;
    bool document_operations;
    bool implemented;
};
inline BackendCapabilities backendCapabilities(PluginBackend backend) {
    switch (backend) {
        case PluginBackend::PostgreSQL: return {true, true, true, false, true};
        // Declared protocol boundaries, NOT installed native drivers.
        case PluginBackend::MySQL: return {true, false, false, false, false};
        case PluginBackend::MongoDB: return {false, false, false, true, false};
        default: return {false, false, false, false, false};
    }
}
inline bool requireImplementedBackend(const std::string& name, std::string& error) {
    const auto backend = parsePluginBackend(name);
    if (backend == PluginBackend::Invalid) { error = "5204 unsupported plugin database backend"; return false; }
    if (!backendCapabilities(backend).implemented) {
        error = "5204 selected native plugin database driver is not implemented"; return false;
    }
    error.clear(); return true;
}
} // namespace supervisor
