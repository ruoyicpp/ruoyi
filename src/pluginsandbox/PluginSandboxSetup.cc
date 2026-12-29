// ============================================================================
// PluginSandboxSetup.cc — 插件沙箱与 Drogon 宿主接线实现（仅 Linux）
// ============================================================================
#ifdef RUOYI_PLUGIN_SANDBOX

#include "pluginsandbox/PluginSandboxSetup.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <netinet/in.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <poll.h>
#include <set>
#include <sstream>
#include <thread>
#include <string>
#include <vector>

#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <cerrno>
#include "supervisor/plugin_catalog.h"
#include "supervisor/operation_queue.h"
#include "supervisor/install_gate.h"
#include "common/PluginArtifactGuard.h"
#include "common/LoginUser.h"
#include "common/SecurityUtils.h"
#include "services/DatabaseService.h"  // G6：perm 落 sys_menu
#include "ruoyi_sandbox.h"  // forwardToPlugin + SandboxManager/LogCollector 类型
#include "supervisor/audit_log.h"
#include "supervisor/cache_proxy.h"
#include "supervisor/connect_proxy.h"
#include "supervisor/db_proxy.h"
#include "database/database_service.h"
#include "database/config_store.h"
#include "database/install_coordinator.h"
#include "common/database_backend.h"
#include "supervisor/metrics.h"

