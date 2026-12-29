#pragma once

#include <memory>
#include <string>
#include <vector>

namespace plugindb {

enum Backend { PostgreSQL, MySQL, MongoDB, SQLite };

struct ConnectionConfig {
    Backend backend;
    std::string host;
    int port;
    std::string database, user, password;
    int timeout_ms = 5000;
    // Breaking change: even local endpoints now require verified TLS and an
    // explicit CA file. Legacy plaintext must explicitly set tls_required=false
    // (service JSON: "tls":{"required":false}); there is no local exemption.
    bool tls_required = true;
    std::string tls_ca_file, tls_cert_file, tls_key_file;
    // Host-only identity, derived from the authenticated plugin binding.
    // Empty is permitted for source probes, never plugin execution.
    std::string plugin_id;
    // MongoDB uses one combined certificate/private-key PEM: set cert_file to
    // that file and leave key_file empty (or set both to the same path).
};

struct Request {
    std::string op, statement;
    std::vector<std::string> params;
    std::string collection;
    std::string document_json = "{}";
};

struct Result {
    bool ok = false;
    int code = 5201;
    std::string error;
    std::string json = "{}";
    // Outcome may be unknown after sending; do not automatically retry.
    bool uncertain = false;
};

// One connection must be exclusively owned/locked by the caller during use.
// SQL dialect, statement policy, table authorization and credential provisioning
// are the caller's responsibility; no SQL rewriting is performed here.
class NativeConnection {
public:
    virtual Result execute(const Request&) = 0;
    virtual ~NativeConnection() = default;
};

std::unique_ptr<NativeConnection> connect(const ConnectionConfig&, std::string& error);
bool driverAvailable(Backend);

} // namespace plugindb
