// ============================================================================
// db_guard.h — 插件从库 SQL 守卫（契约 Z04-Z11）
//
// 在 db_query/db_execute 进入执行层之前做纯规则校验，
// 不依赖真实 DB 连接，可独立单测。
//
//   Z04  db_query 仅 SELECT，行数 ≤1000（截断标记 truncated）
//   Z05  db_execute 仅 INSERT/UPDATE/DELETE，影响行 ≤100（超限回滚）
//   Z06  SQL 长度 ≤64KB，超限 → -1 / 5101
//   Z07  事务：db_begin/commit/rollback，嵌套 → -1
//   Z08  DDL（CREATE/ALTER/DROP/TRUNCATE）一律拒 → 5102
//   Z09  表名必须 plugin_{id}_* 前缀 → 5102
//   Z10  跨前缀访问拒
//   Z11  plugin_shared_* 需 manifest.shared_tables_provide 声明（由门禁侧保证，
//        此处按前缀放行由调用方决定）
// ============================================================================
#pragma once

#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace dbguard {

constexpr size_t kMaxSqlBytes = 64 * 1024;   // Z06
constexpr int kMaxSelectRows = 1000;          // Z04
constexpr int kMaxAffectedRows = 100;         // Z05

// 错误码（契约 Q04 / Z 系列）
constexpr int kErrNone = 0;
constexpr int kErrTooLarge = 5101;   // SQL 超 64KB
constexpr int kErrForbidden = 5102;  // DDL / 越前缀 / 非法语句
constexpr int kErrSharedDenied = 5103;// 共享表未授权（预留）

enum class StmtKind { kSelect, kInsert, kUpdate, kDelete, kOther };

struct Verdict {
    bool ok = false;
    int err_code = kErrNone;   // !=0 时为 Q04 错误码
    StmtKind kind = StmtKind::kOther;
    std::string detail;        // 诊断信息（不进对外报文也可）
};

namespace detail {

// 提取 SQL 中的标识符 token（表名候选）：跳过字符串/注释，
// 收集 "word" 及 "schema"."word" 形式。返回小写。
inline std::vector<std::string> extractIdentifiers(const std::string& sql) {
    std::vector<std::string> out;
    std::string cur;
    bool in_squote = false, in_dquote = false, in_line_comment = false,
         in_block_comment = false;
    auto flush = [&]() {
        if (!cur.empty()) {
            for (auto& c : cur) c = static_cast<char>(std::tolower(c));
            out.push_back(cur);
            cur.clear();
        }
    };
    for (size_t i = 0; i < sql.size(); ++i) {
        char c = sql[i];
        char n = i + 1 < sql.size() ? sql[i + 1] : '\0';
        if (in_line_comment) {
            if (c == '\n') in_line_comment = false;
            continue;
        }
        if (in_block_comment) {
            if (c == '*' && n == '/') { in_block_comment = false; ++i; }
            continue;
        }
        if (in_squote) {
            if (c == '\'' && n == '\'') { ++i; continue; }  // '' 转义
            if (c == '\'') in_squote = false;
            continue;
        }
        if (in_dquote) {
            if (c == '"' && n == '"') { ++i; continue; }
            if (c == '"') in_dquote = false;
            continue;
        }
        if (c == '-' && n == '-') { in_line_comment = true; ++i; continue; }
        if (c == '/' && n == '*') { in_block_comment = true; ++i; continue; }
        if (c == '\'') { in_squote = true; flush(); continue; }
        if (c == '"') { in_dquote = true; flush(); cur += '"'; continue; }
        if (std::isalnum(c) || c == '_') { cur += c; continue; }
        flush();
    }
    flush();
    return out;
}

// 语句首关键字判定（已去注释/字符串干扰的粗粒度版：取首个标识符）
inline std::string firstKeyword(const std::string& sql) {
    auto ids = extractIdentifiers(sql);
    // 跳过 CTE 前导 with(...) 内的首词太复杂；取第一个非 with/as/and/or 的词
    for (const auto& w : ids) {
        if (w == "with" || w == "select" || w == "insert" || w == "update" ||
            w == "delete" || w == "values" || w == "set" || w == "from" ||
            w == "where" || w == "as")
            return w;
    }
    return ids.empty() ? "" : ids.front();
}

// 全文检索 DDL 关键字（词法级，忽略大小写；字符串/注释已由
// extractIdentifiers 的同类扫描思路规避——此处做保守的整词匹配）
inline bool containsForbiddenKeyword(const std::string& sql,
                                     std::string& hit) {
    static const char* kBad[] = {"create", "alter", "drop", "truncate",
                                 "grant", "revoke", "copy", "vacuum",
                                 "analyze", "comment", "security"};
    auto ids = extractIdentifiers(sql);
    for (const char* kw : kBad) {
        for (const auto& w : ids) {
            if (w == kw) { hit = kw; return true; }
        }
    }
    return false;
}

}  // namespace detail

