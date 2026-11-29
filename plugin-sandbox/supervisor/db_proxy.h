// ============================================================================
// db_proxy.h — 宿主侧从库代理（契约 Z12-Z32 执行层）
//
// 职责：
//   · 每插件一条 unix socket（socketpair 一端），收沙箱发来的 db_* 请求帧
//   · 按 manifest.resources.db_pool_size 维护 libpq 连接池（≤2，Z12）
//   · §6 握手：connect 后校验 current_database/session_user/search_path，
//     不符 → 5204 拒绝服务（P0 级配置错误）
//   · 守卫复检：db_guard 词法层在宿主再跑一遍（纵深防御）
//   · Z04 SELECT≤1000 行 truncated；Z05 DML>100 行整条回滚→5203；
//     Z06 SQL≤64KB；Z07 事务不嵌套、>10s 强制 rollback
//   · Z16 修正：密码只在宿主侧，永不进沙箱环境（比规范更严）
// ============================================================================
#pragma once

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <memory>
namespace plugindb { class DatabaseService; }

namespace supervisor {

struct DbConfig {
    std::string host;
    int port = 5432;
    std::string dbname = "ruoyi_plugin";
    std::string password;  // 来自宿主 env/config，绝不下发沙箱
    // G5 影子库试跑用的管理员身份（建 schema 权限）；缺省回退 password
    std::string admin_user;
    std::string admin_password;
    // Plugin-only native driver selection; never inferred from the host DB.
    std::string backend = "postgresql";
};

// J08-J10 告警评估用：插件连接池占用快照
struct PoolStat {
    int inuse = 0;
    int size = 0;
};

class DbProxy {
public:
    explicit DbProxy(DbConfig cfg);
    ~DbProxy();

    // 注册一条客户端 fd（socketpair 宿主端），plugin_id 决定 role/search_path
    // pool_size 来自 manifest.resources.db_pool_size（0=无库插件，不注册）
    // qps_limit 来自 manifest.resources.qps（0=不限；超限 → 5202，FT-POOL-01）
    void addClient(int fd, const std::string& plugin_id, int pool_size,
                   int qps_limit = 0);
    void removeClient(const std::string& plugin_id);

    void start();
    void stop();

    // 5104：宿主降级档位（Y 系列）。tier≤2 → db_execute/begin 一律 5104（只读档）
    void setTier(int t) { tier_.store(t); }
    // Actual plugin result is mandatory. Host tier can only further restrict it.
    void setPluginTier(const std::string& plugin_id, int tier);
    int tier() const { return tier_.load(); }
    // Configure before start(); host owns service lifetime and authorization.
    void setDatabaseService(std::shared_ptr<plugindb::DatabaseService> service) { database_service_ = std::move(service); }

    // C22 /admin/health：全局池真值 {已建立连接数, 上限30}
    std::pair<int, int> globalPool();

    // J05 db_queries 审计字段：每插件累计 query/execute 次数
    long queryCount(const std::string& plugin_id);

    // J08-J10：连接池占用（inuse/size）；size=0 表示无此客户端
    PoolStat poolStat(const std::string& plugin_id);

    // Host-only first-install schema application. Structured JSON is compiled
    // internally; no caller-supplied SQL. Repeated exact schema is idempotent,
    // changed installed schema requires manual migration approval.
    bool applyPackageSchema(const std::string& plugin_id, const std::string& schema_json,
                            const std::string& manifest_json, std::string& err);

    // G5 影子库试跑（规范 §3.2 #8）：用管理员身份在从库建
    // plugin_{id}_dryrun schema 执行 DDL，成功即 DROP CASCADE。
    // ddl 为分号分隔的多条 CREATE TABLE（宿主已完成结构校验）。
    // 返回 false+err 仅作 WARN——安装门禁已过，试跑失败不阻断运行。
    bool shadowApply(const std::string& plugin_id, const std::string& ddl,
                     std::string& err);

private:
    struct Client {
        int fd = -1;
        std::string plugin_id;
        int pool_size = 1;
        std::string rbuf;
        // 事务状态（Z07）：in_txn 时所有请求走同一条 conn
        bool in_txn = false;
        void* txn_conn = nullptr;  // PQconn*，类型擦除避免头文件依赖
        // Z07/FT-TX-05：事务开始时刻，loop() 周期清扫 idle-in-tx >10s
        std::chrono::steady_clock::time_point txn_start{};
        // FT-POOL-01：resources.qps 滑动窗口限流（1s 窗口）
        int qps_limit = 0;
        long long qps_win_start = 0;  // steady ms
        int qps_count = 0;
#ifdef RUOYI_HAVE_LIBPQ
        std::vector<void*> conns;  // PQconn* 池
        std::vector<bool> conn_busy;
#endif
    };

    void loop();
    void serveOne(Client& c);
    int totalConnsLocked() const;  // 须持 mu_ 或在代理线程内调用
    std::string handleRequest(Client& c, const std::string& req_json);

    // Z26/Z30：全局连接池上限 30（50 插件共享，单插件 ≤2）——
    // "池是保险丝不是水管"，超限返回 5202，不动态扩容
    static constexpr int kGlobalPoolMax = 30;

    DbConfig cfg_;
    std::shared_ptr<plugindb::DatabaseService> database_service_;
    std::mutex mu_;
    std::map<std::string, Client> clients_;
    std::atomic<bool> run_{false};
    std::mutex tier_mu_;
    std::map<std::string, int> plugin_tiers_;
    std::atomic<int> tier_{4};  // 默认 Tier4（全隔离）；5104 判定用
    std::map<std::string, long> query_counts_;  // J05 db_queries
    std::thread th_;
};

}  // namespace supervisor
