#include "install_coordinator.h"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace plugindb {
namespace {
constexpr std::size_t kMaxStateBytes = 64 * 1024;
struct Fd {
    int n = -1;
    explicit Fd(int value = -1) : n(value) {}
    ~Fd() { if (n >= 0) ::close(n); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
bool token(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (unsigned char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    return true;
}
bool digest(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s)
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return false;
    return true;
}
bool phase(const std::string& s) {
    return s == "prepared" || s == "initializing" || s == "database_ready" ||
           s == "publishing" || s == "completed";
}
bool validRecord(const InstallRecord& r) {
    if (!token(r.id) || !token(r.op) || !digest(r.digest)) return false;
    if (phase(r.phase)) return r.error.empty();
    if (r.phase != "needs_review") return false;
    for (const char* p : {"prepared", "initializing", "database_ready", "publishing", "completed"}) {
        if (r.error == std::string(p) + "_save_failed") return true;
    }
    return r.error == "initializing_failed" || r.error == "publishing_failed";
}
bool secureFile(int fd) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
           (st.st_mode & 07777) == 0600 && st.st_uid == ::geteuid() && st.st_nlink == 1;
}
// Resolve each component via an anchored directory descriptor: no symlink
// ancestors, no traversal, and no pathname re-resolution for journal operations.
int openDirectory(const std::string& path) {
    if (path.empty() || path.find('\0') != std::string::npos) return -1;
    int current = ::open(path[0] == '/' ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (current < 0) return -1;
    std::size_t pos = path[0] == '/' ? 1 : 0;
    while (pos < path.size()) {
        const auto end = path.find('/', pos);
        const auto part = path.substr(pos, end == std::string::npos ? end : end - pos);
        pos = end == std::string::npos ? path.size() : end + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") { ::close(current); return -1; }
        const int next = ::openat(current, part.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        ::close(current);
        if (next < 0) return -1;
        current = next;
    }
    struct stat st{};
    if (::fstat(current, &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != ::geteuid() || (st.st_mode & 07777) != 0700) {
        ::close(current); return -1;
    }
    return current;
}
int lockDirectory(int dir) {
    const int fd = ::openat(dir, ".install.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
    if (fd < 0) return -1;
    if (!secureFile(fd) || ::flock(fd, LOCK_EX | LOCK_NB)) { ::close(fd); return -1; }
    return fd;
}
std::string filename(const std::string& id) { return id + ".json"; }

// Deliberately nonrecursive canonical JSON subset: exactly five unique string
// fields, ASCII unescaped strings, no nested values/numbers/unknown properties.
// This enforces schema/depth before any allocation based on journal contents.
class Parser {
public:
    explicit Parser(const std::string& text) : text_(text) {}
    bool parse(InstallRecord& r) {
        if (!eat('{')) return false;
        unsigned seen = 0;
        for (unsigned i = 0; i < 5; ++i) {
            if (i && !eat(',')) return false;
            std::string key, value;
            if (!string(key) || !eat(':') || !string(value)) return false;
            unsigned bit = 0;
            std::string* dst = nullptr;
            if (key == "id") { bit = 1; dst = &r.id; }
            else if (key == "digest") { bit = 2; dst = &r.digest; }
            else if (key == "op") { bit = 4; dst = &r.op; }
            else if (key == "phase") { bit = 8; dst = &r.phase; }
            else if (key == "error") { bit = 16; dst = &r.error; }
            if (!dst || (seen & bit)) return false;
            seen |= bit; *dst = std::move(value);
        }
        if (!eat('}')) return false;
        ws();
        return pos_ == text_.size() && seen == 31 && validRecord(r);
    }
private:
    const std::string& text_;
    std::size_t pos_ = 0;
    void ws() {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' ||
               text_[pos_] == '\r' || text_[pos_] == '\n')) ++pos_;
    }
    bool eat(char c) {
        ws();
        if (pos_ == text_.size() || text_[pos_] != c) return false;
        ++pos_; return true;
    }
    bool string(std::string& out) {
        if (!eat('"')) return false;
        while (pos_ < text_.size()) {
            unsigned char c = text_[pos_++];
            if (c == '"') return true;
            if (c < 0x20 || c > 0x7e || c == '\\' || out.size() >= 128) return false;
            out += static_cast<char>(c);
        }
        return false;
    }
};
bool load(int dir, const std::string& id, std::optional<InstallRecord>& result) {
    Fd fd(::openat(dir, filename(id).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (fd.n < 0) return errno == ENOENT;
    struct stat st{};
    if (!secureFile(fd.n) || ::fstat(fd.n, &st) || st.st_size < 0 ||
        static_cast<unsigned long long>(st.st_size) > kMaxStateBytes) return false;
    std::string text;
    char buffer[4096];
    for (;;) {
        const ssize_t n = ::read(fd.n, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (!n) break;
        if (text.size() + static_cast<std::size_t>(n) > kMaxStateBytes) return false;
        text.append(buffer, static_cast<std::size_t>(n));
    }
    InstallRecord record;
    if (!Parser(text).parse(record) || record.id != id) return false;
    result = std::move(record); return true;
}
std::string encode(const InstallRecord& r) {
    // All fields have been validated as safe ASCII tokens; no package/callback data.
    return "{\"id\":\"" + r.id + "\",\"digest\":\"" + r.digest + "\",\"op\":\"" + r.op +
           "\",\"phase\":\"" + r.phase + "\",\"error\":\"" + r.error + "\"}\n";
}
bool save(int dir, const InstallRecord& r) {
    if (!validRecord(r)) return false;
    // Refuse to replace an unsafe existing target, including dangling symlinks.
    struct stat target{};
    if (::fstatat(dir, filename(r.id).c_str(), &target, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(target.st_mode) || (target.st_mode & 07777) != 0600 ||
            target.st_uid != ::geteuid() || target.st_nlink != 1) return false;
    } else if (errno != ENOENT) return false;
    static std::atomic<unsigned long long> sequence{0};
    std::string temp;
    int raw = -1;
    for (int i = 0; i < 128; ++i) {
        temp = ".install-" + std::to_string(::getpid()) + "-" + std::to_string(sequence++) + ".tmp";
        raw = ::openat(dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (raw >= 0 || errno != EEXIST) break;
    }
    if (raw < 0) return false;
    Fd fd(raw);
    auto fail = [&]() { ::unlinkat(dir, temp.c_str(), 0); return false; };
    if (!secureFile(fd.n)) return fail();
    const std::string text = encode(r);
    std::size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd.n, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return fail();
        done += static_cast<std::size_t>(n);
    }
    if (::fsync(fd.n)) return fail();
    if (::renameat(dir, temp.c_str(), dir, filename(r.id).c_str())) return fail();
    return ::fsync(dir) == 0;
}
} // namespace

InstallCoordinator::InstallCoordinator(std::string state_dir) : state_dir_(std::move(state_dir)) {}

std::optional<InstallRecord> InstallCoordinator::read(const std::string& id, std::string& error) {
    error.clear();
    if (!token(id)) { error = "invalid_arguments"; return std::nullopt; }
    Fd dir(openDirectory(state_dir_));
    if (dir.n < 0) { error = "unsafe_state_directory"; return std::nullopt; }
    Fd lock(lockDirectory(dir.n));
    if (lock.n < 0) { error = "state_lock_failed"; return std::nullopt; }
    std::optional<InstallRecord> record;
    if (!load(dir.n, id, record)) error = "invalid_state_record";
    return record;
}

bool InstallCoordinator::run(const std::string& id, const std::string& hash,
                             const std::string& op, const Hooks& hooks, std::string& error) {
    error.clear();
    if (!token(id) || !token(op) || !digest(hash) || !hooks.initialize || !hooks.publish) {
        error = "invalid_arguments"; return false;
    }
    Fd dir(openDirectory(state_dir_));
    if (dir.n < 0) { error = "unsafe_state_directory"; return false; }
    Fd lock(lockDirectory(dir.n));
    if (lock.n < 0) { error = "state_lock_failed"; return false; }
    std::optional<InstallRecord> old;
    if (!load(dir.n, id, old)) { error = "invalid_state_record"; return false; }
    if (old && old->digest != hash && old->phase != "completed") {
        error = "unfinished_digest_conflict"; return false;
    }
    InstallRecord record{id, hash, op, "prepared", ""};
    auto persist = [&]() {
        if (before_save_ && !before_save_(record.phase)) return false;
        return save(dir.n, record);
    };
    auto review = [&](const std::string& code) {
        error = code;
        record.phase = "needs_review"; record.error = code;
        // Best effort only. Earlier durable phase remains conservative if this
        // write also fails; never report success without a durable completed.
        (void)persist();
        return false;
    };
    auto transition = [&](const char* next) {
        record.phase = next; record.error.clear();
        if (persist()) return true;
        return review(std::string(next) + "_save_failed");
    };
    auto invoke = [&](const std::function<bool(std::string&)>& hook, const char* failed) {
        bool ok = false;
        try { std::string discarded; ok = hook(discarded); }
        catch (...) { ok = false; }
        return ok ? true : review(failed);
    };
    // Replay even completed records: a journal is not proof of live in-memory
    // publication, nor a substitute for revalidating the database on restart.
    if (!transition("prepared") || !transition("initializing")) return false;
    if (!invoke(hooks.initialize, "initializing_failed")) return false;
    if (!transition("database_ready") || !transition("publishing")) return false;
    if (!invoke(hooks.publish, "publishing_failed")) return false;
    return transition("completed");
}

} // namespace plugindb
