// ============================================================================
// sandbox_manager.h — 宿主侧沙箱管理器
// 契约锚点：
//   P02/W01 只使用 posix_spawn          P03 fd3 端口回传（超时 5000ms）
//   V01 状态机                          V03 崩溃退避 1s→2s→4s→8s→16s
//   W08 最多重启 5 次 → Failed          INV01 同一 plugin_id 单活跃代际
//   P06 宿主退出 SIGHUP → 1000ms → SIGKILL
// ============================================================================
#pragma once

#include <sys/types.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace supervisor {

class LogCollector;
class DbProxy;
class CacheProxy;
class ConnectProxy;

struct PluginSpec {
    std::string id;  // 插件 ID（表前缀 / 数据目录 / 散列账号的输入）
    std::string so;  // 插件 .so 路径
};

// 契约 V01 状态机（阶段 5 已补全 Draining/inflight/卸载/重置）
enum class SbState {
    Absent,
    Staged,
    Starting,
    Running,
    Draining,
    Stopped,
    Backoff,
    Failed
};

const char* stateName(SbState s);

enum class ReloadState { Unknown, Pending, Succeeded, Failed };

struct ReloadReceipt {
    ReloadState state = ReloadState::Unknown;
    std::string operation_id;
    long gen = 0;
    int rc = 0;  // 仅 Succeeded/Failed 有效；Unknown 不表示 reload 失败
    std::string report;  // JSON（包括 null 或 JSON string），仅终态有效
};

struct SandboxRec {
    std::string id;
    std::string so;
    long gen = 0;
    pid_t pid = -1;  // gen1（宿主直接子进程）的 pid
    int actual_tier = 0; // 0 = unverified, never inferred from host tier
    std::string actual_isolation; // bootstrap report, generation-bound
    int port = 0;
    std::string token;
    SbState state = SbState::Absent;
    int crashes = 0;
    long long restart_at_ms = 0;
    bool shutting_down = false;
    bool visible = true;    // V05：卸载只置 0，data 目录保留
    int inflight = 0;       // V04：在途转发计数（mu_ 保护）
    int ctl_fd = -1;        // Q01-Q05：fd3 握手后复用的 RYP2 信封接收端
    std::string env_buf;    // 信封流重组缓冲（mu_ 或收割线程独占）
    int db_pool_size = 1;   // Z12：manifest.resources.db_pool_size（0=无库）
    int max_body_mb = 8;    // C18：manifest.resources.max_body_mb（默认8，hard64）
    int db_qps = 0;         // FT-POOL-01：manifest.resources.qps（0=不限）
    std::string resources_json;  // Z33：manifest.resources 原样 JSON（limits 比对基准）
    std::string last_ops_report; // ops_report 最新自述（"详情→插件自述"卡片）
    bool ops_restart = false;    // 插件 ops_request_restart 请求（收割线程置位）
    int rss_stage = 0;           // C07 内存三线：0=未达 1=WARN(384) 2=SIGABRT(448)
    long cgroup_gen = -1;        // cgroup v2：已应用的代际（-1=未应用）
    int mem_limit_mb = 512;      // manifest.resources.memory_mb（cgroup 口径）
    long prev_cpu_jiffies = -1;  // 5s 巡检：上次 cpu 采样
    long long prev_cpu_ms = 0;
    std::string so_sha;          // .so 内容 FNV-1a 指纹（热更"是否真换版"证据）
    std::string manifest_sha;    // 重启包一致性；换版需宿主重新扫描/重建元数据
    std::deque<ReloadReceipt> reload_receipts;  // mu_ 保护，每插件最多 128 条
};

class SandboxManager {
public:
    SandboxManager(std::string sandbox_secret, std::string data_root,
                   LogCollector& collector);
    ~SandboxManager();

    // 显式启动：Failed 需 reset，Draining/Backoff 不允许绕过生命周期。
    // 每次启动（含已有停止记录）都重新执行安装门禁 G01-G05。
    bool spawnPlugin(const PluginSpec& spec, std::string& err);

    // 仅暂存包，不加载 .so / 启动进程 / 删除 data；失败不改变旧记录。
    // install: 无记录；update: 可见 Stopped/Staged；reinstall: 不可见 Stopped。
    // 拒绝活动进程/请求租约及 Failed/Backoff/Running/Starting/Draining。
    // 成功为可见 Staged，保留旧 gen（新记录为 0），下次 spawn 重验同一包。
    bool stagePackage(const PluginSpec& spec, const std::string& mode,
                      std::string& err);

