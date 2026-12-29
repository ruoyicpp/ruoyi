#pragma once
#include <openssl/evp.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
namespace rycrypto {
constexpr std::uint64_t kMaxArtifactBytes = 64ULL * 1024 * 1024;
inline bool isSha256Hex(const std::string& value) {
    if (value.size() != 64) return false;
    for (char c : value) if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return false;
    return true;
}
inline bool sha256File(const std::string& path, std::string& hex, std::string& error,
                      std::uint64_t max_bytes = kMaxArtifactBytes,
                      std::uint64_t* size_bytes = nullptr) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) { error = "artifact open failed"; return false; }
    struct Fd { int n; ~Fd() { ::close(n); } } owner{fd};
    struct stat before{};
    if (::fstat(fd, &before) || !S_ISREG(before.st_mode) || before.st_size < 0 ||
        static_cast<std::uint64_t>(before.st_size) > max_bytes) {
        error = "artifact type or size invalid"; return false;
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
        error = "digest initialization failed"; return false;
    }
    std::uint64_t total = 0;
    char buffer[32768];
    for (;;) {
        ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { error = "artifact read failed"; return false; }
        if (!n) break;
        total += static_cast<std::uint64_t>(n);
        if (total > max_bytes || EVP_DigestUpdate(ctx.get(), buffer, static_cast<size_t>(n)) != 1) {
            error = "artifact size or digest invalid"; return false;
        }
    }
    struct stat after{};
    if (::fstat(fd, &after) || before.st_size != after.st_size ||
        before.st_mtim.tv_sec != after.st_mtim.tv_sec || before.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
        before.st_ctim.tv_sec != after.st_ctim.tv_sec || before.st_ctim.tv_nsec != after.st_ctim.tv_nsec) {
        error = "artifact changed during read"; return false;
    }
    unsigned char digest[EVP_MAX_MD_SIZE]; unsigned int length = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest, &length) != 1 || length != 32) {
        error = "digest finalization failed"; return false;
    }
    static const char chars[] = "0123456789abcdef";
    std::string result; result.reserve(64);
    for (unsigned int i = 0; i < length; ++i) { result += chars[digest[i] >> 4]; result += chars[digest[i] & 15]; }
    hex = std::move(result); if (size_bytes) *size_bytes = total; error.clear(); return true;
}
} // namespace rycrypto
