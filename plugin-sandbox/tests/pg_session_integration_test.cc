// PostgreSQL native-session integration probe. Standalone main, no doctest.
// See the fixture and CMake/CTest integration notes at the end of this file.
#include "../database/native_driver.h"
#include "../common/json.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr const char* kDatabase = "plugin_test";
constexpr const char* kPlugin = "probe_test";
constexpr const char* kUser = "plugin_probe_test";
constexpr const char* kSchema = "plugin_probe_test";

struct ProbeFailure { const char* message; };

void require(bool condition, const char* message) {
    if (!condition) throw ProbeFailure{message};
}

bool testDatabaseName(const std::string& name) {
    return name.compare(0, 4, "test") == 0 ||
        (name.size() >= 5 && name.compare(name.size() - 5, 5, "_test") == 0);
}

bool singleTcpHost(const std::string& host) {
    // Explicit single DNS/IP endpoint only: no sockets, host lists, URI,
    // whitespace, service lookup or libpq conninfo syntax.
    if (host.empty()) return false;
    for (unsigned char ch : host) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == ':'))
            return false;
    }
    return true;
}

int portNumber(const std::string& text) {
    require(!text.empty() && text.size() <= 5, "invalid port configuration");
    unsigned value = 0;
    for (char ch : text) {
        require(ch >= '0' && ch <= '9', "invalid port configuration");
        value = value * 10 + static_cast<unsigned>(ch - '0');
    }
    require(value > 0 && value <= 65535, "invalid port configuration");
    return static_cast<int>(value);
}

using Rows = std::vector<std::vector<std::string>>;
Rows query(plugindb::NativeConnection& connection, const std::string& sql,
           const std::vector<std::string>& params = {}) {
    plugindb::Request request;
    request.op = "query";
    request.statement = sql;
    request.params = params;
    const auto result = connection.execute(request);
    // Never include native errors, SQL results, endpoint values or credentials
    // in diagnostics, including exception paths.
    require(result.ok, "query failed (details suppressed)");
    ryjson::Value root;
    require(ryjson::parse(result.json, root), "invalid query result JSON");
    const auto* rows = root.find("rows");
    const auto* truncated = root.find("truncated");
    require(root.isObject() && rows && rows->isArray() && truncated &&
            truncated->type == ryjson::Value::Type::Bool && !truncated->b,
            "invalid or truncated query result");
    Rows values;
    for (const auto& row : rows->arr) {
        require(row.isArray(), "invalid query row");
        std::vector<std::string> cells;
        for (const auto& cell : row.arr) {
            require(cell.isString(), "unexpected null or non-string cell");
            cells.push_back(cell.str);
        }
        values.push_back(std::move(cells));
    }
    return values;
}

void binding(plugindb::NativeConnection& connection) {
    const auto rows = query(connection,
        "SELECT current_database(), session_user::text, current_user::text, "
        "current_setting('app.plugin_id'), current_setting('search_path'), current_schema()");
    const Rows expected{{kDatabase, kUser, kUser, kPlugin,
                         "\"plugin_probe_test\",pg_catalog", kSchema}};
    require(rows == expected, "session identity/search_path binding mismatch");
}

void transaction(plugindb::NativeConnection& connection, const char* op) {
    plugindb::Request request;
    request.op = op;
    require(connection.execute(request).ok, "transaction control failed (details suppressed)");
}

void fixture(plugindb::NativeConnection& connection) {
    // Do not add a self filter here: the database must enforce isolation.
    const auto rows = query(connection,
        "SELECT plugin_id, marker FROM plugin_probe_test_rows ORDER BY marker");
    require(rows == Rows{{kPlugin, "self_fixture_v1"}},
            "RLS fixture missing, unexpected rows visible, or isolation failed");
    require(query(connection,
        "SELECT plugin_id, marker FROM plugin_probe_test_rows WHERE plugin_id = $1",
        {"other_probe_test"}).empty(), "foreign fixture visible through RLS");
    require(query(connection,
        "SELECT c.relrowsecurity::text, c.relforcerowsecurity::text, "
        "(pg_catalog.pg_get_userbyid(c.relowner) <> current_user)::text "
        "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname='plugin_probe_test' AND c.relname='plugin_probe_test_rows'") ==
        Rows{{"true", "true", "true"}}, "fixture must have forced RLS and a separate owner");
}

