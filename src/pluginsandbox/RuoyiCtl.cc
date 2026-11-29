// ============================================================================
// RuoyiCtl.cc — ruoyi-ctl 带外运维子命令（插件包规范 v1.2 §4 / W11）
//
// 用法：ruoyi-cpp ctl so inspect|restart|kill|exec <id> [--reason "..."] [--yes]
//       ruoyi-cpp ctl tier promote <id> --tier N --approve TICKET
//
// 设计（W11：网页端禁止 kill/硬重启/升降档，运维操作只走本带外通道）：
//   · 状态：读 <data_root>/ctl/{id}.json（SandboxManager 随迁移原子落盘）
//   · restart：写 ctl/{id}.restart 标记 → SIGTERM → 宿主收割线程检出标记后
//     免崩溃计数、走 Backoff 立即拉新代际（gen+1，热重启语义）
//   · kill --force：写 ctl/{id}.norestart → SIGKILL，不自动拉起
//   · tier promote：写 ctl/{id}.tier（审批单号随附，降档/升档策略由宿主消费）
//   · exec：nsenter 进入沙箱 netns+mountns 执行一次性维护命令
//     （沙箱内 execve 被 seccomp 恒 KILL，无法在进程内 exec ——
//      本命令跑在宿主侧、借命名空间共享网络/挂载视图；
//      fs 逃逸面与 chroot 无关，属 root 运维通道，sudo+tty 审计兜底）
//
// 部署：以 ruoyi-ops 组 + sudoers 白名单运行；TTY 审计由 sudo/pam_tty_audit
// 完成（规范 §4.2，OS 层职责）。本文件不依赖 Drogon/沙箱库，main() 在
// ColorLogger/单实例锁之前分派，保证运维命令不被宿主初始化阻塞。
// ============================================================================
#ifdef RUOYI_PLUGIN_SANDBOX

#include <json/json.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