    // ---- 阶段 5：生命周期 API（契约 V01-V05）----
    // 锁内获取 Running 代际快照并增加计数；释放只作用于对应代际。
    bool acquireRunning(const std::string& id, int* port, std::string* token,
                        long* gen);
    void releaseInflight(const std::string& id, long gen);
    // V04：代际排空 Running→Draining；新请求即 503（acquireRunning 排除
    // Draining）；inflight 归零 → SIGHUP → Stopped；5000ms 未归零 → Failed
    bool drainPlugin(const std::string& id, std::string& err);
    // V01：Failed → Staged → 重新走 spawn（含安装门禁）
    bool resetPlugin(const std::string& id, std::string& err);
    // V05：卸载 = 停止 + visible=0；data 目录不删（物理删除归运维）
    bool uninstallPlugin(const std::string& id, std::string& err);

    // 收割线程：waitpid 回收 + 崩溃退避重启（V03/W08）
    // 内含 RYP2 信封接收循环（Q01-Q05，fd3 复用通道）
    void startReaper();
    void stopReaper();

    // P06：SIGHUP → 等待 1000ms → SIGKILL
    void shutdownAll();

    // 网关转发查询：仅 Running 状态返回 true（K03 前置）
    bool lookupRunning(const std::string& id, int* port, std::string* token);

    // C18：manifest.resources.max_body_mb → 字节上限（找不到返回 8MB 默认）
    size_t maxBodyBytes(const std::string& id);

    // ⑦ 热重启触发（规范 §2⑦/A01-g）：经 fd3 命令通道向沙箱发
    // "RELOAD <reason>\n"，插件侧跑七步语义。返回 false=通道不可用。
    bool sendReload(const std::string& id, const std::string& reason);

    // 异步回执：operation_id 由调用方生成，1..64 位 ASCII hex，精确区分大小写。
    // 每个任务使用新 ID，不能跨代/淘汰后复用。reason <=512B，禁止 CR/LF/NUL。
    // true 仅表示完整命令已发送；false 不保证沙箱未执行（例如短写/断连）。
    // 同一保留 ID 拒绝重复发送；最多保留 128 条，优先淘汰非 Pending，
    // 全部 Pending 则拒绝新请求。Unknown=不存在/已淘汰/代际变更/退出/断连。
    // 调用方轮询并自行设超时；rc/report 只在 Succeeded/Failed 有效。
    bool requestReload(const std::string& id, const std::string& reason,
                       const std::string& operation_id, std::string& err);
    ReloadReceipt reloadReceipt(const std::string& id,
                                const std::string& operation_id);

    // Z12：注入宿主侧从库代理（nullptr = 无库模式，db_* 全 5201）
    void setDbProxy(DbProxy* p) { db_proxy_ = p; }
    // cache_*：宿主侧缓存代理（进程内 TTL store，key 前缀隔离）
    void setCacheProxy(CacheProxy* p) { cache_proxy_ = p; }
    // X04：connect 目标校验应答端（SECCOMP_USER_NOTIF）
    void setConnectProxy(ConnectProxy* p) { connect_proxy_ = p; }
    // cgroup v2：非空则按插件建 <root>/<id>/ 并写 memory/cpu/pids 限额
    void setCgroupRoot(const std::string& p) { cgroup_root_ = p; }

    // F20 看门狗失明：收割线程 >3s 无心跳 → true（保守模式标记）
    bool watchdogBlind() const;

    // /api/sandbox/status 用
    std::string statusJson();

private:
    friend struct ReloadReceiptTestAccess;  // socketpair 单元测试，不启动沙箱进程
    friend struct PackageStageTestAccess;   // 暂存状态/门禁测试，不启动沙箱进程
    bool readPackageLocked(const PluginSpec& spec, SandboxRec& rec,
                           std::string& err);  // 持 mu_；门禁 + 元数据重读
    bool spawnPluginImpl(const PluginSpec& spec, std::string& err, bool automatic);
    bool spawnLocked(SandboxRec& rec, std::string& err);  // 持 mu_ 调用
    void onChildExit(pid_t pid, int status);
    void superviseStop(const std::string& id, pid_t pid);
    void drainEnvelopes();  // Q01-Q05：RYP2 信封接收（收割线程调用）
    void rssWatch();       // C07 内存三线（收割线程调用）
    void inspectFast();    // 1s 巡检：RSS/fd/线程数（收割线程调用）
    void inspectSlow();    // 5s 巡检：CPU%（收割线程调用）
    void applyCgroup(SandboxRec& r, pid_t gen2_pid);  // cgroup v2 落档

    std::string secret_;
    std::string data_root_;
    LogCollector& collector_;
    DbProxy* db_proxy_ = nullptr;
    CacheProxy* cache_proxy_ = nullptr;
    ConnectProxy* connect_proxy_ = nullptr;

    std::mutex mu_;
    std::vector<SandboxRec> recs_;
    std::atomic<bool> stopping_{false};
    std::thread reaper_;
    std::string cgroup_root_;
    std::atomic<long long> reaper_beat_{0};  // F20：收割线程心跳(ms)
    bool reaper_started_ = false;
};

}  // namespace supervisor
