#include "../../src/common/PluginArtifactGuard.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
int main() {
    namespace fs = std::filesystem;
    char pattern[] = "/tmp/ruoyi-artifact-guard-XXXXXX";
    char* name = ::mkdtemp(pattern);
    if (!name) return 1;
    const fs::path root(name);
    try {
        fs::create_directories(root / "private/foo");
        fs::create_directories(root / "public");
        fs::create_directories(root / "private-other");
        std::ofstream(root / "private/foo/foo.so") << "private";
        std::ofstream(root / "public/index.html") << "public";
        PluginArtifactGuard::configure((root / "private").string());
        auto require = [](bool ok) { if (!ok) throw std::runtime_error("guard assertion failed"); };
        require(PluginArtifactGuard::overlaps(root));
        require(PluginArtifactGuard::overlaps(root / "private/foo"));
        require(!PluginArtifactGuard::overlaps(root / "private-other"));
        require(PluginArtifactGuard::denied(root / "public/../private/foo/foo.so"));
        require(PluginArtifactGuard::allowedLocalFile(root / "public/index.html", root / "public"));
        require(!PluginArtifactGuard::allowedLocalFile(root / "private/foo/foo.so", root / "public"));
        fs::create_symlink(root / "private/foo/foo.so", root / "public/app.js");
        require(!PluginArtifactGuard::allowedLocalFile(root / "public/app.js", root / "public"));
        fs::remove_all(root);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        fs::remove_all(root);
        return 1;
    }
}