int run() {
    const char* names[] = {"PLUGIN_TEST_PG_HOST", "PLUGIN_TEST_PG_PORT", "PLUGIN_TEST_PG_DB",
                          "PLUGIN_TEST_PG_USER", "PLUGIN_TEST_PG_PASSWORD", "PLUGIN_TEST_PG_CA"};
    std::vector<std::string> values;
    bool missing = false;
    for (const char* name : names) {
        const char* value = std::getenv(name);
        if (!value || !*value) missing = true;
        values.emplace_back(value ? value : "");
    }
    if (missing) {
        std::cout << "SKIP: set all six PLUGIN_TEST_PG_HOST/PORT/DB/USER/PASSWORD/CA variables\n";
        return 77;
    }

    require(singleTcpHost(values[0]), "explicit single TCP endpoint required");
    require(testDatabaseName(values[2]), "database must have test prefix or _test suffix");
    // Deliberately stronger than the general test-name rule. No production DB,
    // arbitrary plugin identity or administrative runtime account is accepted.
    require(values[2] == kDatabase, "only the dedicated plugin_test database is permitted");
    require(values[3] == kUser, "only the fixed non-administrative runtime user is permitted");
    plugindb::ConnectionConfig config{};
    config.backend = plugindb::PostgreSQL;
    config.host = values[0];
    config.port = portNumber(values[1]);
    config.database = values[2];
    config.user = values[3];
    config.password = values[4];
    config.tls_ca_file = values[5];
    config.tls_required = true;
    config.plugin_id = kPlugin;
    config.timeout_ms = 5000;
    if (!plugindb::driverAvailable(plugindb::PostgreSQL)) {
        std::cout << "SKIP: native PostgreSQL driver unavailable\n";
        return 77;
    }

    std::string suppressedError;
    auto connection = plugindb::connect(config, suppressedError);
    require(static_cast<bool>(connection), "runtime connection failed (details suppressed)");
    binding(*connection);
    fixture(*connection);
    transaction(*connection, "begin");
    binding(*connection);
    fixture(*connection);
    transaction(*connection, "rollback");
    binding(*connection);
    fixture(*connection);

    // Keep a known-working user/password/endpoint. Only alter plugin_id, so a
    // mere authentication failure cannot masquerade as identity enforcement.
    // The driver may make a real authenticated connection before rejecting it.
    auto wrong = config;
    wrong.plugin_id = "other_probe_test";
    auto rejected = plugindb::connect(wrong, suppressedError);
    require(!rejected, "mismatched runtime user/plugin identity was accepted");
    wrong.plugin_id = "Probe_test";
    rejected = plugindb::connect(wrong, suppressedError);
    require(!rejected, "invalid runtime plugin identity was accepted");
    std::cout << "PASS: PostgreSQL session binding, read-only fixture RLS, rollback and identity rejection\n";
    return 0;
}
} // namespace

int main() {
    try {
        return run();
    } catch (const ProbeFailure& error) {
        // Only our fixed diagnostic literals reach this handler. Native or
        // library exception messages are suppressed by the catch-all below.
        std::cerr << "FAIL: " << error.message << '\n';
    } catch (...) {
        std::cerr << "FAIL: unexpected exception (details suppressed)\n";
    }
    return 1;
}