namespace pluginsandbox {

namespace {

// 宿主侧沙箱运行时（进程内单例）
std::unique_ptr<supervisor::LogCollector>   g_collector;
std::unique_ptr<supervisor::SandboxManager> g_manager;
std::unique_ptr<supervisor::DbProxy>        g_db_proxy;
std::shared_ptr<plugindb::DatabaseService>  g_database_service;
std::unique_ptr<supervisor::CacheProxy>     g_cache_proxy;
std::unique_ptr<supervisor::ConnectProxy>   g_connect_proxy;
std::unique_ptr<supervisor::PluginCatalog>  g_catalog;
std::unique_ptr<supervisor::OperationQueue> g_operations;
std::unique_ptr<plugindb::InstallCoordinator> g_install_coordinator;
std::string g_plugins_root;
std::string g_database_config_path;
bool g_resume_running = true;
std::mutex g_catalog_ops_mu;  // serialize scan/start; never mutate active route snapshots
std::vector<supervisor::PluginSpec>         g_specs;  // G6 延迟注册用
std::atomic<bool> g_inited{false};
std::mutex g_shutdown_mu;
std::mutex g_alert_wait_mu;
std::condition_variable g_alert_cv;
std::thread g_alert_thread;
std::atomic<bool> g_metrics_run{false};
std::thread g_metrics_thread;

// J01：独立 :9090 Prometheus 端点（不经 Drogon/JWT，内网抓取）
void metricsServerLoop(int port) {
    int lfd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) return;
    int one = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::bind(lfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(lfd, 8) != 0) {
        ::close(lfd);
        return;
    }
    while (g_metrics_run) {
        pollfd listener{lfd, POLLIN, 0};
        if (::poll(&listener, 1, 200) <= 0 || !(listener.revents & POLLIN)) continue;
        int c = ::accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (c < 0) continue;
        // Metrics are a fixed response: never block shutdown on an idle client.
        char req[2048];
        (void)::recv(c, req, sizeof(req) - 1, MSG_DONTWAIT);
        std::string body = supervisor::Metrics::instance().render();
        std::string resp =
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4\r\n"
            "Content-Length: " + std::to_string(body.size()) +
            "\r\nConnection: close\r\n\r\n" + body;
        (void)::send(c, resp.data(), resp.size(), MSG_NOSIGNAL);
        ::close(c);
    }
    ::close(lfd);
}

// ---- J08-J10 告警评估（30s 周期；阈值：错误率>5% / 平台失败>1% /
//      崩溃≥3 / 连接池>80% / 慢查询>1s）。命中 → LOG_WARN + audit +
//      plugin_alert_fired_total 指标；同规则同插件 10min 去抖。
std::atomic<bool> g_alert_run{false};

void alertLoop() {
    std::map<std::string, double> prev;
    bool has_prev = false;
    std::map<std::string, std::chrono::steady_clock::time_point> lastFire;
    auto fire = [&](const std::string& key, const std::string& plugin_id,
                    const std::string& msg) {
        auto now = std::chrono::steady_clock::now();
        auto it = lastFire.find(key);
        if (it != lastFire.end() &&
            now - it->second < std::chrono::minutes(10))
            return;
        lastFire[key] = now;
        LOG_WARN << "[plugin-alert] " << msg;
        supervisor::Metrics::instance().incCounter(
            "plugin_alert_fired_total", "{rule=\"" + key + "\"}");
        supervisor::auditWrite(plugin_id, "", "ALERT", key, 0, 0, 0);
    };
    while (g_alert_run) {
        {
            std::unique_lock<std::mutex> wait(g_alert_wait_mu);
            if (g_alert_cv.wait_for(wait, std::chrono::seconds(30), [] { return !g_alert_run.load(); })) break;
        }
        if (!g_inited || !g_manager) continue;
        auto cur = supervisor::Metrics::instance().countersSnapshot();

        // ---- J08 插件错误率 >5%（窗口内 ≥20 请求才评估，防小样本误报）----
        {
            // key: plugin_requests_total|{plugin_id="p",status="500"}
            // 用 delta 口径：本轮 cur - prev
            std::map<std::string, double> delta;
            for (const auto& kv : cur) {
                if (kv.first.rfind("plugin_requests_total|{", 0) != 0)
                    continue;
                double d = kv.second;
                if (has_prev) {
                    auto it = prev.find(kv.first);
                    d = (it == prev.end()) ? kv.second
                                           : kv.second - it->second;
                    if (d < 0) d = 0;
                }
                delta[kv.first] = d;
            }
            std::map<std::string, std::pair<double, double>> st2;
            for (const auto& kv : delta) {
                const std::string& k = kv.first;
                size_t pid_b = k.find("plugin_id=\"");
                if (pid_b == std::string::npos) continue;
                pid_b += 12;
                size_t pid_e = k.find('"', pid_b);
                std::string pid = k.substr(pid_b, pid_e - pid_b);
                size_t st_b = k.find("status=\"");
                int status = st_b == std::string::npos
                                 ? 0
                                 : std::atoi(k.c_str() + st_b + 8);
                st2[pid].first += kv.second;
                if (status >= 500) st2[pid].second += kv.second;
            }
            for (const auto& kv : st2) {
                double tot = kv.second.first, err = kv.second.second;
                if (tot >= 20 && err / tot > 0.05) {
                    fire("j08_error_rate", kv.first,
                         "plugin=" + kv.first + " error_rate=" +
                             std::to_string(err / tot * 100) + "% (" +
                             std::to_string((long long)err) + "/" +
                             std::to_string((long long)tot) + ")");
                }
            }
        }

        // ---- J09 平台 spawn 失败率 >1%（host_spawn_total delta）----
        {
            double ok = 0, fail = 0;
            for (const auto& kv : cur) {
                if (kv.first.rfind("host_spawn_total|{status=\"", 0) != 0)
                    continue;
                double d = kv.second;
                if (has_prev) {
                    auto it = prev.find(kv.first);
                    d = (it == prev.end()) ? kv.second
                                           : kv.second - it->second;
                    if (d < 0) d = 0;
                }
                if (kv.first.find("ok\"") != std::string::npos) ok += d;
                else fail += d;
            }
            double tot = ok + fail;
            if (tot >= 10 && fail / tot > 0.01) {
                fire("j09_spawn_fail", "",
                     "spawn failure rate=" +
                         std::to_string(fail / tot * 100) + "%");
            }
        }

        // ---- 崩溃 ≥3（累计口径）----
        for (const auto& kv : cur) {
            if (kv.first.rfind("plugin_crashes_total|{plugin_id=\"", 0) != 0)
                continue;
            if (kv.second >= 3) {
                size_t b = kv.first.find("plugin_id=\"") + 12;
                size_t e = kv.first.find('"', b);
                std::string pid = kv.first.substr(b, e - b);
                fire("crash_3", pid,
                     "plugin=" + pid + " crashes=" +
                         std::to_string((long long)kv.second));
            }
        }

        // ---- J08b 连接池占用 >80% ----
        if (g_db_proxy) {
            for (const auto& package : g_catalog->snapshot()->plugins) {
                supervisor::PluginSpec spec{package.id, package.so_path};
                auto st = g_db_proxy->poolStat(spec.id);
                if (st.size > 0 && st.inuse * 5 > st.size * 4) {
                    fire("pool_80", spec.id,
                         "plugin=" + spec.id + " pool " +
                             std::to_string(st.inuse) + "/" +
                             std::to_string(st.size));
                }
            }
        }

        // ---- J10 慢查询 >1s（窗口内出现即告警）----
        for (const auto& kv : cur) {
            if (kv.first.rfind("plugin_db_slow_queries_total|{", 0) != 0)
                continue;
            double d = kv.second;
            if (has_prev) {
                auto it = prev.find(kv.first);
                d = (it == prev.end()) ? kv.second : kv.second - it->second;
            }
            if (d > 0) {
                size_t b = kv.first.find("plugin_id=\"");
                if (b == std::string::npos) continue;
                b += 12;
                size_t e = kv.first.find('"', b);
                std::string pid = kv.first.substr(b, e - b);
                fire("slow_query", pid,
                     "plugin=" + pid + " slow_queries(>1s) delta=" +
                         std::to_string((long long)d));
            }
        }

        prev = std::move(cur);
        has_prev = true;
    }
}

// K02 权限闸门：路径前缀 → 所需权限标识（读自 config pluginSandbox.route_perms）
std::vector<std::pair<std::string, std::string>> g_routePerms;
std::mutex g_routePermMu;

// ---- 429 路由级限流（规范 §8：routes[].qps，兜底 resources.qps）----
struct RouteLimit { std::string method, path; int qps; };
std::map<std::string, std::vector<RouteLimit>> g_limits;  // plugin_id → routes
std::map<std::string, int> g_plugin_qps;                  // plugin_id → resources.qps
std::mutex g_qps_mu;
struct QpsWin { long long start_ms = 0; int count = 0; };
std::map<std::string, QpsWin> g_qps_win;                  // key=plugin|method|path

long long nowMsSteady() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// 返回 true=放行；false=超 qps（调用方回 429）
bool allowQps(const std::string& plugin_id, const std::string& method,
              const std::string& path) {
    std::lock_guard<std::mutex> lk(g_qps_mu);
    // 路由级 qps：method+path 精确匹配；未声明路由用 resources.qps 兜底
    int qps = -1;
    std::string key_path = path;
    if (auto it = g_limits.find(plugin_id); it != g_limits.end()) {
        for (const auto& rl : it->second) {
            if (rl.method == method && rl.path == path) { qps = rl.qps; break; }
        }
    }
    if (qps < 0) {
        if (auto it = g_plugin_qps.find(plugin_id); it != g_plugin_qps.end())
            qps = it->second;
        key_path = "*";  // 兜底计数按插件聚合
    }
    if (qps <= 0) return true;  // 未声明/不限流
    std::string key = plugin_id + "|" + method + "|" + key_path;
    long long now = nowMsSteady();
    auto& w = g_qps_win[key];
    if (now - w.start_ms >= 1000) { w.start_ms = now; w.count = 0; }
    if (++w.count > qps) return false;
    return true;
}

// 从 config.json 的 pluginSandbox 节读取配置
struct SbConfig {
    bool enabled = false;
    bool resume_running = true;
    std::string sandbox_secret;
    std::string data_root = "/opt/ruoyi/data";
    std::string log_dir = "/var/log/ruoyi";
    std::string plugins_root = "/opt/ruoyi/plugins";
    std::vector<supervisor::PluginSpec> plugins;
};

SbConfig loadConfig(const AppContext& ctx) {
    SbConfig c;
    if (!ctx.cfgLoader) return c;
    const Json::Value& root = ctx.cfgLoader->raw();
    const Json::Value& sb = root["pluginSandbox"];
    if (sb.isNull()) return c;

    c.enabled = sb.get("enabled", false).asBool();
    c.resume_running = sb.get("resume_running", true).asBool();
    c.sandbox_secret = sb.get("sandbox_secret", "").asString();
    c.data_root = sb.get("data_root", c.data_root).asString();
    c.log_dir = sb.get("log_dir", c.log_dir).asString();
    c.plugins_root = std::filesystem::absolute(sb.get("plugins_root", c.plugins_root).asString()).lexically_normal().string();
    c.data_root = std::filesystem::absolute(c.data_root).lexically_normal().string();
    c.log_dir = std::filesystem::absolute(c.log_dir).lexically_normal().string();

    for (const auto& p : sb["plugins"]) {
        supervisor::PluginSpec spec;
        spec.id = p.get("id", "").asString();
        spec.so = p.get("so", "").asString();
        if (!spec.id.empty() && !spec.so.empty()) c.plugins.push_back(std::move(spec));
    }
    const Json::Value& rp = sb["route_perms"];
    if (rp.isObject()) {
        for (auto it = rp.begin(); it != rp.end(); ++it) {
            g_routePerms.emplace_back(it.key().asString(), (*it).asString());
        }
    }
    return c;
}

// K02：按最长前缀匹配所需权限；admin 或持有该权限则放行
bool checkPerm(const LoginUser& user, const std::string& path) {
    std::string required;
    size_t best = std::string::npos;
    {
        std::lock_guard<std::mutex> lk(g_routePermMu);
        for (const auto& kv : g_routePerms) {
            if (path.compare(0, kv.first.size(), kv.first) == 0) {
                if (best == std::string::npos || kv.first.size() > best) {
                    best = kv.first.size();
                    required = kv.second;
                }
            }
        }
    }
    if (required.empty()) return true;  // 未配置权限要求：登录即可
    if (SecurityUtils::isAdmin(user.userId)) return true;
    for (const auto& p : user.permissions) {
        if (p == required || p == "*") return true;
    }
    return false;
}

drogon::HttpResponsePtr jsonResp(int code, const std::string& msg) {
    Json::Value e;
    e["code"] = code;
    e["msg"] = msg;
    auto response = drogon::HttpResponse::newHttpJsonResponse(e);
    response->setStatusCode(static_cast<drogon::HttpStatusCode>(code));
    return response;
}

// ---- G6：routes[] perm 预注册 → sys_menu（按钮型 menu_type='F'）----
// 规范：路由 perm 未注册进 RBAC 表则永远 403（管理员也无法在角色管理里
// 勾选授权）。此处幂等 upsert：perms 已存在则跳过；角色授予由管理员在
// 角色管理界面完成（sys_role_menu 由 UI 写，本函数不预授权）。
void registerPluginPerms(const std::string& so_path,
                         const std::string& plugin_id) {
    // manifest.json 与 .so 同目录
    std::string mpath = so_path;
    size_t sl = mpath.find_last_of('/');
    mpath = (sl == std::string::npos ? "." : mpath.substr(0, sl)) +
            "/manifest.json";
    std::ifstream f(mpath, std::ios::binary);
    if (!f) return;
    Json::Value root;
    Json::CharReaderBuilder rb;
    std::string errs;
    if (!Json::parseFromStream(rb, f, &root, &errs) || !root.isObject())
        return;
    const Json::Value& routes = root["routes"];
    if (!routes.isArray()) return;

    std::set<std::string> perms;
    std::vector<RouteLimit> rls;
    for (const auto& r : routes) {
        if (r.isMember("perm")) {
            std::string p = r["perm"].asString();
            if (!p.empty()) perms.insert(p);
        }
        // 429：routes[].qps 载入限流表
        if (r.isMember("method") && r.isMember("path")) {
            RouteLimit rl;
            rl.method = r["method"].asString();
            rl.path = r["path"].asString();
            rl.qps = r.get("qps", 0).asInt();
            if (rl.qps > 0) rls.push_back(std::move(rl));
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_qps_mu);
        g_limits[plugin_id] = std::move(rls);
        // 兜底：resources.qps
        if (root.isMember("resources") &&
            root["resources"].isMember("qps"))
            g_plugin_qps[plugin_id] = root["resources"]["qps"].asInt();
    }
    // sys_menu 列：RuoYi 布局；menu_type='F' 为按钮（无前端路由）
    const std::string sql =
        "INSERT INTO sys_menu (menu_name,parent_id,order_num,path,component,"
        "query,is_frame,is_cache,menu_type,visible,status,perms,icon,"
        "create_by,create_time,remark) "
        "SELECT $1,0,0,'','', '', '1','0','F','0','0',$2,'#','plugin-sandbox',"
        "CURRENT_TIMESTAMP,$3 "
        "WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE perms=$2)";
    int n = 0;
    for (const auto& p : perms) {
        std::string name = "plugin:" + plugin_id;
        if (DatabaseService::instance().execParams(
                sql, {name, p, "plugin route perm (auto-registered G6)"}))
            ++n;
    }
    if (n > 0)
        LOG_INFO << "[plugin-sandbox] G6 registered " << n
                 << " route perms for " << plugin_id;
}

bool ensurePluginSchema(const std::string& so_path, const std::string& plugin_id, std::string& error) {
    namespace fs = std::filesystem;
    const auto directory = fs::path(so_path).parent_path();
    auto bounded = [&](const fs::path& path, std::string& output) {
        std::error_code ec;
        if (!fs::is_regular_file(fs::symlink_status(path, ec)) || ec || fs::is_symlink(fs::symlink_status(path, ec))) return false;
        const auto size = fs::file_size(path, ec);
        if (ec || size > 256 * 1024) return false;
        std::ifstream file(path, std::ios::binary);
        output.assign(std::istreambuf_iterator<char>(file), {});
        return !file.bad() && output.size() <= 256 * 1024;
    };
    std::string manifest_raw;
    if (!bounded(directory / "manifest.json", manifest_raw)) { error = "5103 manifest unavailable"; return false; }
    Json::Value manifest; Json::CharReaderBuilder reader;
    std::istringstream input(manifest_raw);
    if (!Json::parseFromStream(reader, input, &manifest, &error)) { error = "5103 invalid manifest"; return false; }
    if (g_database_service) {
        if (manifest["database"].isObject() && manifest["database"]["required"].isBool() &&
            !manifest["database"]["required"].asBool()) {
            std::error_code ec;
            if (manifest["resources"].get("table_count", 0).asInt() != 0 || fs::exists(directory / "schema.json", ec) || ec) {
                error = "5103 database-free plugin must not declare schema"; return false;
            }
            return true; // no database binding, so runtime data calls remain denied
        }
        if (!g_database_service->bindPackage(plugin_id, manifest_raw, error)) return false;
        std::string schema_raw;
        std::error_code ec;
        if (fs::exists(directory / "schema.json", ec) && !bounded(directory / "schema.json", schema_raw)) {
            error = "5103 schema.json unreadable"; return false;
        }
        if (ec) { error = "5103 schema.json path unavailable"; return false; }
        return g_database_service->initializePackage(plugin_id, schema_raw, manifest_raw, error);
    }
    const int count = manifest["resources"].get("table_count", 0).asInt();
    if (count == 0) {
        std::error_code ec;
        if (fs::exists(directory / "schema.json", ec) || ec) { error = "5103 table_count=0 must not include schema.json"; return false; }
        return true;
    }
    if (!g_db_proxy) { error = "5201 schema requires configured plugin database"; return false; }
    std::string schema_raw;
    if (!bounded(directory / "schema.json", schema_raw)) { error = "5103 schema.json required"; return false; }
    return g_db_proxy->applyPackageSchema(plugin_id, schema_raw, manifest_raw, error);
}

// 进程重启恢复：ctl/{id}.json 记录 Running 的插件按原样拉起（resume_running）。
// 与 HTTP start 同一套门禁：catalog Staged + install journal completed +
// ensurePluginSchema（DB 可达才放行，fail-closed）。Stopped/Failed/Backoff
// 不恢复——那是用户或看门狗的明确意图。
void resumeRunningPlugins(const std::string& data_root) {
    namespace fs = std::filesystem;
    const fs::path ctl_dir = fs::path(data_root) / "ctl";
    std::error_code ec;
    if (!fs::is_directory(ctl_dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(ctl_dir, ec)) {
        const fs::path& p = entry.path();
        if (p.extension() != ".json") continue;
        const std::string id = p.stem().string();
        std::ifstream in(p);
        Json::Value st;
        Json::CharReaderBuilder rb;
        if (!Json::parseFromStream(rb, in, &st, nullptr) || !st.isObject()) continue;
        if (st.get("state", "").asString() != "Running") continue;
        std::string err;
        {
            std::lock_guard<std::mutex> operation(g_catalog_ops_mu);
            if (!g_catalog) continue;
            auto package = g_catalog->get(id);
            if (!package || package->state != supervisor::CatalogState::Staged) {
                LOG_WARN << "[plugin-sandbox] resume " << id
                         << ": package not staged, skip";
                continue;
            }
            if (g_install_coordinator) {
                auto installation = g_install_coordinator->read(id, err);
                if (!err.empty()) {
                    LOG_WARN << "[plugin-sandbox] resume " << id
                             << ": journal unreadable: " << err;
                    continue;
                }
                if (installation && installation->phase != "completed") {
                    LOG_WARN << "[plugin-sandbox] resume " << id
                             << ": installation phase=" << installation->phase
                             << " error=" << installation->error << ", skip";
                    continue;
                }
            }
            supervisor::PreparedPlugin verified;
            if (!g_catalog->prepare(id, verified, err) ||
                verified.plugin().so_path != package->so_path) {
                LOG_WARN << "[plugin-sandbox] resume " << id
                         << ": package changed: " << err;
                continue;
            }
            if (!ensurePluginSchema(package->so_path, id, err)) {
                LOG_WARN << "[plugin-sandbox] resume " << id
                         << ": schema/binding failed: " << err;
                continue;
            }
            registerPluginPerms(package->so_path, id);
            supervisor::PluginSpec spec{id, package->so_path};
            const bool ok = g_manager->spawnPlugin(spec, err);
            supervisor::auditWrite(id, "", "OPS:resume", "boot", ok ? 200 : 409, 0);
            if (ok) {
                LOG_INFO << "[plugin-sandbox] resumed plugin=" << id
                         << " (was Running before restart)";
            } else {
                LOG_WARN << "[plugin-sandbox] resume " << id
                         << " spawn failed: " << err;
            }
        }
    }
}

}  // namespace

void init(AppContext& ctx) {
    SbConfig c = loadConfig(ctx);
    // Protect artifacts even when execution is disabled. This guards our file
    // handlers; an independently configured nginx must enforce its own boundary.
    PluginArtifactGuard::configure(c.plugins_root);
    const Json::Value raw = ctx.cfgLoader ? ctx.cfgLoader->raw() : Json::Value(Json::objectValue);
    std::vector<std::string> public_roots = {raw.get("document_root", ".").asString(), "uploads"};
    if (raw["frontend"].get("enabled", false).asBool())
        public_roots.push_back(raw["frontend"].get("dist_path", "./web").asString());
    for (const auto& root : public_roots)
        if (PluginArtifactGuard::overlaps(root))
            throw std::runtime_error("plugin artifact directory overlaps HTTP public root; move plugins_root outside static/upload roots");
    if (!c.enabled) {
        LOG_INFO << "[plugin-sandbox] disabled (config pluginSandbox.enabled=false)";
        return;
    }
    if (c.sandbox_secret.empty()) {
        LOG_ERROR << "[plugin-sandbox] sandbox_secret 为空，跳过启动";
        return;
    }

    g_collector = std::make_unique<supervisor::LogCollector>(c.log_dir);
    g_collector->start();
    // J04/J05：审计日志落盘（audit-YYYYMMDD.jsonl，180 天由 logrotate 清理）
    supervisor::auditInit(c.log_dir + "/audit");
    // J03：探测当前内核降级档位（Landlock ABI 可用 → Tier4，否则 Tier3）
    int host_tier = 3;
    {
        long abi = -1;
#if defined(__NR_landlock_create_ruleset)
        abi = ::syscall(__NR_landlock_create_ruleset, nullptr, 0, 1ULL << 0);
#endif
        host_tier = abi > 0 ? 4 : 3;
        supervisor::metricSetTier(host_tier);
    }
    // J01：:9090 指标端口（config pluginSandbox.metrics_port，默认 9090，0=关闭）
    {
        int mport = 9090;
        if (ctx.cfgLoader) {
            const Json::Value& mp = ctx.cfgLoader->raw()["pluginSandbox"]["metrics_port"];
            if (mp.isInt()) mport = mp.asInt();
        }
        if (mport > 0) {
            g_metrics_run = true;
            g_metrics_thread = std::thread(metricsServerLoop, mport);
        }
    }
    g_manager = std::make_unique<supervisor::SandboxManager>(
        c.sandbox_secret, c.data_root, *g_collector);

    // cgroup v2：config pluginSandbox.cgroup_root（如
    // /sys/fs/cgroup/ruoyi-sandbox）；空 = 不启用（rlimit 兜底）
    {
        const Json::Value& sb = ctx.cfgLoader->raw()["pluginSandbox"];
        std::string cg = sb.get("cgroup_root", "").asString();
        if (!cg.empty()) g_manager->setCgroupRoot(cg);
    }

    // cache_*：宿主进程内 TTL store（规范 §2 cache_get/set/del，key 前缀隔离）
    g_cache_proxy = std::make_unique<supervisor::CacheProxy>();
    g_cache_proxy->start();
    g_manager->setCacheProxy(g_cache_proxy.get());

    // X04：connect 目标强校验应答端（SECCOMP_USER_NOTIF）。
    // 允许表 = 从库 host:port + pluginSandbox.connect.allow[] 附加项；
    // 空表 = 除回环/UNIX 外全部拒绝（fail-closed）。
    g_connect_proxy = std::make_unique<supervisor::ConnectProxy>();
    g_manager->setConnectProxy(g_connect_proxy.get());
    g_connect_proxy->start();

    // Independent native database submodule; host controls configuration/lifetime.
    const auto& database_cfg = ctx.cfgLoader->raw()["pluginSandbox"]["database"];
    if (database_cfg.get("enabled", false).asBool()) {
        g_database_service = std::make_shared<plugindb::DatabaseService>();
        std::string error;
        const std::string path = std::filesystem::absolute(database_cfg.get("config_file", "/etc/ruoyi/plugin-database.json").asString()).lexically_normal().string();
        g_database_config_path = path;
        if (PluginArtifactGuard::denied(path)) throw std::runtime_error("database config must be outside plugin artifacts");
        if (!g_database_service->load(path, error) ||
            !g_database_service->validateStateDirectory(c.plugins_root, error) ||
            !g_database_service->start(error))
            throw std::runtime_error(error);
        supervisor::DbConfig proxy_cfg;
        g_db_proxy = std::make_unique<supervisor::DbProxy>(proxy_cfg);
        g_db_proxy->setDatabaseService(g_database_service);
        g_db_proxy->setTier(host_tier);
        g_db_proxy->start();
        g_manager->setDbProxy(g_db_proxy.get());
    } else {
    // Legacy PG path retained for existing deployments, never a cross-driver fallback.
    {
        const Json::Value& db = ctx.cfgLoader->raw()["pluginSandbox"]["db"];
        supervisor::DbConfig dcfg;
        dcfg.backend = db.get("type", "postgresql").asString();
        std::string driver_error;
        if (!supervisor::requireImplementedBackend(dcfg.backend, driver_error))
            throw std::runtime_error(driver_error);
        dcfg.host = db.get("host", "").asString();
        dcfg.port = db.get("port", 5432).asInt();
        dcfg.dbname = db.get("dbname", "ruoyi_plugin").asString();
        if (const char* pw = std::getenv("RUOYI_PLUGIN_DB_PW"))
            dcfg.password = pw;
        else if (db.isMember("password"))
            dcfg.password = db["password"].asString();
        // G5 影子库试跑用管理员身份（建 schema 权限）
        dcfg.admin_user = db.get("admin_user", "").asString();
        if (const char* apw = std::getenv("RUOYI_PLUGIN_DB_ADMIN_PW"))
            dcfg.admin_password = apw;
        else if (db.isMember("admin_password"))
            dcfg.admin_password = db["admin_password"].asString();
        if (!dcfg.host.empty()) {
            g_db_proxy = std::make_unique<supervisor::DbProxy>(dcfg);
            g_db_proxy->setTier(host_tier);  // 5104：tier≤2 时写操作拒绝
            g_db_proxy->start();
            g_manager->setDbProxy(g_db_proxy.get());
            // X04：把从库地址注入 connect 白名单（沙箱直连场景）
            {
                struct addrinfo hints{}, *res = nullptr;
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_STREAM;
                if (::getaddrinfo(dcfg.host.c_str(), nullptr, &hints, &res) ==
                    0) {
                    for (auto* p = res; p != nullptr; p = p->ai_next) {
                        auto* in =
                            reinterpret_cast<sockaddr_in*>(p->ai_addr);
                        supervisor::ConnectRule rule;
                        rule.addr_hostorder = ntohl(in->sin_addr.s_addr);
                        rule.port = static_cast<uint16_t>(dcfg.port);
                        rule.note = "db replica";
                        g_connect_proxy->addRule(rule);
                    }
                    ::freeaddrinfo(res);
                }
            }
            LOG_INFO << "[plugin-sandbox] db proxy -> " << dcfg.host << ":"
                     << dcfg.port << "/" << dcfg.dbname;
        } else {
            LOG_WARN << "[plugin-sandbox] pluginSandbox.db.host 未配置，"
                        "db_* 将返回 5201";
        }
    }
    }

    // Discovery never executes plugins. Activation is an explicit management action.
    g_plugins_root = c.plugins_root;
    g_catalog = std::make_unique<supervisor::PluginCatalog>(
        c.plugins_root, c.sandbox_secret);
    std::string scan_error;
    if (!g_catalog->scan(scan_error))
        LOG_WARN << "[plugin-sandbox] initial scan: " << scan_error;
    g_specs.clear();
    for (const auto& p : g_catalog->snapshot()->plugins)
        if (p.state == supervisor::CatalogState::Staged)
            g_specs.push_back({p.id, p.so_path});
    if (!c.plugins.empty())
        LOG_WARN << "[plugin-sandbox] legacy plugins[] autostart disabled; use plugins_root and start API";
    g_operations = std::make_unique<supervisor::OperationQueue>();
    const auto install_state = std::filesystem::path(c.data_root) / "install-state";
    if (!std::filesystem::exists(c.data_root))
        throw std::runtime_error("create data_root with sandbox traversal permissions before startup");
    if (!std::filesystem::exists(install_state)) {
        if (::mkdir(install_state.c_str(), 0700) != 0)
            throw std::runtime_error("cannot create private installation state directory");
    }
    if (PluginArtifactGuard::overlaps(install_state))
        throw std::runtime_error("installation state overlaps plugin artifacts");
    g_install_coordinator = std::make_unique<plugindb::InstallCoordinator>(install_state.string());
    g_manager->startReaper();
    // J08-J10：告警评估线程（30s 周期）
    g_inited = true;
    g_resume_running = c.resume_running;
    if (g_resume_running)
        resumeRunningPlugins(c.data_root);
    g_alert_run = true;
    g_alert_thread = std::thread(alertLoop);
    LOG_INFO << "[plugin-sandbox] started, plugins=" << c.plugins.size();
}

// ---- G5 影子库试跑（规范 §3.2 #8）：schema.json → DDL → dryrun schema ----
// 类型白名单已在 install_gate 校验过，这里直接映射 PG 类型。
std::string buildSchemaDdl(const Json::Value& schema,
                           const std::string& plugin_id) {
    std::string ddl;
    const Json::Value& tables = schema["tables"];
    if (!tables.isArray()) return ddl;
    for (const auto& t : tables) {
        std::string tname = t.get("name", "").asString();
        if (tname.empty()) continue;
        ddl += "CREATE TABLE " + tname + " (";
        bool first = true;
        const Json::Value& cols = t["columns"];
        if (cols.isArray()) {
            for (const auto& c : cols) {
                std::string cn = c.get("name", "").asString();
                std::string ct = c.get("type", "").asString();
                if (cn.empty() || ct.empty()) continue;
                if (!first) ddl += ", ";
                first = false;
                ddl += cn + " " + ct;
                if (c.get("primary_key", false).asBool()) ddl += " PRIMARY KEY";
                if (c.isMember("not_null") && c["not_null"].asBool())
                    ddl += " NOT NULL";
            }
        }
        // 宿主自动追加 plugin_id 列（规范 §3.2 #6）
        if (!first) ddl += ", ";
        ddl += "plugin_id varchar(64) NOT NULL DEFAULT '" + plugin_id + "'";
        ddl += ");";
    }
    return ddl;
}

void shadowDryRun(const std::string& so_path,
                  const std::string& plugin_id) {
    if (!g_db_proxy) return;  // 无从库配置 → 跳过（门禁已结构校验）
    std::string dir = so_path.substr(0, so_path.find_last_of('/') + 1);
    // schema_version=="1" 才有 schema.json
    std::ifstream mf(dir + "manifest.json", std::ios::binary);
    if (!mf) return;
    Json::Value mroot;
    Json::CharReaderBuilder rb;
    std::string errs;
    if (!Json::parseFromStream(rb, mf, &mroot, &errs) || !mroot.isObject())
        return;
    if (mroot.get("schema_version", "").asString() != "1") return;
    std::ifstream sf(dir + "schema.json", std::ios::binary);
    if (!sf) return;
    Json::Value sroot;
    if (!Json::parseFromStream(rb, sf, &sroot, &errs) || !sroot.isObject())
        return;
    std::string ddl = buildSchemaDdl(sroot, plugin_id);
    if (ddl.empty()) return;
    std::string err;
    if (!g_db_proxy->shadowApply(plugin_id, ddl, err)) {
        LOG_WARN << "[plugin-sandbox] G5 shadow dry-run FAIL " << plugin_id
                 << ": " << err;
        supervisor::auditWrite(plugin_id, "", "G5_SHADOW_FAIL", "-", 5103, 0);
    } else {
        LOG_INFO << "[plugin-sandbox] G5 shadow dry-run OK " << plugin_id;
    }
}

void registerPerms() {
    // G6：DB 就绪后（StartupAdvice 之后）把各插件 routes[] perm 幂等
    // 注册进 sys_menu。失败仅 WARN——角色授权可稍后由管理员手工补。
    if (!g_manager) return;
    for (const auto& spec : g_specs) {
        registerPluginPerms(spec.so, spec.id);
        // Database plans are validated by install_gate and applied only by an
        // explicit install/start operation; discovery never executes package DDL.
    }
}

void registerRoutes(AppContext&) {
    // /api/plugin/{id}/{rest...} → 鉴权(K01 主程序 TokenService) → 权限(K02) → 转发(K03)
    // 与 FrontendHost 一致：handler 只收 (req, cb)，路径在内部解析，不依赖捕获参数
    drogon::app().registerHandlerViaRegex(
        R"(/api/plugin/[^/]+(?:/.*)?)",
        [](const drogon::HttpRequestPtr& req,
           std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            if (!g_inited || !g_manager) {
                callback(jsonResp(503, "plugin sandbox not initialized"));
                return;
            }

            // 解析 /api/plugin/{id}/{rest}
            const std::string prefix = "/api/plugin/";
            std::string full_path = req->path();
            if (full_path.size() <= prefix.size()) {
                callback(jsonResp(404, "plugin id required"));
                return;
            }
            std::string sub = full_path.substr(prefix.size());
            size_t slash = sub.find('/');
            std::string plugin_id = (slash == std::string::npos) ? sub : sub.substr(0, slash);
            std::string rest = (slash == std::string::npos) ? "/" : sub.substr(slash);
            if (plugin_id.empty()) {
                callback(jsonResp(404, "plugin id required"));
                return;
            }

            // Route declaration is checked before user authentication. Unknown routes
            // are never made public, including for administrators.
            auto package = g_catalog ? g_catalog->get(plugin_id)
                                     : std::optional<supervisor::CatalogPlugin>{};
            std::optional<supervisor::CatalogRoute> policy;
            if (package && package->state == supervisor::CatalogState::Staged) {
                for (const auto& route : package->routes)
                    if (route.method == std::string(req->methodString()) && route.path == rest) {
                        policy = route;
                        break;
                    }
            }
            if (!policy) { callback(jsonResp(403, "route not registered")); return; }
            auto user = TokenService::instance().getLoginUser(req);
            if (policy->auth != supervisor::CatalogAuth::Public && !user) {
                callback(jsonResp(401, "未授权")); return;
            }
            if (policy->auth == supervisor::CatalogAuth::Permission) {
                bool allowed = SecurityUtils::isAdmin(user->userId);
                for (const auto& permission : user->permissions)
                    if (permission == policy->perm || permission == "*") allowed = true;
                if (!allowed) { callback(jsonResp(403, "权限不足")); return; }
            }
            // Anonymous public calls carry no forged user identity. SandboxToken
            // remains mandatory independently of end-user authentication.
            std::string uid = user ? std::to_string(user->userId) : "";
            std::string dept = user ? std::to_string(user->deptId) : "";
            std::string roles;
            if (user) for (size_t i = 0; i < user->roles.size(); ++i) {
                if (i) roles += ",";
                roles += user->roles[i];
            }
            std::string body = std::string(req->body());
            std::string ctype = req->getHeader("content-type");
            std::string trace = req->getHeader("X-Trace-Id");

            // ---- 429：路由级限流（routes[].qps，未声明走 resources.qps）----
            if (!allowQps(plugin_id, std::string(req->methodString()), rest)) {
                callback(jsonResp(429, "rate limit exceeded"));
                return;
            }

            // ---- K03：转发进沙箱 ----
            auto fwd_start = std::chrono::steady_clock::now();
            ruoyi_sandbox::ForwardResult fr = ruoyi_sandbox::forwardToPlugin(
                *g_manager, plugin_id,
                std::string(req->methodString()), rest,
                std::string(req->query()), body, ctype,
                uid, roles, dept, trace);
            // J02：插件级请求计数 + 耗时分布（J08 错误率告警的数据源）
            double fwd_ms = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - fwd_start)
                                .count();
            supervisor::metricPluginRequest(plugin_id, fr.status, fwd_ms);

            auto resp = drogon::HttpResponse::newHttpResponse();
            resp->setStatusCode(static_cast<drogon::HttpStatusCode>(fr.status));
            resp->setContentTypeString(fr.content_type);
            resp->setBody(std::move(fr.body));
            callback(resp);
        },
        {drogon::Get, drogon::Post, drogon::Put, drogon::Delete});

