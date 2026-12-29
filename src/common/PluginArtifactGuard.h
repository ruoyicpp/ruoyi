#pragma once
#include <filesystem>
#include <mutex>
#include <string>
#include <stdexcept>
#include <vector>

// Process-wide filesystem confidentiality boundary for local HTTP file handlers.
// This does not police an external nginx, root users, hard links or file copies.
namespace PluginArtifactGuard {
inline std::mutex mutex;
inline std::filesystem::path protectedRoot;
inline std::filesystem::path canonical(const std::filesystem::path& path) {
    return std::filesystem::weakly_canonical(std::filesystem::absolute(path));
}
inline bool beneath(const std::filesystem::path& child, const std::filesystem::path& parent) {
    auto c = child.begin();
    for (auto p = parent.begin(); p != parent.end(); ++p, ++c)
        if (c == child.end() || *c != *p) return false;
    return true;
}
inline void configure(const std::string& root) {
    auto resolved = PluginArtifactGuard::canonical(root);
    if (resolved.empty() || resolved == resolved.root_path())
        throw std::runtime_error("unsafe plugin artifact root");
    std::lock_guard<std::mutex> lock(mutex);
    protectedRoot = std::move(resolved);
}
inline bool denied(const std::filesystem::path& path) {
    try {
        auto resolved = PluginArtifactGuard::canonical(path);
        std::lock_guard<std::mutex> lock(mutex);
        return !protectedRoot.empty() && beneath(resolved, protectedRoot);
    } catch (...) { return true; } // resolution errors fail closed
}
inline bool overlaps(const std::filesystem::path& publicRoot) {
    auto resolved = PluginArtifactGuard::canonical(publicRoot);
    std::lock_guard<std::mutex> lock(mutex);
    return !protectedRoot.empty() &&
        (beneath(protectedRoot, resolved) || beneath(resolved, protectedRoot));
}
inline bool allowedLocalFile(const std::filesystem::path& file,
                              const std::filesystem::path& publicRoot) {
    try {
        auto resolved = PluginArtifactGuard::canonical(file);
        return beneath(resolved, PluginArtifactGuard::canonical(publicRoot)) && !denied(resolved) &&
               std::filesystem::is_regular_file(resolved);
    } catch (...) { return false; }
}
} // namespace PluginArtifactGuard
