// Test-only package signing support. Materialize .so/schema.json before calling.
#pragma once

#include "../common/artifact_digest.h"
#include "../common/json.h"
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

namespace signed_fixture {
inline std::string withIntegrity(const std::string& raw,
                                 const std::filesystem::path& dir,
                                 std::string so_name = {}) {
    namespace fs = std::filesystem;
    if (so_name.empty()) {
        for (const auto& entry : fs::directory_iterator(dir)) {
            if (entry.path().extension() != ".so") continue;
            if (!so_name.empty()) throw std::runtime_error("fixture has multiple .so files");
            so_name = entry.path().filename().string();
        }
    }
    if (so_name.empty() || fs::path(so_name).filename().string() != so_name ||
        fs::path(so_name).extension() != ".so")
        throw std::runtime_error("fixture needs an actual .so basename");
    ryjson::Value manifest;
    if (!ryjson::parse(raw, manifest) || !manifest.isObject())
        throw std::runtime_error("fixture manifest must be a JSON object");
    auto files = ryjson::Value::makeObject();
    auto add = [&](const std::string& name) {
        std::string hex, error;
        if (!rycrypto::sha256File((dir / name).string(), hex, error))
            throw std::runtime_error("fixture digest failed for " + name + ": " + error);
        if (hex.size() != 64 || hex.find_first_not_of("0123456789abcdef") != std::string::npos)
            throw std::runtime_error("fixture digest must be lowercase SHA-256 hex");
        files.set(name, ryjson::Value::makeString(hex));
    };
    add(so_name);
    if (fs::exists(dir / "schema.json")) add("schema.json");
    auto integrity = ryjson::Value::makeObject();
    integrity.set("version", ryjson::Value::makeNumber(1));
    integrity.set("algorithm", ryjson::Value::makeString("sha256"));
    integrity.set("files", std::move(files));
    manifest.set("package_integrity", std::move(integrity));
    return ryjson::dump(manifest);
}
} // namespace signed_fixture
