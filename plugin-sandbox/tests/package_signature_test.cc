#include "../supervisor/install_gate.h"
#include "../common/hmac.h"
#include "signed_fixture.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
namespace fs = std::filesystem;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void write(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary); out << bytes; out.close(); check(!out.fail(), "write failed");
}
int main() {
    char pattern[] = "/tmp/ruoyi-signature-test-XXXXXX";
    char* name = ::mkdtemp(pattern); if (!name) return 1;
    const fs::path root(name);
    const std::string key = "test-only-package-signature-secret";
    const fs::path so = root / "hello.so";
    try {
        auto sign = [&](bool integrity) {
            std::string raw = "{\"id\":\"hello\",\"routes\":[],\"requires\":[]}";
            if (integrity) raw = signed_fixture::withIntegrity(raw, root, "hello.so");
            write(root / "manifest.json", raw);
            write(root / "manifest.sig", rycrypto::hexEncode(rycrypto::hmacSha256(key, raw)));
        };
        auto accepts = [&](const std::string& secret) {
            std::string error;
            return supervisor::checkInstallPackage(so.string(), secret, {}, error) == supervisor::GateResult::kPass;
        };
        write(so, "inert binary fixture"); sign(true);
        check(accepts(key), "valid signed artifact rejected");
        write(so, "replaced binary");
        check(!accepts(key), "changed binary accepted with unchanged signature");
        sign(true); check(accepts(key), "re-signed binary rejected");
        check(!accepts("wrong key") && !accepts(""), "wrong/empty key accepted");
        sign(false); check(!accepts(key), "legacy package without integrity accepted");
        sign(true);
        write(root / "schema.json", "{}"); sign(true);
        write(root / "schema.json", "{\"tampered\":true}");
        std::string schema_error;
        check(supervisor::checkInstallPackage(so.string(), key, {}, schema_error) == supervisor::GateResult::kFail &&
              schema_error.find("artifact digest mismatch") != std::string::npos,
              "schema mutation not rejected by integrity check");
        fs::remove(root / "schema.json"); sign(true);
        write(root / "extra.txt", "undeclared"); check(!accepts(key), "extra artifact accepted");
        fs::remove(root / "extra.txt");
        write(root / ".hidden", "hidden"); check(!accepts(key), "hidden artifact accepted");
        fs::remove(root / ".hidden");
        fs::create_directory(root / "nested"); check(!accepts(key), "nested directory accepted");
        fs::remove(root / "nested");
        fs::rename(so, root / "outside.bin");
        fs::create_symlink(root / "outside.bin", so); check(!accepts(key), "artifact symlink accepted");
        fs::remove(so); fs::rename(root / "outside.bin", so);
        sign(true); fs::remove(so); check(!accepts(key), "missing artifact accepted");
        fs::remove_all(root);
        std::cout << "package_signature_test: PASS\n"; return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; fs::remove_all(root); return 1;
    }
}