/*
MANUAL FIXTURE / SAFETY CONTRACT (Devin; never executed by this test)
=================================================================
This executable performs SELECT plus BEGIN/ROLLBACK only. No admin variables,
provision(), schema execution, CREATE/DROP, INSERT/UPDATE/DELETE or business data.
A successful result assumes BOTH fixture rows below were installed beforehand;
the runtime user intentionally cannot prove the hidden foreign row exists.
Missing configuration => exit 77, not PASS. Invalid configured endpoint/DB/user,
connection errors, missing fixtures or failed assertions => exit 1.

Only run against a disposable, isolated, TLS-enabled PostgreSQL cluster with an
ALREADY CREATED database named EXACTLY plugin_test. A test-looking name is not
proof of isolation: the operator must verify host, port, CA and database first.
NEVER run fixture SQL on production or a shared cluster. Fixture SQL is MUTATING
setup: creates a role/schema/table and inserts data; this is potentially
DESTRUCTIVE to a wrongly selected environment. No automatic cleanup/reset or
DROP is supplied. It is fresh-install-only; existing objects cause failure.

Use psql -X -v ON_ERROR_STOP=1 with verify-full TLS and explicit endpoint/CA.
Installation credentials MUST be separate from runtime plugin_probe_test.
The installation owner is a trusted, non-superuser test provisioning account
with CREATEROLE and CREATE on plugin_test; it owns schema/table. The runtime
account must have NO role memberships and no administrative flags. Use an
isolated cluster where public/default privileges and PUBLIC role grants do not
give runtime DDL or access to unrelated schemas. Do not grant the installer role
to runtime. The following is manual SQL, not a shell command; no password belongs
in this file. Review first, then execute as that installation owner in plugin_test.

BEGIN;
DO $guard$
BEGIN
  IF current_database() <> 'plugin_test' THEN
    RAISE EXCEPTION 'fixture allowed only in plugin_test';
  END IF;
  IF current_user = 'plugin_probe_test' OR EXISTS (
      SELECT 1 FROM pg_catalog.pg_roles WHERE rolname=current_user AND rolsuper) THEN
    RAISE EXCEPTION 'use a separate non-superuser installation owner';
  END IF;
END
$guard$;
CREATE ROLE plugin_probe_test LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE
  NOINHERIT NOREPLICATION NOBYPASSRLS;
GRANT CONNECT ON DATABASE plugin_test TO plugin_probe_test;
CREATE SCHEMA plugin_probe_test;
REVOKE ALL ON SCHEMA plugin_probe_test FROM PUBLIC;
GRANT USAGE ON SCHEMA plugin_probe_test TO plugin_probe_test;
CREATE TABLE plugin_probe_test.plugin_probe_test_rows (
  plugin_id text NOT NULL DEFAULT current_setting('app.plugin_id'),
  marker text NOT NULL PRIMARY KEY
);
REVOKE ALL ON plugin_probe_test.plugin_probe_test_rows FROM PUBLIC;
-- Seed both identities BEFORE enabling RLS, as the separate table owner.
INSERT INTO plugin_probe_test.plugin_probe_test_rows(plugin_id, marker) VALUES
  ('probe_test', 'self_fixture_v1'), ('other_probe_test', 'foreign_fixture_v1');
ALTER TABLE plugin_probe_test.plugin_probe_test_rows ENABLE ROW LEVEL SECURITY;
ALTER TABLE plugin_probe_test.plugin_probe_test_rows FORCE ROW LEVEL SECURITY;
CREATE POLICY plugin_probe_test_own ON plugin_probe_test.plugin_probe_test_rows
  FOR ALL TO plugin_probe_test
  USING (plugin_id = current_setting('app.plugin_id'))
  WITH CHECK (plugin_id = current_setting('app.plugin_id'));
GRANT SELECT ON plugin_probe_test.plugin_probe_test_rows TO plugin_probe_test;
COMMIT;

Then, in the SAME trusted psql session, use the interactive psql command
  \password plugin_probe_test
Choose a unique disposable password and supply it only through the runtime
PLUGIN_TEST_PG_PASSWORD environment variable, never command-line arguments/logs.
The table grants SELECT only; do not grant runtime INSERT/UPDATE/DELETE/DDL.
The plugin_id default matches schema_plan's current_setting('app.plugin_id')
contract. Runtime exercises native_driver directly, not provisioning/install APIs.

CMAKE INTEGRATION (instructions only; no build or execution performed here)
========================================================================
Once this source is placed in plugin-sandbox/tests beside the existing module,
add the following INSIDE the existing standalone test block of
plugin-sandbox/CMakeLists.txt (do not link the doctest test_main.cc):

  add_executable(pg_session_integration_test tests/pg_session_integration_test.cc)
  target_link_libraries(pg_session_integration_test PRIVATE ruoyi_plugin_database_native)
  add_test(NAME pg_session_integration_test COMMAND pg_session_integration_test)
  set_tests_properties(pg_session_integration_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 90 LABELS "integration;postgresql;manual-fixture")

Later, in the integrated Linux checkout, operator commands are:
  cmake -S plugin-sandbox -B build-pg-probe -DRUOYI_SANDBOX_BUILD_TESTS=ON \
    -DPLUGINDB_ENABLE_POSTGRESQL=ON -DPLUGINDB_ENABLE_MYSQL=OFF \
    -DPLUGINDB_ENABLE_MONGODB=OFF
  cmake --build build-pg-probe --target pg_session_integration_test
  ctest --test-dir build-pg-probe -R '^pg_session_integration_test$' --output-on-failure

libpq development files/pkg-config and the module's existing OpenSSL/Threads
requirements must be installed. Set all six PLUGIN_TEST_PG_* variables explicitly:
HOST = verified single DNS name/IP (must match server TLS certificate),
PORT = explicit numeric TCP port, DB = plugin_test, USER = plugin_probe_test,
PASSWORD = the interactive fixture password, CA = trusted readable CA file.
There are no localhost/default-user/PGDATABASE fallbacks in this test config.
CTest reports exit 77 as SKIPPED, never as a successful integration assertion.
*/
