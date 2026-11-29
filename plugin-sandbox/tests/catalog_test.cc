// Standalone assertions; link plugin_catalog.cc and the existing install_gate.cc.
// No Drogon or JsonCpp dependencies. Signed fixtures are inert text, never dlopen'd.
#include "../supervisor/plugin_catalog.h"
#include "../common/hmac.h"
#include "signed_fixture.h"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

using namespace supervisor;

namespace {
std::string manifest(const std::string& routes) {
    return "{\"id\":\"hello\",\"routes\":" + routes + "}";
}
CatalogPlugin accept(const std::string& routes) {
    CatalogPlugin p;
    std::string error;
    assert(PluginCatalog::parseManifest(manifest(routes), "hello", p, error));
    assert(error.empty());
    assert(p.state == CatalogState::Staged);
    return p;
}
void rejectRaw(const std::string& raw, const std::string& id = "hello") {
    CatalogPlugin p;
    p.id = "unchanged";
    std::string error;
    assert(!PluginCatalog::parseManifest(raw, id, p, error));
    assert(!error.empty());
    assert(p.id == "unchanged");
}
void reject(const std::string& routes) { rejectRaw(manifest(routes)); }

void assertSamePlugin(const CatalogPlugin& actual, const CatalogPlugin& expected) {
    assert(actual.id == expected.id);
    assert(actual.directory == expected.directory);
    assert(actual.so_path == expected.so_path);
    assert(actual.version == expected.version);
    assert(actual.state == expected.state);
    assert(actual.invalid_reason == expected.invalid_reason);
    assert(actual.warnings == expected.warnings);
    assert(actual.routes.size() == expected.routes.size());
    for (std::size_t i = 0; i < actual.routes.size(); ++i) {
        assert(actual.routes[i].method == expected.routes[i].method);
        assert(actual.routes[i].path == expected.routes[i].path);
        assert(actual.routes[i].auth == expected.routes[i].auth);
        assert(actual.routes[i].perm == expected.routes[i].perm);
    }
}

void pinnedMergeTests() {
    CatalogPlugin foo;
    std::string error;
    assert(PluginCatalog::parseManifest(
        R"({"id":"foo","version":"1.0","routes":[{"method":"GET","path":"/admin","perm":"foo:read"}]})",
        "foo", foo, error));
    foo.directory = "/plugins/foo";
    foo.so_path = "/plugins/foo/foo.so";
    CatalogSnapshot previous;
    previous.generation = 7;
    previous.plugins.push_back(foo);
    const std::set<std::string> pins{"foo", "never_seen"};

    CatalogPlugin changed;
    assert(PluginCatalog::parseManifest(
        R"({"id":"foo","version":"2.0","routes":[{"method":"GET","path":"/admin","auth":"public"},{"method":"POST","path":"/new","auth":"public"}]})",
        "foo", changed, error));
    changed.directory = "/changed/foo";
    changed.so_path = "/changed/foo/foo.so";
    CatalogPlugin bar;
    assert(PluginCatalog::parseManifest(R"({"id":"bar","routes":[]})", "bar", bar, error));
    CatalogSnapshot scanned;
    scanned.plugins = {changed, bar};
    const auto merged = PluginCatalog::mergeSnapshots(previous, scanned, pins);
    assert(merged.generation == 8 && merged.plugins.size() == 2);
    assertSamePlugin(*merged.get("foo"), foo);
    assertSamePlugin(*merged.get("bar"), bar);
    assert(merged.findRoute("foo", "GET", "/admin")->route.auth == CatalogAuth::Permission);
    assert(merged.findRoute("foo", "GET", "/admin")->route.perm == "foo:read");
    assert(!merged.findRoute("foo", "POST", "/new"));
    assert(!merged.get("never_seen"));
    assertSamePlugin(*previous.get("foo"), foo);
    assertSamePlugin(*scanned.get("foo"), changed);

    // Running foo disappears from disk; bar remains discoverable. Repeated
    // merges must keep the exact old policy, not the changed candidate's policy.
    scanned.plugins = {bar};
    const auto deleted = PluginCatalog::mergeSnapshots(merged, scanned, pins);
    const auto repeated = PluginCatalog::mergeSnapshots(deleted, scanned, pins);
    assert(deleted.generation == 9 && repeated.generation == 10);
    assert(repeated.plugins.size() == 2);
    assertSamePlugin(*deleted.get("foo"), foo);
    assertSamePlugin(*repeated.get("foo"), foo);
    assertSamePlugin(*repeated.get("bar"), bar);
    assert(!repeated.get("never_seen"));
    const auto unpinned = PluginCatalog::mergeSnapshots(repeated, scanned, {});
    assert(!unpinned.get("foo") && unpinned.get("bar"));

    // Invalid diagnostics are immutable too; pinning must not promote them.
    previous.plugins[0].state = CatalogState::Invalid;
    previous.plugins[0].invalid_reason = "old gate rejection";
    scanned.plugins = {changed};
    const auto invalid = PluginCatalog::mergeSnapshots(previous, scanned, pins);
    assertSamePlugin(*invalid.get("foo"), previous.plugins[0]);
    assert(!invalid.findRoute("foo", "GET", "/admin"));

    // An unknown pin does not suppress normal discovery of a real new package.
    const auto discovered = PluginCatalog::mergeSnapshots(CatalogSnapshot{}, scanned, {"foo"});
    assertSamePlugin(*discovered.get("foo"), changed);
}

struct TempRoot {
    std::filesystem::path path;
    TempRoot() {
        const auto base = std::filesystem::temp_directory_path();
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned i = 0; i < 100; ++i) {
            auto candidate = base / ("catalog-test-" + std::to_string(stamp) + "-" + std::to_string(i));
            if (std::filesystem::create_directory(candidate)) { path = std::move(candidate); return; }
        }
        throw std::runtime_error("cannot allocate catalog test root");
    }
    ~TempRoot() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void writePackage(const std::filesystem::path& root, const std::string& id,
                  const std::string& version = "1.0.0", const std::string& dependencies = "[]") {
    const auto dir = root / id;
    std::filesystem::create_directories(dir);
    {
        std::ofstream file(dir / (id + ".so"), std::ios::binary);
        file << "inert test bytes; not a shared library";
        file.close();
        assert(!file.fail());
    }
    const auto raw = signed_fixture::withIntegrity(
        std::string("{\"id\":\"") + id + "\",\"version\":\"" + version +
        "\",\"requires\":" + dependencies +
        ",\"routes\":[{\"method\":\"GET\",\"path\":\"/info\",\"auth\":\"public\"}]}", dir, id + ".so");
    for (const auto& item : std::vector<std::pair<std::string, std::string>>{
             {"manifest.json", raw}, {"manifest.sig", rycrypto::hexEncode(rycrypto::hmacSha256("catalog-test-secret", raw))}}) {
        std::ofstream file(dir / item.first, std::ios::binary);
        file << item.second;
        assert(file.good());
    }
}

void preparePublishTests() {
    namespace fs = std::filesystem;
    TempRoot root;
    writePackage(root.path, "foo");
    writePackage(root.path, "bar");
    PluginCatalog catalog(root.path.string(), "catalog-test-secret");
    std::string error;
    assert(catalog.scan(error));
    const auto initial = catalog.snapshot();
    assert(initial->get("foo")->state == CatalogState::Staged);
    const auto old_foo = *initial->get("foo");
    const auto old_bar = *initial->get("bar");

    PreparedPlugin empty;
    assert(!catalog.publish(empty, error));
    assert(!error.empty() && catalog.snapshot() == initial);
    PreparedPlugin candidate;
    writePackage(root.path, "foo", "2.0.0", "[\"bar\"]");
    assert(catalog.prepare("foo", candidate, error));
    assert(error.empty() && catalog.snapshot() == initial);
    assert(candidate.plugin().id == "foo" && candidate.plugin().version == "2.0.0");
    assert(candidate.plugin().directory == fs::absolute(root.path / "foo").generic_string());
    assert(candidate.plugin().routes.size() == 1);
    assert(candidate.plugin().state == CatalogState::Staged);
    const auto prepared = candidate.plugin();
    for (const auto* id : {"../foo", "missing", "bar/../foo"}) {
        assert(!catalog.prepare(id, candidate, error));
        assert(!error.empty() && catalog.snapshot() == initial);
        assertSamePlugin(candidate.plugin(), prepared);
    }
    PluginCatalog other(root.path.string(), "catalog-test-secret");
    const auto other_before = other.snapshot();
    assert(!other.publish(candidate, error));
    assert(other.snapshot() == other_before && catalog.snapshot() == initial);

    // Revalidation rejects even a valid newly signed package and changed .so.
    writePackage(root.path, "foo", "3.0.0");
    bool unexpected_callback = false;
    assert(!catalog.publish(candidate, [&](const CatalogPlugin&, std::string&) {
        unexpected_callback = true;
        return true;
    }, error));
    assert(!unexpected_callback);
    assert(!error.empty() && catalog.snapshot() == initial);
    assert(catalog.prepare("foo", candidate, error));
    {
        std::ofstream file(root.path / "foo" / "foo.so", std::ios::app);
        file << "changed";
        assert(file.good());
    }
    assert(!catalog.publish(candidate, error));
    assert(catalog.snapshot() == initial);
    {
        std::ofstream file(root.path / "foo" / "manifest.sig");
        file << "bad signature";
    }
    assert(!catalog.prepare("foo", candidate, error));
    assert(!catalog.publish(candidate, error));
    assert(catalog.snapshot() == initial);
    writePackage(root.path, "foo", "4.0.0", "[\"unknown\"]");
    assert(!catalog.prepare("foo", candidate, error));
    assert(catalog.snapshot() == initial);

    writePackage(root.path, "foo", "4.0.0", "[\"bar\"]");
    assert(catalog.prepare("foo", candidate, error));
    unsigned callback_calls = 0;
    assert(!catalog.publish(candidate, [&](const CatalogPlugin& plugin, std::string& callback_error) {
        ++callback_calls;
        assertSamePlugin(plugin, candidate.plugin());
        callback_error = "manager refused running package";
        return false;
    }, error));
    assert(callback_calls == 1 && error == "manager refused running package");
    assert(catalog.snapshot() == initial);
    assert(!catalog.publish(candidate, [](const CatalogPlugin&, std::string&) -> bool {
        throw std::runtime_error("manager preparation failed");
    }, error));
    assert(!error.empty() && catalog.snapshot() == initial);
    assert(!catalog.publish(candidate, {}, error));
    assert(catalog.snapshot() == initial);
    // Only foo is inspected: unrelated invalid/changed packages do not block it.
    fs::create_directory(root.path / "unrelated");
    { std::ofstream file(root.path / "bar" / "manifest.json"); file << "broken"; }
    assert(catalog.publish(candidate, [&](const CatalogPlugin& plugin, std::string&) {
        ++callback_calls;
        assertSamePlugin(plugin, candidate.plugin());
        return true;
    }, error));
    assert(callback_calls == 2);
    const auto published = catalog.snapshot();
    assert(error.empty() && published != initial);
    assert(published->generation == initial->generation + 1 && published->plugins.size() == 2);
    assertSamePlugin(*published->get("foo"), candidate.plugin());
    assertSamePlugin(*published->get("bar"), old_bar);
    assertSamePlugin(*initial->get("foo"), old_foo);
    assertSamePlugin(*initial->get("bar"), old_bar);
    assert(published->findRoute("foo", "GET", "/info"));

    writePackage(root.path, "baz");
    assert(catalog.prepare("baz", candidate, error));
    assert(catalog.publish(candidate, error));
    assert(catalog.snapshot()->plugins.size() == 3);
    assertSamePlugin(*catalog.get("foo"), *published->get("foo"));
    assertSamePlugin(*catalog.get("bar"), old_bar);
    fs::remove_all(root.path / "baz");
    const auto before_missing = catalog.snapshot();
    assert(!catalog.publish(candidate, error));
    assert(catalog.snapshot() == before_missing);
}

void scanRetentionTests() {
    namespace fs = std::filesystem;
    TempRoot root;
    fs::create_directory(root.path / "foo");
    // Empty packages are Invalid without needing signatures. They still exercise
    // actual scan publication, retained diagnostics and skipped package reads.
    PluginCatalog catalog(root.path.string(), "test-secret-not-used");
    std::string error;
    assert(catalog.scan(error));
    const auto first = catalog.snapshot();
    assert(first->generation == 1 && first->get("foo"));
    const auto foo = *first->get("foo");
    assert(foo.state == CatalogState::Invalid);
    assert(!foo.invalid_reason.empty());
    fs::remove_all(root.path / "foo");
    fs::create_directory(root.path / "bar");
    const std::set<std::string> pins{"foo", "bar", "never_seen"};
    assert(catalog.scan(error, pins));
    assert(error.empty());
    const auto deleted = catalog.snapshot();
    assert(deleted->generation == 2 && deleted->plugins.size() == 2);
    assertSamePlugin(*deleted->get("foo"), foo);
    assert(deleted->get("bar") && !deleted->get("never_seen"));
    // Replace foo's directory with an ordinary file. Retention happens before
    // inspecting the entry type, and must not turn the old entry into a new one.
    {
        std::ofstream replacement(root.path / "foo");
        replacement << "changed package";
        assert(replacement.good());
    }
    assert(catalog.scan(error, pins));
    const auto repeated = catalog.snapshot();
    assert(repeated->generation == 3 && repeated->plugins.size() == 2);
    assertSamePlugin(*repeated->get("foo"), foo);
    assertSamePlugin(*repeated->get("bar"), *deleted->get("bar"));
    assertSamePlugin(*first->get("foo"), foo);
    assert(!first->get("bar"));

    fs::remove_all(root.path);
    // Normal root I/O failure cannot publish even a retained-only snapshot.
    assert(!catalog.scan(error, pins));
    assert(!error.empty() && catalog.snapshot() == repeated);
    assert(!catalog.scan(error));
    assert(!error.empty() && catalog.snapshot() == repeated);
}
} // namespace