    // ---- 阶段 5：生命周期管理端点（契约 V01-V05，仅 admin）----
    // POST /api/plugin-sandbox/{id}/drain     代际排空（inflight 归零→Stopped，5s 超时→Failed）
    // POST /api/plugin-sandbox/{id}/reload    ⑦ 热重启（A01-g，W11 允许的唯一重启形态）
    // POST /api/plugin-sandbox/{id}/uninstall 卸载（visible=0，data 目录保留 V05）
    // W11：网页端禁止 kill/硬重启/升降档 —— Failed→重生（reset）已下线，
    //       硬重启/kill/tier 只走 `ruoyi-cpp ctl` 带外通道（spec §4）
    auto adminGuard = [](const drogon::HttpRequestPtr& req,
                         std::function<void(const drogon::HttpResponsePtr&)>& cb,
                         std::function<void()>&& action) {
        auto user = TokenService::instance().getLoginUser(req);
        if (!user.has_value()) { cb(jsonResp(401, "未授权")); return; }
        if (!SecurityUtils::isAdmin(user->userId)) {
            cb(jsonResp(403, "权限不足"));
            return;
        }
        if (!g_manager) { cb(jsonResp(503, "not initialized")); return; }
        action();
    };

    auto lifecycleHandler = [&](const char* verb) {
        return [verb, adminGuard](const drogon::HttpRequestPtr& req,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            // 路径：/api/plugin-sandbox/{id}/{verb}
            const std::string p = "/api/plugin-sandbox/";
            std::string rest = req->path().substr(p.size());
            size_t slash = rest.find('/');
            std::string pid = slash == std::string::npos ? rest : rest.substr(0, slash);
            if (pid.empty()) { callback(jsonResp(404, "plugin id required")); return; }

            adminGuard(req, callback, [&]() {
                if (!g_operations) { callback(jsonResp(503, "operation queue unavailable")); return; }
                std::string reason = "manual_console";
                if (auto body = req->getJsonObject(); body && body->isMember("reason")) {
                    if (!(*body)["reason"].isString()) { callback(jsonResp(400, "reason must be a string")); return; }
                    reason = (*body)["reason"].asString();
                }
                if (reason.empty() || reason.size() > 256 || reason.find_first_of("\r\n") != std::string::npos ||
                    reason.find('\0') != std::string::npos) {
                    callback(jsonResp(400, "invalid reason")); return;
                }
                const std::string action(verb);
                auto actor_user = TokenService::instance().getLoginUser(req);
                if (!actor_user) { callback(jsonResp(401, "登录状态已失效")); return; }
                const std::string actor = std::to_string(actor_user->userId);
                auto accepted = g_operations->submit(pid, action, actor,
                    [pid, action, reason, actor](const std::string& operation_id) {
                        supervisor::OperationTaskResult result;
                        std::string err;
                        auto finish = [&](bool success, const std::string& error, bool unknown = false) {
                            result.success = success; result.error = error; result.unknown = unknown;
                            supervisor::auditWrite(pid, operation_id, "OPS:" + action,
                                                   "actor=" + actor, success ? 200 : (unknown ? 504 : 409), 0);
                            return result;
                        };
                        if (action == "install" || action == "update" || action == "reinstall") {
                            std::lock_guard<std::mutex> operation(g_catalog_ops_mu);
                            supervisor::PreparedPlugin candidate;
                            if (!g_catalog->prepare(pid, candidate, err)) return finish(false, err);
                            if (!g_install_coordinator) return finish(false, "installation coordinator unavailable");
                            plugindb::Hooks hooks;
                            hooks.initialize = [&](std::string& init_error) {
                                // Eligibility is checked before any database side effect.
                                Json::Value states; Json::CharReaderBuilder reader;
                                std::istringstream input(g_manager->statusJson());
                                if (!Json::parseFromStream(reader, input, &states, &init_error)) return false;
                                bool eligible = action == "install";
                                for (const auto& r : states) if (r["id"].asString() == pid) {
                                    const auto state = r["state"].asString();
                                    const bool stopped = r["pid"].asInt() <= 0 && r["inflight"].asInt() == 0;
                                    eligible = stopped && (action == "update" ? r["visible"].asBool() && (state == "Stopped" || state == "Staged") :
                                        action == "reinstall" ? ((!r["visible"].asBool() && state == "Stopped") ||
                                            (r["visible"].asBool() && state == "Staged")) : state == "Staged");
                                }
                                if (!eligible) { init_error = "package not eligible for stopped installation"; return false; }
                                supervisor::PreparedPlugin current;
                                if (!g_catalog->prepare(pid, current, init_error) || current.digest() != candidate.digest()) {
                                    init_error = "package changed during installation"; return false;
                                }
                                return ensurePluginSchema(candidate.plugin().so_path, pid, init_error);
                            };
                            hooks.publish = [&](std::string& publish_error) {
                                return g_catalog->publish(candidate,
                                    [&](const supervisor::CatalogPlugin& package, std::string& stage_error) {
                                        // A completed same-package staging may be replayed after a
                                        // lost journal fsync: do not load or start code during replay.
                                        Json::Value states; Json::CharReaderBuilder reader;
                                        std::istringstream input(g_manager->statusJson());
                                        if (!Json::parseFromStream(reader, input, &states, &stage_error)) return false;
                                        std::string mode = action;
                                        for (const auto& r : states)
                                            if (r["id"].asString() == pid && r["state"].asString() == "Staged" && r["visible"].asBool()) mode = "update";
                                        return g_manager->stagePackage({package.id, package.so_path}, mode, stage_error);
                                    }, publish_error);
                            };
                            bool committed = g_install_coordinator->run(pid, candidate.digest(), operation_id, hooks, err);
                            if (!committed) return finish(false, err);
                            // Permission grants are never automatic. Registration is
                            // idempotent and old permission points are not deleted.
                            registerPluginPerms(candidate.plugin().so_path, pid);
                            Json::Value published;
                            published["id"] = pid;
                            published["version"] = candidate.plugin().version;
                            published["state"] = "Staged";
                            published["started"] = false;
                            result.result_json = published.toStyledString();
                            return finish(true, "");
                        }
                        if (action == "start") {
                            std::lock_guard<std::mutex> operation(g_catalog_ops_mu);
                            auto package = g_catalog->get(pid);
                            if (!package || package->state != supervisor::CatalogState::Staged)
                                return finish(false, "plugin not discovered or invalid");
                            Json::Value states; Json::CharReaderBuilder rb;
                            std::istringstream input(g_manager->statusJson());
                            if (!Json::parseFromStream(rb, input, &states, &err))
                                return finish(false, "cannot determine runtime state");
                            for (const auto& r : states) if (r["id"].asString() == pid) {
                                const auto state = r["state"].asString();
                                if (state != "Stopped" && state != "Staged" && state != "Absent")
                                    return finish(false, "start requires stopped plugin; Failed recovery is out-of-band");
                            }
                            if (g_install_coordinator) {
                                auto installation = g_install_coordinator->read(pid, err);
                                if (!err.empty()) return finish(false, "installation journal unavailable");
                                if (installation && installation->phase != "completed")
                                    return finish(false, "installation incomplete; retry the same install/update/reinstall before start");
                            }
                            supervisor::PreparedPlugin verified;
                            if (!g_catalog->prepare(pid, verified, err)) return finish(false, err);
                            if (verified.plugin().version != package->version) return finish(false, "package changed; update before start");
                            if (!ensurePluginSchema(package->so_path, package->id, err)) return finish(false, err);
                            registerPluginPerms(package->so_path, package->id);
                            bool ok = g_manager->spawnPlugin({package->id, package->so_path}, err);
                            return finish(ok, err);
                        }
                        if (action == "uninstall") {
                            bool ok = g_manager->uninstallPlugin(pid, err);
                            return finish(ok, err);
                        }
                        if (action == "reload") {
                            if (!g_manager->requestReload(pid, reason, operation_id, err)) {
                                const auto receipt = g_manager->reloadReceipt(pid, operation_id);
                                return finish(false, err, !receipt.operation_id.empty() &&
                                    receipt.gen > 0 && receipt.state == supervisor::ReloadState::Unknown);
                            }
                        } else if (!g_manager->drainPlugin(pid, err)) return finish(false, err);
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                        while (std::chrono::steady_clock::now() < deadline) {
                            if (action == "reload") {
                                auto receipt = g_manager->reloadReceipt(pid, operation_id);
                                if (receipt.state == supervisor::ReloadState::Succeeded ||
                                    receipt.state == supervisor::ReloadState::Failed) {
                                    result.result_json = receipt.report;
                                    return finish(receipt.state == supervisor::ReloadState::Succeeded,
                                                  receipt.rc == 0 ? "" : "plugin_reload rc=" + std::to_string(receipt.rc));
                                }
                                if (receipt.state == supervisor::ReloadState::Unknown)
                                    return finish(false, "reload receipt lost or generation changed", true);
                            } else {
                                Json::Value states; Json::CharReaderBuilder rb;
                                std::istringstream input(g_manager->statusJson());
                                if (!Json::parseFromStream(rb, input, &states, &err))
                                    return finish(false, "cannot determine stop outcome", true);
                                for (const auto& r : states) if (r["id"].asString() == pid) {
                                    if (r["state"].asString() == "Failed") return finish(false, "plugin entered Failed");
                                    if (r["state"].asString() == "Stopped" && r["pid"].asInt() <= 0)
                                        return finish(true, "");
                                }
                            }
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        }
                        return finish(false, "execution deadline exceeded; inspect plugin before retrying", true);
                    });
                if (!accepted) { callback(jsonResp(409, accepted.error)); return; }
                supervisor::auditWrite(pid, accepted.id, "OPS_ACCEPT:" + action, "actor=" + actor, 202, 0);
                Json::Value response;
                response["code"] = 202; response["operation_id"] = accepted.id;
                response["status_url"] = "/api/plugin-sandbox/operations/" + accepted.id;
                auto http = drogon::HttpResponse::newHttpJsonResponse(response);
                http->setStatusCode(drogon::k202Accepted);
                callback(http);
            });
        };
    };

