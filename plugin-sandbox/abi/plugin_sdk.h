/* ============================================================================
 * plugin_sdk.h — 插件 SDK 头（ServiceTable，契约 A02 / 规范 §2）
 * SPEC_VERSION 1.2.0 / RUOYI_ABI_VERSION 1 / RUOYI_SDK_VERSION 102
 *
 * 插件通过 plugin_bind_services/loader 注入的 ServiceTable 访问宿主服务。
 * 纯 C，禁 STL / 异常 / RTTI。跨边界内存一律走 sdk_malloc/sdk_free。
 * ==========================================================================*/
#ifndef RUOYI_PLUGIN_SDK_H
#define RUOYI_PLUGIN_SDK_H

#include <stddef.h>
#include <stdint.h>

#include "plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 日志级别（log_write 第一参，宿主侧枚举，插件只透传）---- */
enum ry_log_level {
    RY_LOG_DEBUG = 0,
    RY_LOG_INFO  = 1,
    RY_LOG_WARN  = 2,
    RY_LOG_ERROR = 3,
    RY_LOG_FATAL = 4
};

/* ---- ServiceTable：宿主→插件的全部服务入口（规范 §2 全量 17 项）---- */
typedef struct ServiceTable {
    uint32_t version;  /* 必须 == RUOYI_SDK_VERSION(102)，否则插件应拒绝启动 */

    /* 日志族：走 fd 管道回宿主，沙箱内不落盘（L04） */
    int  (*log_write)(int level, const char* msg);

    /* 缓存族：宿主 Redis，key 自动加前缀 cache:{id}:*，跨插件看不见 */
    int  (*cache_get)(const char* key, char** val_out);      /* *val_out=sdk_malloc */
    int  (*cache_set)(const char* key, const char* val, int ttl_sec);
    int  (*cache_del)(const char* key);

    /* ── 从库族：唯一合法数据出口（Z28）────────────────────────── */
    /* SELECT，≤1000 行；★必须查 truncated，否则 F18 漏数据 */
    int  (*db_query)(const char* sql, const char** params, int n,
                     char** out_json /*sdk_free*/);
    /* 同上但带行数/截断出参（warn_unused_result 防漏检 truncated） */
    int  (*db_query_ex)(const char* sql, const char** params, int n,
                        char** out_json, int* out_rows, int* truncated)
        __attribute__((warn_unused_result));
    /* INSERT/UPDATE/DELETE，影响行 >100 整条回滚 → 5203 */
    int  (*db_execute)(const char* sql, const char** params, int n,
                       int* affected);
    /* 事务：不嵌套，持有 >10s 宿主强制 rollback（Z07） */
    int  (*db_begin)(void);
    int  (*db_commit)(void);
    int  (*db_rollback)(void);

    /* ── 运维面回调：插件能读，不能改 ──────────────────────────── */
    /* 当前生效配额（宿主算好，已含灰度系数），reload 前后会变 */
    int  (*ops_get_quota)(int* out_mem_mb, int* out_qps,
                          int* out_pool, int* out_tx_ms);
    /* 往前端运维页推一行结构化状态（"详情→插件自述"卡片） */
    int  (*ops_report)(const char* json_kv);
    /* 主动请求宿主给自己排空重启（插件自查到不可恢复时用） */
    int  (*ops_request_restart)(const char* reason);

    void* (*sdk_malloc)(size_t n);   /* 跨边界内存只能走这对 */
    void  (*sdk_free)(void* p);
} ServiceTable;

#ifdef __cplusplus
}
#endif
#endif /* RUOYI_PLUGIN_SDK_H */
