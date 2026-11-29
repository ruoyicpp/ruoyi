/* ============================================================================
 * plugin_abi.h — 插件 ABI 头（纯 C，契约级，规范 §2）
 * SPEC_VERSION 1.2.0 / RUOYI_ABI_VERSION 1 / RUOYI_SDK_VERSION 102
 *
 * 红线（契约 A01）：纯 C，禁 STL / 异常 / RTTI。
 * 七个 OPS 接口全部 extern "C" 导出，缺一 → G3 拒装 5003。
 * 签名一个字节都不许改：宿主按此表 dlsym。
 * ==========================================================================*/
#ifndef RUOYI_PLUGIN_ABI_H
#define RUOYI_PLUGIN_ABI_H
#ifdef __cplusplus
extern "C" {
#endif

#define RUOYI_ABI_VERSION  1
#define RUOYI_SDK_VERSION  102   /* 1.2 → Major*100+Minor */

/* 导出符号可见性（GNU/Clang；其他平台退化为空） */
#if defined(__GNUC__) || defined(__clang__)
#define RY_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define RY_PLUGIN_EXPORT
#endif

/* ---- 宿主→插件的错误码（插件返回这些，宿主翻成 RYP2 信封）---- */
#define RY_OK            0
#define RY_ERR_CONFIG   -10   /* 配置没法用，reload 时可回滚 */
#define RY_ERR_DEPEND   -11   /* 依赖插件没就绪 */
#define RY_ERR_DB       -12   /* 从库预热失败 */
#define RY_ERR_STATE    -13   /* 当前状态不许干这事 */
#define RY_ERR_BUSY     -14   /* 在途没排完，请稍后重试 */
#define RY_ERR_INTERNAL -99

/* ---- 业务面路由描述（manifest.routes[] 预注册的运行期形态）---- */
typedef struct ry_route {
    const char* method;    /* "GET"/"POST"/... */
    const char* path;      /* "/echo" 形式，外部前缀 /api/plugin/{id} 由宿主加 */
    const char* perm;      /* 所需权限（宿主侧已校验，此处仅声明） */
} ry_route;

/* ---- HTTP 请求（网关注入的只读视图）---- */
typedef struct ry_http_request {
    const char* method;
    const char* path;
    const char* query;
    const char* body;
    size_t      body_len;
    const char* uid;       /* X-Ruoyi-Uid */
    const char* roles;     /* X-Ruoyi-Roles，逗号分隔 */
    const char* dept;      /* X-Ruoyi-Dept */
    const char* trace_id;  /* X-Trace-Id */
} ry_http_request;

/* ---- HTTP 响应（插件填；body 由 sdk_malloc 分配，宿主 sdk_free）---- */
typedef struct ry_http_response {
    int         status;        /* 0 → 宿主按 200 处理 */
    char*       body;          /* sdk_malloc 分配，可为 NULL */
    const char* content_type;  /* NULL → application/json */
} ry_http_response;

/* ---- 从库结果集（db_query/db_execute 出参，sdk_free 释放）---- */
typedef struct ry_db_result {
    int      n_rows;
    int      n_cols;
    char***  values;   /* [row][col]，NULL 结尾行/列；数值即文本 */
    int      truncated; /* Z04：true = 超 1000 行被截断 */
} ry_db_result;

/* ================================================================
 * OPS 七接口（宿主硬编码 dlsym，签名固定不许改）
 * ================================================================ */

/* ① 装载 —— 只分配，不建连、不起线程、不碰数据库。
 *    st 由 loader 填好；插件必须【拷贝结构体】，不许存指针。
 *    manifest_json：宿主解析后的 manifest 原文（可为 NULL）。 */
int  plugin_load(const void* service_table, const char* manifest_json);

/* ② 启动 —— 建连 + 预热 + 起线程，≤3000ms 必须返回。
 *    返回非 0 → Starting 失败 → Failed，不自动重试。 */
int  plugin_start(void);

/* ③ 停止 —— force=0 优雅(≤3000ms) / force=1 强制(≤500ms)。
 *    进入第一行必须把 is_ready 翻成 -1。 */
int  plugin_stop(int force);

/* ④ 卸载 —— 只释放内存/句柄。禁止删表、删 data、删 cache。 */
void plugin_unload(void);

/* ⑤ 运行状态 —— 二值：0 可接 / -1 别发。CI grep 断言无第三返回值。 */
int  plugin_is_ready(void);

/* ⑥ 阈值声明 —— 前端"运维→阈值"页数据源。
 *    out_json 由 sdk_malloc 分配，宿主 sdk_free；解析失败宿主按
 *    manifest 兜底 + WARN，不算致命。 */
int  plugin_get_limits(char** out_json);

/* ⑦ 远程重启（热）—— 前端"重启"按钮。reason 枚举见规范 §2。
 *    全程不 dlclose/不 fork/不换端口/gen 不变；办不到的事走
 *    ruoyi-ctl so restart 带外通道。 */
int  plugin_reload(const char* reason, char** out_report);

/* ---- 业务面：宿主按 manifest.routes[] 预注册后单入口分发 ---- */
const ry_route* plugin_routes(size_t* count);

/* ⑧ 业务单入口 —— 不属于上面 7 个的一切，全走这里（规范 §2⑧）。
 *    宿主已做完 JWT 验签 → RBAC → 路由预注册 → 剥 JWT。
 *    caller_json = {"uid":..,"roles":["admin"],"dept":"12"}
 *    返回 0 且填 *resp（sdk_malloc）+ *resp_len；非 0 = RY_ERR_*。
 *    *resp 须 NUL 结尾；宿主 sdk_free 释放。 */
int  plugin_handle(const char* method, const char* path,
                   const char* caller_json,
                   const char* body, int body_len,
                   char** resp, int* resp_len);

#ifdef __cplusplus
}
#endif
#endif /* RUOYI_PLUGIN_ABI_H */