    for (const char* verb : {"install", "update", "reinstall", "start", "drain", "reload", "uninstall"}) {
        drogon::app().registerHandlerViaRegex(
            std::string("/api/plugin-sandbox/[^/]+/") + verb,
            lifecycleHandler(verb), {drogon::Post});
    }

    drogon::app().registerHandlerViaRegex(
        R"(/api/plugin-sandbox/operations/[a-f0-9]+)",
        [](const drogon::HttpRequestPtr& req,
           std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            auto user = TokenService::instance().getLoginUser(req);
            if (!user) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_operations) { cb(jsonResp(503, "operation queue unavailable")); return; }
            const auto path = req->path();
            auto record = g_operations->get(path.substr(path.find_last_of('/') + 1));
            if (!record) { cb(jsonResp(404, "operation not found or expired")); return; }
            Json::Value response, data;
            data["id"] = record->id; data["plugin_id"] = record->plugin_id;
            data["verb"] = record->verb; data["actor"] = record->actor;
            data["state"] = supervisor::OperationQueue::stateName(record->state);
            data["error"] = record->error;
            data["created_at_ms"] = Json::Int64(record->created_at_ms);
            data["started_at_ms"] = Json::Int64(record->started_at_ms);
            data["finished_at_ms"] = Json::Int64(record->finished_at_ms);
            if (!record->result_json.empty()) {
                Json::CharReaderBuilder rb; std::string errors;
                std::istringstream input(record->result_json);
                if (!Json::parseFromStream(rb, input, &data["result"], &errors))
                    data["result"] = record->result_json;
            }
            response["code"] = 200; response["data"] = data;
            cb(drogon::HttpResponse::newHttpJsonResponse(response));
        }, {drogon::Get});

    drogon::app().registerHandlerViaRegex(R"(/api/plugin-sandbox/installations/[^/]+)",
        [](const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            auto user = TokenService::instance().getLoginUser(req);
            if (!user) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_install_coordinator) { cb(jsonResp(503, "installation coordinator unavailable")); return; }
            const auto path = req->path(); std::string error;
            auto record = g_install_coordinator->read(path.substr(path.find_last_of('/') + 1), error);
            if (!error.empty()) { cb(jsonResp(409, "installation journal busy or unavailable")); return; }
            if (!record) { cb(jsonResp(404, "installation not found")); return; }
            Json::Value data, response;
            data["plugin_id"] = record->id; data["package_digest"] = record->digest;
            data["operation_id"] = record->op; data["phase"] = record->phase; data["error"] = record->error;
            response["code"] = 200; response["data"] = data;
            cb(drogon::HttpResponse::newHttpJsonResponse(response));
        }, {drogon::Get});

    drogon::app().registerHandler("/api/plugin-sandbox/database/config",
        [](const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            const auto user = TokenService::instance().getLoginUser(req);
            if (!user) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_database_service || !g_operations || g_database_config_path.empty()) { cb(jsonResp(503, "database module disabled")); return; }
            if (req->method() == drogon::Get) {
                auto response = drogon::HttpResponse::newHttpResponse();
                response->setContentTypeCode(drogon::CT_APPLICATION_JSON);
                response->setBody(g_database_service->safeConfigJson()); cb(response); return;
            }
            if (req->body().size() > 256 * 1024 || !req->getJsonObject()) { cb(jsonResp(400, "invalid configuration JSON")); return; }
            const std::string raw(req->body());
            auto accepted = g_operations->submit("database-config", "config_replace", std::to_string(user->userId),
                [raw](const std::string& id) {
                    supervisor::OperationTaskResult result;
                    std::lock_guard<std::mutex> operation(g_catalog_ops_mu);
                    Json::Value states; Json::CharReaderBuilder reader; std::string error;
                    std::istringstream input(g_manager->statusJson());
                    if (!Json::parseFromStream(reader, input, &states, &error)) { result.error = "runtime state unavailable"; return result; }
                    for (const auto& record : states) {
                        const auto state = record["state"].asString();
                        if (record["pid"].asInt() > 0 || record["inflight"].asInt() != 0 || state == "Backoff" || state == "Starting" || state == "Draining") {
                            result.error = "stop all plugin generations before configuration replacement"; return result;
                        }
                    }
                    // Validate a private sibling candidate; leave the active service untouched.
                    const auto path = std::filesystem::path(g_database_config_path);
                    const auto temp = path.parent_path() / (".database-candidate-" + id);
                    int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
                    if (fd < 0) { result.error = "cannot stage private configuration"; return result; }
                    struct Temp { int fd; std::filesystem::path path; ~Temp(){ if(fd>=0)::close(fd); ::unlink(path.c_str()); } } cleanup{fd,temp};
                    size_t written = 0;
                    while (written < raw.size()) {
                        ssize_t n = ::write(fd,raw.data()+written,raw.size()-written);
                        if (n < 0 && errno == EINTR) continue;
                        if (n <= 0) { result.error = "configuration write failed"; return result; }
                        written += static_cast<size_t>(n);
                    }
                    auto candidate = std::make_shared<plugindb::DatabaseService>();
                    if (!candidate->load(temp.string(), error) || !candidate->validateStateDirectory(g_plugins_root,error) || !candidate->start(error)) {
                        result.error = error; return result;
                    }
                    std::string previous;
                    if (!plugindb::readPrivateConfig(g_database_config_path, previous,error)) { result.error=error; return result; }
                    if (!plugindb::replacePrivateConfig(g_database_config_path,raw,error)) {
                        result.error=error; result.unknown=true; return result;
                    }
                    // Proxy is stopped before replacing its service pointer. All plugins
                    // are stopped, so no transaction or SDK channel is migrated.
                    g_db_proxy->stop();
                    auto old = g_database_service;
                    g_db_proxy->setDatabaseService(candidate);
                    g_database_service = candidate;
                    g_db_proxy->start();
                    old->stop();
                    result.success=true;
                    supervisor::auditWrite("database",id,"CONFIG_REPLACE","credentials omitted",200,0);
                    return result;
                });
            if (!accepted) { cb(jsonResp(409,accepted.error)); return; }
            Json::Value body; body["code"]=202; body["operation_id"]=accepted.id;
            body["status_url"]="/api/plugin-sandbox/operations/"+accepted.id;
            auto response=drogon::HttpResponse::newHttpJsonResponse(body);
            response->setStatusCode(drogon::k202Accepted); cb(response);
        }, {drogon::Get,drogon::Put});

    drogon::app().registerHandler("/api/plugin-sandbox/database/sources",
        [](const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            const auto user = TokenService::instance().getLoginUser(req);
            if (!user) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_database_service) { cb(jsonResp(503, "database module disabled")); return; }
            Json::Value data, response; Json::CharReaderBuilder reader; std::string error;
            std::istringstream input(g_database_service->sourcesJson());
            if (!Json::parseFromStream(reader, input, &data, &error)) { cb(jsonResp(503, "database state unavailable")); return; }
            response["code"] = 200; response["data"] = data;
            cb(drogon::HttpResponse::newHttpJsonResponse(response));
        }, {drogon::Get});
    drogon::app().registerHandlerViaRegex(R"(/api/plugin-sandbox/database/status/[^/]+)",
        [](const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            const auto user = TokenService::instance().getLoginUser(req);
            if (!user) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_database_service) { cb(jsonResp(503, "database module disabled")); return; }
            const auto path = req->path(); const auto id = path.substr(path.find_last_of('/') + 1);
            Json::Value data, response; Json::CharReaderBuilder reader; std::string error;
            std::istringstream input(g_database_service->statusJson(id));
            if (!Json::parseFromStream(reader, input, &data, &error)) { cb(jsonResp(503, "database state unavailable")); return; }
            if (data.isNull()) { cb(jsonResp(404, "plugin database binding not found")); return; }
            response["code"] = 200; response["data"] = data;
            cb(drogon::HttpResponse::newHttpJsonResponse(response));
        }, {drogon::Get});
    drogon::app().registerHandlerViaRegex(R"(/api/plugin-sandbox/database/probe/[^/]+)",
        [](const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            const auto user = TokenService::instance().getLoginUser(req);
            if (!user) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_database_service || !g_operations) { cb(jsonResp(503, "database module disabled")); return; }
            const auto path = req->path(); const auto source = path.substr(path.find_last_of('/') + 1);
            auto accepted = g_operations->submit("database-probe:" + source, "probe", std::to_string(user->userId),
                [source](const std::string&) {
                    supervisor::OperationTaskResult result;
                    result.success = g_database_service->probeSource(source, result.error);
                    return result;
                });
            if (!accepted) { cb(jsonResp(409, accepted.error)); return; }
            Json::Value body; body["code"] = 202; body["operation_id"] = accepted.id;
            body["status_url"] = "/api/plugin-sandbox/operations/" + accepted.id;
            auto response = drogon::HttpResponse::newHttpJsonResponse(body);
            response->setStatusCode(drogon::k202Accepted); cb(response);
        }, {drogon::Post});

    // Incremental discovery preserves policies of every existing runtime record;
    // adding a new plugin must not rewrite an already loaded plugin's routes.
    drogon::app().registerHandler("/api/plugin-sandbox/plugins",
        [](const drogon::HttpRequestPtr& req,
           std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            auto u = TokenService::instance().getLoginUser(req);
            if (!u) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(u->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_catalog || !g_manager) { cb(jsonResp(503, "not initialized")); return; }
            Json::Value result, items(Json::arrayValue), runtime;
            Json::CharReaderBuilder reader; std::string errors;
            std::istringstream input(g_manager->statusJson());
            Json::parseFromStream(reader, input, &runtime, &errors);
            auto snapshot = g_catalog->snapshot();
            for (const auto& p : snapshot->plugins) {
                Json::Value item;
                item["id"] = p.id; item["version"] = p.version;
                item["valid"] = p.state == supervisor::CatalogState::Staged;
                item["state"] = item["valid"].asBool() ? "Staged" : "Invalid";
                item["error"] = p.invalid_reason;
                for (const auto& r : runtime) if (r["id"].asString() == p.id) {
                    item["runtime"] = r;
                    item["state"] = r["state"];
                    item["visible"] = r.get("visible", true);
                }                item["warnings"] = Json::Value(Json::arrayValue);
                for (const auto& warning : p.warnings) item["warnings"].append(warning);
                Json::Value routes(Json::arrayValue);
                for (const auto& r : p.routes) {
                    Json::Value route; route["method"] = r.method; route["path"] = r.path;
                    route["auth"] = r.auth == supervisor::CatalogAuth::Public ? "public" :
                        r.auth == supervisor::CatalogAuth::Login ? "login" : "permission";
                    route["perm"] = r.perm; routes.append(route);
                }
                item["routes"] = routes; items.append(item);
            }
            result["code"] = 200; result["data"] = items;
            result["generation"] = Json::UInt64(snapshot->generation);
            cb(drogon::HttpResponse::newHttpJsonResponse(result));
        }, {drogon::Get});

    drogon::app().registerHandler("/api/plugin-sandbox/scan",
        [](const drogon::HttpRequestPtr& req,
           std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
            auto u = TokenService::instance().getLoginUser(req);
            if (!u) { cb(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(u->userId)) { cb(jsonResp(403, "权限不足")); return; }
            if (!g_catalog || !g_manager) { cb(jsonResp(503, "not initialized")); return; }
            std::lock_guard<std::mutex> operation(g_catalog_ops_mu);
            Json::Value runtime; Json::CharReaderBuilder rb; std::string err;
            std::istringstream input(g_manager->statusJson());
            if (!Json::parseFromStream(rb, input, &runtime, &err)) {
                cb(jsonResp(503, "cannot determine runtime state")); return;
            }
            std::set<std::string> pinned;
            for (const auto& r : runtime) {
                const std::string state = r["state"].asString();
                // Preserve any existing generation, including Failed records whose
                // process or requests may still be retiring. Only new IDs change.
                if (state != "Absent") pinned.insert(r["id"].asString());
            }
            if (!g_catalog->scan(err, pinned)) { cb(jsonResp(409, err)); return; }
            g_specs.clear();
            for (const auto& p : g_catalog->snapshot()->plugins)
                if (p.state == supervisor::CatalogState::Staged) {
                    g_specs.push_back({p.id, p.so_path});
                    if (std::find(pinned.begin(), pinned.end(), p.id) == pinned.end())
                        registerPluginPerms(p.so_path, p.id);
                }
            cb(jsonResp(200, "scan complete; plugins are not started"));
        }, {drogon::Post});

    // J01：Prometheus 指标（admin；完整版独立 :9090 端口为运维侧配置）
    drogon::app().registerHandler(
        "/api/plugin-sandbox/metrics",
        [](const drogon::HttpRequestPtr& req,
           std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            auto user = TokenService::instance().getLoginUser(req);
            if (!user.has_value()) { callback(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) {
                callback(jsonResp(403, "权限不足"));
                return;
            }
            auto resp = drogon::HttpResponse::newHttpResponse();
            resp->setContentTypeCode(drogon::CT_TEXT_PLAIN);
            resp->setBody(supervisor::Metrics::instance().render());
            callback(resp);
        },
        {drogon::Get});

    // C22 /admin/health：真实值健康检查——tier / sandboxes_running /
    // failed_plugins / db_pool_used,total 全部取运行时真值，
    // 任何一项写死常量即验收挂（防"永远 ok"自欺）
    drogon::app().registerHandler(
        "/admin/health",
        [](const drogon::HttpRequestPtr& req,
           std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            auto user = TokenService::instance().getLoginUser(req);
            if (!user.has_value()) { callback(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) {
                callback(jsonResp(403, "权限不足"));
                return;
            }
            int running = 0, failed = 0;
            int tier = 0;
            bool observed_tier = false;
            if (g_manager) {
                // statusJson 是真实状态机快照，逐条计数（不缓存）
                Json::Value arr;
                Json::CharReaderBuilder rb;
                std::string sj = g_manager->statusJson();
                std::istringstream iss(sj);
                std::string errs;
                if (Json::parseFromStream(rb, iss, &arr, &errs) &&
                    arr.isArray()) {
                    for (const auto& r : arr) {
                        std::string st = r.get("state", "").asString();
                        if (st == "Running" || st == "Draining" ||
                            st == "Starting")
                            ++running;
                        if (st == "Running" || st == "Draining" || st == "Starting") {
                            const int actual = r.get("actual_tier", 0).asInt();
                            tier = observed_tier ? std::min(tier, actual) : actual;
                            observed_tier = true;
                        }
                        if (st == "Failed") ++failed;
                    }
                }
            }
            // No running instance => tier 0 (unobserved), never fabricated Tier4.

            int pool_used = 0, pool_total = 0;
            if (g_db_proxy) {
                auto gp = g_db_proxy->globalPool();
                pool_used = gp.first;
                pool_total = gp.second;
            }
            Json::Value h;
            h["ok"] = (failed == 0);
            h["tier"] = tier;
            h["watchdog"] = g_manager->watchdogBlind() ? "blind" : "ok";
            h["sandboxes_running"] = running;
            h["failed_plugins"] = failed;
            h["db_pool_used"] = pool_used;
            h["db_pool_total"] = pool_total;
            auto resp = drogon::HttpResponse::newHttpResponse();
            resp->setStatusCode(failed == 0 ? drogon::k200OK
                                            : drogon::k503ServiceUnavailable);
            Json::StreamWriterBuilder wb;
            wb["indentation"] = "";
            resp->setContentTypeCode(drogon::CT_APPLICATION_JSON);
            resp->setBody(Json::writeString(wb, h));
            callback(resp);
        },
        {drogon::Get});

    // 沙箱状态查询（管理面最小实现；完整管理页为阶段 6，契约 J06）
    drogon::app().registerHandler(
        "/api/plugin-sandbox/status",
        [](const drogon::HttpRequestPtr& req,
           std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            auto user = TokenService::instance().getLoginUser(req);
            if (!user.has_value()) { callback(jsonResp(401, "未授权")); return; }
            if (!SecurityUtils::isAdmin(user->userId)) {
                callback(jsonResp(403, "权限不足"));
                return;
            }
            if (!g_manager) { callback(jsonResp(503, "not initialized")); return; }
            auto resp = drogon::HttpResponse::newHttpResponse();
            resp->setContentTypeCode(drogon::CT_APPLICATION_JSON);
            resp->setBody(g_manager->statusJson());
            callback(resp);
        },
        {drogon::Get});
}

void shutdown() {
    std::lock_guard<std::mutex> shutdown_lock(g_shutdown_mu);
    g_inited = false; // reject new business dispatch before draining resources
    g_alert_run = false;
    g_metrics_run = false;
    g_alert_cv.notify_all();
    if (g_alert_thread.joinable()) g_alert_thread.join();
    if (g_metrics_thread.joinable()) g_metrics_thread.join();
    if (g_operations) {
        g_operations->shutdown();  // cancel queued work and join before manager/proxies die
        g_operations.reset();
    }
    g_alert_run = false;   // J08-J10 告警线程
    g_metrics_run = false;
    if (g_manager) {
        g_manager->shutdownAll();   // P06：SIGHUP → 1s → SIGKILL
        g_manager->stopReaper();
    }
    if (g_collector) g_collector->stop();
    g_manager.reset();
    g_db_proxy.reset();     // Z12：先停代理（fd 已随子进程退出关闭）
    if (g_database_service) g_database_service->stop();
    g_database_service.reset();
    g_cache_proxy.reset();  // cache 通道同理
    if (g_connect_proxy) g_connect_proxy->stop();  // X04：notify fd 全关
    g_connect_proxy.reset();
    g_collector.reset();
    g_catalog.reset();
    g_install_coordinator.reset();
    g_specs.clear();
    g_inited = false;
}

}  // namespace pluginsandbox

#endif  // RUOYI_PLUGIN_SANDBOX