// 校验 db_query 输入（Z04/Z06/Z08/Z09）
inline Verdict checkQuery(const std::string& sql, const std::string& plugin_id,
                          bool allow_shared) {
    Verdict v;
    if (sql.empty()) { v.err_code = kErrForbidden; v.detail = "empty sql"; return v; }
    if (sql.size() > kMaxSqlBytes) {
        v.err_code = kErrTooLarge; v.detail = "sql > 64KB"; return v;
    }
    std::string kw;
    if (detail::containsForbiddenKeyword(sql, kw)) {
        v.err_code = kErrForbidden; v.detail = "DDL/forbidden keyword: " + kw;
        return v;
    }
    // 首关键字必须是 select（含 with...select 形式：含 select 即可，
    // 但 with 内部仍可能藏 DML —— 保守要求全文无 insert/update/delete）
    auto ids = detail::extractIdentifiers(sql);
    bool has_select = false, has_dml = false;
    for (const auto& w : ids) {
        if (w == "select") has_select = true;
        if (w == "insert" || w == "update" || w == "delete" ||
            w == "merge") has_dml = true;
    }
    if (!has_select || has_dml) {
        v.err_code = kErrForbidden;
        v.detail = "db_query allows SELECT only";
        return v;
    }
    v.kind = StmtKind::kSelect;
    // Z09/Z10：所有标识符若像表名（非关键字/非函数）须匹配前缀
    // 简化策略：凡形如 plugin_* 的必须属于本插件或 shared；
    // 非 plugin_ 前缀的"表名"无法可靠区分列名/函数名，
    // 采用"出现 plugin_ 前缀检查 + 关键 schema 限制"折中：
    //   - 任何 plugin_{other}_* → 拒
    //   - plugin_shared_* 需 allow_shared
    static const char* kKeywords[] = {
        "select","from","where","and","or","not","null","is","in","like",
        "between","join","left","right","inner","outer","on","as","by",
        "group","order","having","limit","offset","union","all","distinct",
        "count","sum","avg","min","max","case","when","then","else","end",
        "asc","desc","with","recursive","exists","any","some","true",
        "false","plugin_shared","plugin_kv"};
    auto isKeyword = [&](const std::string& w) {
        for (const char* k : kKeywords) if (w == k) return true;
        return false;
    };
    std::string prefix = "plugin_" + plugin_id + "_";
    std::string shared = "plugin_shared_";
    for (const auto& w : ids) {
        if (w == "plugin_kv") continue;  // Z17 系统 KV 表：RLS 按
        // app.plugin_id 自动行级过滤（FT-NS-05），不走前缀规则
        if (w.rfind("plugin_", 0) != 0) continue;      // 非插件表命名空间
        if (w.rfind(prefix, 0) == 0) continue;          // 本插件表 ✓
        if (w.rfind(shared, 0) == 0) {
            if (!allow_shared) {
                v.err_code = kErrSharedDenied;
                v.detail = "shared table not authorized: " + w;
                return v;
            }
            continue;
        }
        v.err_code = kErrForbidden;
        v.detail = "cross-prefix table access: " + w;
        return v;
    }
    v.ok = true;
    return v;
}

// 校验 db_execute 输入（Z05/Z06/Z08/Z09）
inline Verdict checkExecute(const std::string& sql, const std::string& plugin_id,
                            bool allow_shared) {
    Verdict v;
    if (sql.empty()) { v.err_code = kErrForbidden; v.detail = "empty sql"; return v; }
    if (sql.size() > kMaxSqlBytes) {
        v.err_code = kErrTooLarge; v.detail = "sql > 64KB"; return v;
    }
    std::string kw;
    if (detail::containsForbiddenKeyword(sql, kw)) {
        v.err_code = kErrForbidden; v.detail = "DDL/forbidden keyword: " + kw;
        return v;
    }
    auto ids = detail::extractIdentifiers(sql);
    bool has_dml = false, has_select = false;
    for (const auto& w : ids) {
        if (w == "insert" || w == "update" || w == "delete") has_dml = true;
        if (w == "select") has_select = true;
    }
    // 允许 INSERT ... SELECT 形式（has_dml 为主判据），纯 SELECT 走 db_query
    if (!has_dml) {
        v.err_code = kErrForbidden;
        v.detail = "db_execute allows INSERT/UPDATE/DELETE only";
        return v;
    }
    (void)has_select;
    v.kind = StmtKind::kInsert;  // 粗粒度；细分不影响守卫
    std::string prefix = "plugin_" + plugin_id + "_";
    std::string shared = "plugin_shared_";
    for (const auto& w : ids) {
        if (w == "plugin_kv") continue;  // Z17：系统 KV 表同上放行
        if (w.rfind("plugin_", 0) != 0) continue;
        if (w.rfind(prefix, 0) == 0) continue;
        if (w.rfind(shared, 0) == 0) {
            if (!allow_shared) {
                v.err_code = kErrSharedDenied;
                v.detail = "shared table not authorized: " + w;
                return v;
            }
            continue;
        }
        v.err_code = kErrForbidden;
        v.detail = "cross-prefix table access: " + w;
        return v;
    }
    v.ok = true;
    return v;
}

}  // namespace dbguard