namespace pluginsandbox {
namespace {

// data_root 解析顺序：--data-root 参数 > RUOYI_SBX_DATA > config.json
// pluginSandbox.data_root > 默认 /opt/ruoyi/data（与 PluginSandboxSetup 一致）
std::string resolveDataRoot(int argc, char* argv[], int& consumed) {
    consumed = 0;
    for (int i = 0; i < argc; ++i) {
        if (std::strcmp(argv[i], "--data-root") == 0 && i + 1 < argc) {
            consumed = i + 2;  // 该参数及其值都跳过
            return argv[i + 1];
        }
    }
    if (const char* e = std::getenv("RUOYI_SBX_DATA")) return e;
    std::ifstream f("config.json", std::ios::binary);
    if (f) {
        Json::Value root;
        Json::CharReaderBuilder rb;
        std::string errs;
        if (Json::parseFromStream(rb, f, &root, &errs) && root.isObject()) {
            const Json::Value& dr = root["pluginSandbox"]["data_root"];
            if (dr.isString() && !dr.asString().empty()) return dr.asString();
        }
    }
    return "/opt/ruoyi/data";
}

std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// 原子写标记文件（tmp + rename），内容为单行 JSON
bool writeMarker(const std::string& dir, const std::string& name,
                 const std::string& json) {
    ::mkdir(dir.c_str(), 0755);
    std::string tmp = dir + "/" + name + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (f == nullptr) return false;
    std::fprintf(f, "%s\n", json.c_str());
    std::fclose(f);
    return ::rename(tmp.c_str(), (dir + "/" + name).c_str()) == 0;
}

std::string nowIso() {
    std::time_t t = std::time(nullptr);
    char b[32];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    return b;
}

// 状态文件是我们自己写的单行扁平 JSON，粗解析足够（避免为 ctl 引完整 JSON 依赖）
int jsonInt(const std::string& js, const char* key, int dflt = -1) {
    std::string pat = std::string("\"") + key + "\":";
    auto p = js.find(pat);
    if (p == std::string::npos) return dflt;
    return std::atoi(js.c_str() + p + pat.size());
}

void usage() {
    std::fprintf(stderr,
        "ruoyi-cpp ctl — plugin sandbox out-of-band ops (spec v1.2 §4 / W11)\n"
        "usage:\n"
        "  ruoyi-cpp ctl so inspect <id> [--data-root DIR]\n"
        "  ruoyi-cpp ctl so restart <id> --reason \"...\" --yes [--data-root DIR]\n"
        "  ruoyi-cpp ctl so kill <id> --force --reason \"...\" --yes [--data-root DIR]\n"
        "  ruoyi-cpp ctl so exec <id> -- <shell cmd> [--data-root DIR]\n"
        "  ruoyi-cpp ctl tier promote <id> --tier N --approve TICKET\n"
        "data_root: --data-root > $RUOYI_SBX_DATA > config.json pluginSandbox.data_root\n");
}

}  // namespace

/// main() 在宿主初始化之前分派到这里（P01 角色分派同一位置）
int runCtl(int argc, char* argv[]) {
    // argv 形如：ruoyi-cpp ctl so restart foo --yes ...
    // 传入时已剥掉 "ctl"：argc/argv 从 "so" 开始
    if (argc < 1) { usage(); return 2; }

    int consumed = 0;
    std::string data_root = resolveDataRoot(argc, argv, consumed);
    std::string dir = data_root + "/ctl";

    std::string sub = argv[0];
    if (sub == "so" && argc >= 2 && std::strcmp(argv[1], "inspect") == 0 && argc >= 3) {
        std::string id = argv[2];
        std::string js = readFile(dir + "/" + id + ".json");
        if (js.empty()) {
            std::fprintf(stderr, "no ctl state for '%s' (plugin absent or host down)\n",
                         id.c_str());
            return 1;
        }
        std::printf("%s", js.c_str());
        return 0;
    }

    if (sub == "so" && argc >= 3) {
        std::string op = argv[1], id = argv[2];
        bool yes = false, force = false;
        std::string reason = "manual";
        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--yes") yes = true;
            else if (a == "--force") force = true;
            else if (a == "--reason" && i + 1 < argc) reason = argv[++i];
            else if (a == "--data-root" && i + 1 < argc) ++i;  // 已在 resolve 处理
        }

        if (op != "restart" && op != "kill" && op != "exec") {
            usage();
            return 2;
        }
        std::string st = readFile(dir + "/" + id + ".json");
        if (st.empty()) {
            std::fprintf(stderr, "no ctl state for '%s'\n", id.c_str());
            return 1;
        }
        int pid = jsonInt(st, "pid");
        if (pid <= 0) {
            std::fprintf(stderr, "plugin '%s' has no live pid (state file stale?)\n",
                         id.c_str());
            return 1;
        }

        if (op == "exec") {
            // §4.1：一次性维护命令。沙箱内 execve 被 seccomp 恒 KILL，
            // 故在宿主侧用 nsenter 进入沙箱的 netns+mountns 执行 ——
            // 共享网络视图（可测从库连通性），mount ns 视图与宿主一致
            // （chroot 是 per-process root，不在 mount ns 层，故 chroot
            // 档下 exec 仍见宿主 fs —— root 运维通道，可接受并已记录）。
            // 用法：ruoyi-cpp ctl so exec <id> --yes -- <shell 命令...>
            int sep = -1;
            for (int i = 3; i < argc; ++i)
                if (std::strcmp(argv[i], "--") == 0) { sep = i; break; }
            if (sep < 0 || sep + 1 >= argc) {
                std::fprintf(stderr, "so exec requires '--' then shell command\n");
                return 2;
            }
            std::string cmd;
            for (int i = sep + 1; i < argc; ++i) {
                if (i > sep + 1) cmd += ' ';
                cmd += argv[i];
            }
            if (::kill(pid, 0) != 0) {
                std::fprintf(stderr, "plugin '%s' pid=%d not alive\n",
                             id.c_str(), pid);
                return 1;
            }
            // 审计：追加 ctl/{id}.exec.log（sudo/tty 审计由 OS 层完成，
            // 规范 §4.2 双写要求中的 plugin_audit 侧落本文件）
            {
                std::string logp = dir + "/" + id + ".exec.log";
                FILE* lf = std::fopen(logp.c_str(), "a");
                if (lf) {
                    std::fprintf(lf, "{\"ts\":\"%s\",\"op\":\"exec\","
                                    "\"pid\":%d,\"reason\":\"%s\","
                                    "\"cmd\":\"%s\"}\n",
                                 nowIso().c_str(), pid, reason.c_str(),
                                 cmd.c_str());
                    std::fclose(lf);
                }
            }
            // cwd 优先插件数据目录（data_root/plugins/{id}），退化 data_root
            std::string cwd = data_root + "/plugins/" + id;
            struct stat stbuf;
            if (::stat(cwd.c_str(), &stbuf) != 0) cwd = data_root;
            std::string script = "cd '" + cwd + "' && " + cmd;
            std::fprintf(stderr, "[ctl] exec plugin=%s pid=%d cwd=%s\n  %s\n",
                         id.c_str(), pid, cwd.c_str(), cmd.c_str());
            pid_t c = ::fork();
            if (c == 0) {
                char pids[16];
                std::snprintf(pids, sizeof(pids), "%d", pid);
                char* nargv[] = {const_cast<char*>("nsenter"),
                                 const_cast<char*>("-t"), pids,
                                 const_cast<char*>("-n"),
                                 const_cast<char*>("-m"),
                                 const_cast<char*>("/bin/sh"),
                                 const_cast<char*>("-c"),
                                 const_cast<char*>(script.c_str()),
                                 nullptr};
                ::execvp("nsenter", nargv);
                std::fprintf(stderr, "execvp(nsenter) failed: %s\n",
                             std::strerror(errno));
                _exit(127);
            }
            if (c < 0) { std::fprintf(stderr, "fork failed\n"); return 1; }
            int status = 0;
            ::waitpid(c, &status, 0);
            if (WIFEXITED(status)) return WEXITSTATUS(status);
            return 1;
        }

        // restart/kill 是破坏性操作：规范 §4.2 要求 --yes 二次确认；
        // exec/inspect 不需要（sudo+tty 已是 OS 层门禁）
        if (!yes) {
            std::fprintf(stderr, "refused: destructive op requires --yes\n");
            return 2;
        }

        if (op == "restart") {
            // §4.3：标记文件先行，SIGTERM 触发宿主免崩溃重拉（gen+1）
            std::string marker = "{\"op\":\"restart\",\"reason\":\"" + reason +
                                 "\",\"ts\":\"" + nowIso() + "\"}";
            if (!writeMarker(dir, id + ".restart", marker)) {
                std::fprintf(stderr, "failed to write restart marker\n");
                return 1;
            }
            if (::kill(pid, SIGTERM) != 0) {
                std::fprintf(stderr, "kill(%d, SIGTERM) failed\n", pid);
                ::unlink((dir + "/" + id + ".restart").c_str());
                return 1;
            }
            std::printf("restart requested: plugin=%s pid=%d reason=%s\n",
                        id.c_str(), pid, reason.c_str());
            return 0;
        }

        if (op == "kill") {
            if (!force) {
                std::fprintf(stderr, "refused: use --force for hard kill\n");
                return 2;
            }
            std::string marker = "{\"op\":\"kill\",\"reason\":\"" + reason +
                                 "\",\"ts\":\"" + nowIso() + "\"}";
            if (!writeMarker(dir, id + ".norestart", marker)) {
                std::fprintf(stderr, "failed to write norestart marker\n");
                return 1;
            }
            if (::kill(pid, SIGKILL) != 0) {
                std::fprintf(stderr, "kill(%d, SIGKILL) failed\n", pid);
                ::unlink((dir + "/" + id + ".norestart").c_str());
                return 1;
            }
            std::printf("kill issued: plugin=%s pid=%d reason=%s (no auto-restart)\n",
                        id.c_str(), pid, reason.c_str());
            return 0;
        }
    }

    if (sub == "tier" && argc >= 2 && std::strcmp(argv[1], "promote") == 0 &&
        argc >= 3) {
        std::string id = argv[2];
        std::string tier, approve;
        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--tier" && i + 1 < argc) tier = argv[++i];
            else if (a == "--approve" && i + 1 < argc) approve = argv[++i];
            else if (a == "--data-root" && i + 1 < argc) ++i;
        }
        if (tier.empty() || approve.empty()) {
            std::fprintf(stderr, "tier promote requires --tier N --approve TICKET\n");
            return 2;
        }
        std::string marker = "{\"op\":\"tier\",\"tier\":\"" + tier +
                             "\",\"approve\":\"" + approve +
                             "\",\"ts\":\"" + nowIso() + "\"}";
        if (!writeMarker(dir, id + ".tier", marker)) {
            std::fprintf(stderr, "failed to write tier marker\n");
            return 1;
        }
        std::printf("tier promote recorded: plugin=%s tier=%s approve=%s\n",
                    id.c_str(), tier.c_str(), approve.c_str());
        return 0;
    }

    usage();
    return 2;
}

}  // namespace pluginsandbox

#endif  // RUOYI_PLUGIN_SANDBOX
