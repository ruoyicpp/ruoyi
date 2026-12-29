#include "../database/database_service.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>
// Policy-only tests: deliberately never call probeSource or successful initialization.
// start/bind/denied execute do not connect to any database.
int main() {
    char pattern[] = "/tmp/plugin-database-config-XXXXXX";
    char* temp = mkdtemp(pattern); if (!temp) return 1;
    const std::filesystem::path root(temp), path = root / "database.json";
    auto write = [&](const std::string& value) { std::ofstream f(path); f << value; };
    const auto state = (root / "state").generic_string();
    const auto packages = (root / "packages").generic_string();
    const std::string config = std::string(R"({"version":1,"enabled":true,"state_dir":")") + state + R"(",
      "sources":{"private_pg":{"type":"postgresql","host":"localhost","port":5432,
      "database":"ruoyi_plugin","user":"plugin_{id}","password_env":"TEST_RUNTIME_SECRET",
      "admin_user":"provision_admin","admin_password_env":"TEST_RUNTIME_SECRET","tls":{"required":false}},
      "private_mysql":{"type":"mysql","host":"localhost","port":3306,"database":"plugin_{id}",
      "user":"plugin_{id}","password_env":"TEST_RUNTIME_SECRET","tls":{"required":false}}},
      "defaults":{"postgresql":"private_pg","mysql":"private_mysql"},
      "plugins":{"hello":{"operations":["query"]},
      "legacy":{"source":"private_pg","operations":["query"]},
      "wrong":{"source":"private_mysql","operations":["query"]}}})";
    plugindb::DatabaseService service; std::string error;
    write(config);
    if (!service.load(path.string(), error)) return 1;
    if (!service.validateStateDirectory(packages, error) || !service.start(error)) return 1;
    const std::string manifest = R"({"id":"hello","version":"1.0.0","database":{"required":true,"type":"postgresql"}})";
    if (service.bindPackage("unlicensed", manifest, error)) return 1;
    if (service.bindPackage("wrong", manifest, error)) return 1;
    if (!service.bindPackage("hello", manifest, error)) return 1;
    if (!service.authorized("hello") || service.authorized("unlicensed")) return 1;
    if (service.bindPackage("hello", R"({"version":"1.0.0"})", error)) return 1;
    if (!service.bindPackage("hello", manifest, error)) return 1;
    if (!service.bindPackage("legacy", R"({"version":"1.0.0"})", error)) return 1;
    plugindb::Request request; request.op = "query"; request.statement = "SELECT 1";
    auto result = service.execute("hello", request, false);
    if (result.ok || result.error != "plugin database not initialized") return 1;
    const auto status = service.status("hello");
    if (!status || status->state != "bound" || service.status("missing")) return 1;
    // Failure before credentials/provisioning must leave execution disabled.
    if (service.initializePackage("hello", "{}", R"({"version":"different"})", error)) return 1;
    if (service.execute("hello", request, false).ok || service.status("hello")->state != "failed") return 1;
    for (const auto& safe : {service.safeConfigJson(), service.sourcesJson(), service.statusJson("hello")}) {
        if (safe.find("TEST_RUNTIME_SECRET") != std::string::npos || safe.find("provision_admin") != std::string::npos || safe.find("password") != std::string::npos) return 1;
    }
    service.stop();
    // Invalid reload is atomic and does not erase the existing policy.
    write(R"({"version":1,"enabled":true,"state_dir":"relative","sources":{},"plugins":{}})");
    if (service.load(path.string(), error)) return 1;
    write(std::string(R"({"version":1,"enabled":false,"state_dir":")") + state + R"(","sources":{},"plugins":{},"plugins":{}})");
    if (service.load(path.string(), error)) return 1;
    std::string unknown = config; const auto pos = unknown.find("\"enabled\":true");
    unknown.replace(pos, std::string("\"enabled\":true").size(), "\"enabled\":true,\"unexpected\":1");
    write(unknown); if (service.load(path.string(), error)) return 1;
    write(config); if (!service.load(path.string(), error)) return 1;
    if (service.validateStateDirectory(root.generic_string(), error)) return 1;
    service.clear();
    if (service.enabled() || service.authorized("hello") || service.status("hello")) return 1;
    std::filesystem::remove_all(root);
    std::cout << "database_config_test: PASS\n";
}