int main() {
    pinnedMergeTests();
    preparePublishTests();
    scanRetentionTests();
    auto p = accept(R"([{"method":"GET","path":"/health","auth":"public"},
                        {"method":"POST","path":"/health","auth":"login"},
                        {"method":"GET","path":"/admin","auth":"permission","perm":"hello:read"},
                        {"method":"DELETE","path":"/admin","perm":"hello:delete"}])");
    assert(p.routes.size() == 4);
    assert(p.routes[0].auth == CatalogAuth::Public);
    assert(p.routes[1].auth == CatalogAuth::Login);
    assert(p.routes[2].auth == CatalogAuth::Permission);
    assert(p.routes[3].auth == CatalogAuth::Permission);
    assert(p.warnings.size() == 1);
    assert(accept("[]").routes.empty());
    accept(R"([{"method":"GET","path":"/","auth":"login","perm":""}])");
    for (const auto* method : {"GET", "POST", "PUT", "DELETE", "PATCH", "HEAD", "OPTIONS"})
        accept(std::string("[{\"method\":\"") + method + "\",\"path\":\"/ok\",\"auth\":\"public\"}]");

    CatalogSnapshot snapshot;
    snapshot.plugins.push_back(p);
    assert(snapshot.get("hello"));
    assert(!snapshot.get("other"));
    assert(snapshot.findRoute("hello","GET", "/health")->plugin_id == "hello");
    assert(snapshot.findRoute("hello","POST", "/health")->route.auth == CatalogAuth::Login);
    assert(!snapshot.findRoute("hello","get", "/health"));
    assert(!snapshot.findRoute("hello","PUT", "/health"));
    assert(!snapshot.findRoute("hello","GET", "/health/"));
    assert(!snapshot.findRoute("hello","GET", "/health?x=1"));
    assert(!snapshot.findRoute("hello","GET", "/unknown"));
    assert(!snapshot.findRoute("missing", "GET", "/health"));
    CatalogSnapshot scoped;
    for (const auto* id : {"foo", "bar"}) {
        CatalogPlugin plugin;
        std::string parse_error;
        const std::string raw = std::string("{\"id\":\"") + id + "\",\"routes\":[{\"method\":\"GET\",\"path\":\"/info\",\"auth\":\"public\"}]}";
        assert(PluginCatalog::parseManifest(raw, id, plugin, parse_error));
        scoped.plugins.push_back(std::move(plugin));
    }
    assert(scoped.findRoute("foo", "GET", "/info")->plugin_id == "foo");
    assert(scoped.findRoute("bar", "GET", "/info")->plugin_id == "bar");
    assert(!scoped.findRoute("baz", "GET", "/info"));
    snapshot.plugins[0].state = CatalogState::Invalid;
    assert(!snapshot.findRoute("hello","GET", "/health"));

    reject(R"([{"method":"GET","path":"/x"}])");
    reject(R"([{"method":"GET","path":"/x","perm":""}])");
    reject(R"([{"method":"GET","path":"/x","auth":"permission"}])");
    reject(R"([{"method":"GET","path":"/x","auth":"permission","perm":" "}])");
    reject(R"([{"method":"GET","path":"/x","auth":"permission","perm":123}])");
    reject(R"([{"method":"GET","path":"/x","auth":"admin","perm":"x:y"}])");
    reject(R"([{"method":"GET","path":"/x","auth":null,"perm":"x:y"}])");
    reject(R"([{"method":"GET","path":"/x","auth":"PUBLIC"}])");
    reject(R"([{"method":"get","path":"/x","auth":"public"}])");
    reject(R"([{"method":"TRACE","path":"/x","auth":"public"}])");
    reject(R"([{"method":3,"path":"/x","auth":"public"}])");
    reject(R"([{"method":"GET","path":null,"auth":"public"}])");
    reject(R"([null])");
    reject(R"({})");
    reject(R"([{"method":"GET","path":"/x","auth":"public"},{"method":"GET","path":"/x","auth":"login"}])");
    reject(R"([{"method":"GET","path":"/x","auth":"public","auth":"permission"}])");
    for (const auto* path : {"", "x", "//x", "/a//b", "/../x", "/a/./b", "/.",
                             "/a%2fb", "/a?b", "/a#b", "/a*b", "/a:b", "/a{b}", "/a b"})
        reject(std::string("[{\"method\":\"GET\",\"path\":\"") + path + "\",\"auth\":\"public\"}]");
    reject(R"([{"method":"GET","path":"/a\\b","auth":"public"}])");
    reject(R"([{"method":"GET","path":"/a\u0000b","auth":"public"}])");
    reject("[{\"method\":\"GET\",\"path\":\"/" + std::string(64, 'a') + "\",\"auth\":\"public\"}]");

    rejectRaw("{}");
    rejectRaw("[]");
    rejectRaw("null");
    rejectRaw("{broken");
    rejectRaw(manifest("[]") + " trailing");
    rejectRaw(R"({"id":"other","routes":[]})");
    rejectRaw(R"({"id":"hello","id":"hello","routes":[]})");
    rejectRaw(R"({"id":"hello"})");
    rejectRaw(R"({"id":"hello","routes":null})");
    rejectRaw(R"({"id":"hello","version":1,"routes":[]})");
    for (const auto* id : {"", "a", "Hello", "../hello", "a/b", "ab.c", "ab c"})
        rejectRaw(manifest("[]"), id);
    rejectRaw(manifest("[]"), std::string(33, 'a'));
    rejectRaw("{\"id\":\"hello\",\"routes\":[],\"extra\":" + std::string(40, '[') + "0" + std::string(40, ']') + "}");
    CatalogLimits limits;
    CatalogPlugin output;
    std::string error;
    limits.manifest_bytes = 4;
    assert(!PluginCatalog::parseManifest(manifest("[]"), "hello", output, error, limits));
    limits = CatalogLimits{};
    limits.routes = 0;
    assert(!PluginCatalog::parseManifest(manifest(R"([{"method":"GET","path":"/x","auth":"public"}])"), "hello", output, error, limits));

    // A root-level failure cannot publish a new snapshot (no signature needed).
    PluginCatalog catalog("", "test-secret-not-used");
    const auto before = catalog.snapshot();
    assert(!catalog.scan(error));
    assert(!error.empty());
    assert(catalog.snapshot() == before);
    assert(before->generation == 0 && before->plugins.empty());
    assert(!catalog.get("hello"));
    assert(!catalog.findRoute("hello", "GET", "/x"));
    return 0;
}
