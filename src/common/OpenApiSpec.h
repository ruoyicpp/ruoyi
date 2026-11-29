/**
 * @file OpenApiSpec.h
 * @brief OpenAPI 3.0 接口文档 — 唯一维护入口
 *
 * 说明：
 *   - 本文件是全项目接口文档的唯一编写处。
 *   - 路由清单由 tools/gen_openapi_paths.py 扫描 ADD_METHOD_TO 自动生成，
 *     新接口加路由后重跑脚本即可同步，无需手工补行：
 *       python tools/gen_openapi_paths.py   （直接覆盖本文件）
 *   - 如需调整 summary/tag 文案，直接改脚本中的 ORDER/规则或生成后微调。
 *   - 运行时查看：/swagger-ui/  或  /api-docs
 *   - JSON 端点：/v3/api-docs  与  /api-docs/openapi.json（同源同一份 spec）
 */
#pragma once

#include <json/json.h>
#include <string>
#include <functional>
#include "Version.h"

namespace OpenApiSpec {

/// 构建 OpenAPI 3.0 Json::Value
inline Json::Value build() {
    Json::Value spec;
    spec["openapi"] = "3.0.3";

    Json::Value info;
    info["title"]       = "RuoYi-Cpp API";
    info["description"] = "基于 Drogon C++ 框架的 RuoYi 后台管理系统接口文档";
    info["version"]     = RUOYI_VERSION;
    spec["info"] = info;

    Json::Value server;
    server["url"]         = "/";
    server["description"] = "当前服务器（前端代理前缀 /dev-api、/prod-api 会被自动剥离）";
    spec["servers"].append(server);

    // 全局 Bearer JWT 安全方案
    Json::Value bearer;
    bearer["type"]         = "http";
    bearer["scheme"]       = "bearer";
    bearer["bearerFormat"] = "JWT";
    spec["components"]["securitySchemes"]["bearerAuth"] = bearer;
    Json::Value sec;
    sec["bearerAuth"] = Json::Value(Json::arrayValue);
    spec["security"].append(sec);

    // 通用响应 schema
    Json::Value ajax;
    ajax["type"] = "object";
    ajax["properties"]["code"]["type"] = "integer";
    ajax["properties"]["code"]["example"] = 200;
    ajax["properties"]["msg"]["type"] = "string";
    ajax["properties"]["msg"]["example"] = "操作成功";
    ajax["properties"]["data"]["type"] = "object";
    ajax["properties"]["data"]["nullable"] = true;
    spec["components"]["schemas"]["AjaxResult"] = ajax;

    // ── 标签分组 ─────────────────────────────────────────────────────
    auto addTag = [&](const std::string& name, const std::string& desc) {
        Json::Value t; t["name"] = name; t["description"] = desc;
        spec["tags"].append(t);
    };
    addTag("认证", "14 个接口");
    addTag("用户管理", "15 个接口");
    addTag("个人中心", "4 个接口");
    addTag("角色管理", "15 个接口");
    addTag("菜单管理", "8 个接口");
    addTag("部门管理", "7 个接口");
    addTag("岗位管理", "6 个接口");
    addTag("参数配置", "7 个接口");
    addTag("字典管理", "13 个接口");
    addTag("通知公告", "9 个接口");
    addTag("站内信", "7 个接口");
    addTag("通知渠道", "7 个接口");
    addTag("邮件配置", "3 个接口");
    addTag("告警配置", "3 个接口");
    addTag("SSL配置", "4 个接口");
    addTag("证书管理", "8 个接口");
    addTag("两步验证", "4 个接口");
    addTag("数据源", "6 个接口");
    addTag("API Key", "5 个接口");
    addTag("监控", "3 个接口");
    addTag("服务监控", "1 个接口");
    addTag("操作日志", "4 个接口");
    addTag("登录日志", "5 个接口");
    addTag("在线用户", "2 个接口");
    addTag("定时任务", "7 个接口");
    addTag("任务日志", "4 个接口");
    addTag("缓存监控", "16 个接口");
    addTag("IP封禁", "5 个接口");
    addTag("WAF", "17 个接口");
    addTag("日志文件", "5 个接口");
    addTag("慢日志", "4 个接口");
    addTag("日志分析", "12 个接口");
    addTag("审计检索", "4 个接口");
    addTag("告警", "9 个接口");
    addTag("备份", "5 个接口");
    addTag("运维", "12 个接口");
    addTag("任务队列", "5 个接口");
    addTag("WebSocket", "2 个接口");
    addTag("OA", "1 个接口");
    addTag("OA审批", "6 个接口");
    addTag("OA知识库", "8 个接口");
    addTag("OA会议", "6 个接口");
    addTag("OA资产", "3 个接口");
    addTag("OA车辆", "2 个接口");
    addTag("OA待办", "1 个接口");
    addTag("OA工作流", "1 个接口");
    addTag("流程引擎", "12 个接口");
    addTag("代码生成", "12 个接口");
    addTag("工具", "6 个接口");
    addTag("AI推理", "17 个接口");
    addTag("IoT设备", "11 个接口");
    addTag("国密", "8 个接口");
    addTag("OAuth2", "5 个接口");
    addTag("SSO", "8 个接口");
    addTag("短信", "8 个接口");
    addTag("数据大屏", "2 个接口");
    addTag("插件", "9 个接口");
    addTag("通用", "4 个接口");
    addTag("仪表盘", "1 个接口");
    addTag("文档", "7 个接口");
    addTag("其他", "13 个接口");

    // ── 路径定义 ─────────────────────────────────────────────
    auto addPath = [&](const std::string& path, const std::string& method,
                       const std::string& tag, const std::string& summary) {
        Json::Value op;
        op["tags"].append(tag);
        op["summary"] = summary;
        op["responses"]["200"]["description"] = "成功";
        spec["paths"][path][method] = op;
    };

    // 认证
    addPath("/captcha/check",                                   "post", "认证", "check");
    addPath("/captcha/get",                                     "post", "认证", "get");
    addPath("/captcha/silent",                                  "post", "认证", "silent");
    addPath("/captchaImage",                                    "get", "认证", "captchaImage");
    addPath("/challenge",                                       "get", "认证", "challenge");
    addPath("/forgotPassword",                                  "post", "认证", "forgotPassword");
    addPath("/getInfo",                                         "get", "认证", "getInfo");
    addPath("/getRouters",                                      "get", "认证", "getRouters");
    addPath("/login",                                           "post", "认证", "login");
    addPath("/logout",                                          "post", "认证", "logout");
    addPath("/refreshToken",                                    "post", "认证", "refreshToken");
    addPath("/register",                                        "post", "认证", "register");
    addPath("/resetPassword",                                   "post", "认证", "resetPassword");
    addPath("/sendRegCode",                                     "post", "认证", "sendRegCode");
    addPath("/unlockscreen",                                    "post", "认证", "unlockscreen");

    // 用户管理
    addPath("/system/user",                                     "post", "用户管理", "user");
    addPath("/system/user",                                     "put", "用户管理", "user");
    addPath("/system/user/",                                    "get", "用户管理", "user");
    addPath("/system/user/authRole",                            "put", "用户管理", "authRole");
    addPath("/system/user/authRole/{userId}",                   "get", "用户管理", "userId");
    addPath("/system/user/changeStatus",                        "put", "用户管理", "changeStatus");
    addPath("/system/user/deptTree",                            "get", "用户管理", "deptTree");
    addPath("/system/user/export",                              "post", "用户管理", "export");
    addPath("/system/user/importData",                          "post", "用户管理", "importData");
    addPath("/system/user/importTemplate",                      "post", "用户管理", "importTemplate");
    addPath("/system/user/list",                                "get", "用户管理", "list");
    addPath("/system/user/resetPwd",                            "put", "用户管理", "resetPwd");
    addPath("/system/user/unlock/{userName}",                   "delete", "用户管理", "userName");
    addPath("/system/user/{ids}",                               "delete", "用户管理", "ids");
    addPath("/system/user/{userId}",                            "get", "用户管理", "userId");

    // 个人中心
    addPath("/system/user/profile",                             "get", "个人中心", "profile");
    addPath("/system/user/profile",                             "put", "个人中心", "profile");
    addPath("/system/user/profile/avatar",                      "post", "个人中心", "avatar");
    addPath("/system/user/profile/updatePwd",                   "put", "个人中心", "updatePwd");

    // 角色管理
    addPath("/system/role",                                     "post", "角色管理", "role");
    addPath("/system/role",                                     "put", "角色管理", "role");
    addPath("/system/role/authUser/allocatedList",              "get", "角色管理", "allocatedList");
    addPath("/system/role/authUser/cancel",                     "put", "角色管理", "cancel");
    addPath("/system/role/authUser/cancelAll",                  "put", "角色管理", "cancelAll");
    addPath("/system/role/authUser/selectAll",                  "put", "角色管理", "selectAll");
    addPath("/system/role/authUser/unallocatedList",            "get", "角色管理", "unallocatedList");
    addPath("/system/role/changeStatus",                        "put", "角色管理", "changeStatus");
    addPath("/system/role/dataScope",                           "put", "角色管理", "dataScope");
    addPath("/system/role/deptTree/{roleId}",                   "get", "角色管理", "roleId");
    addPath("/system/role/export",                              "post", "角色管理", "export");
    addPath("/system/role/list",                                "get", "角色管理", "list");
    addPath("/system/role/optionselect",                        "post", "角色管理", "optionselect");
    addPath("/system/role/{ids}",                               "delete", "角色管理", "ids");
    addPath("/system/role/{id}",                                "get", "角色管理", "id");

    // 菜单管理
    addPath("/system/menu",                                     "post", "菜单管理", "menu");
    addPath("/system/menu",                                     "put", "菜单管理", "menu");
    addPath("/system/menu/list",                                "get", "菜单管理", "list");
    addPath("/system/menu/roleMenuTreeselect/{roleId}",         "get", "菜单管理", "roleId");
    addPath("/system/menu/treeselect",                          "get", "菜单管理", "treeselect");
    addPath("/system/menu/updateSort",                          "put", "菜单管理", "updateSort");
    addPath("/system/menu/{menuId}",                            "delete", "菜单管理", "menuId");
    addPath("/system/menu/{menuId}",                            "get", "菜单管理", "menuId");

    // 部门管理
    addPath("/system/dept",                                     "post", "部门管理", "dept");
    addPath("/system/dept",                                     "put", "部门管理", "dept");
    addPath("/system/dept/list",                                "get", "部门管理", "list");
    addPath("/system/dept/list/exclude/{id}",                   "get", "部门管理", "id");
    addPath("/system/dept/updateSort",                          "put", "部门管理", "updateSort");
    addPath("/system/dept/{deptId}",                            "delete", "部门管理", "deptId");
    addPath("/system/dept/{deptId}",                            "get", "部门管理", "deptId");

    // 岗位管理
    addPath("/system/post",                                     "post", "岗位管理", "post");
    addPath("/system/post",                                     "put", "岗位管理", "post");
    addPath("/system/post/list",                                "get", "岗位管理", "list");
    addPath("/system/post/optionselect",                        "get", "岗位管理", "optionselect");
    addPath("/system/post/{ids}",                               "delete", "岗位管理", "ids");
    addPath("/system/post/{id}",                                "get", "岗位管理", "id");

    // 参数配置
    addPath("/system/config",                                   "post", "参数配置", "config");
    addPath("/system/config",                                   "put", "参数配置", "config");
    addPath("/system/config/configKey/{key}",                   "get", "参数配置", "key");
    addPath("/system/config/list",                              "get", "参数配置", "list");
    addPath("/system/config/refreshCache",                      "delete", "参数配置", "refreshCache");
    addPath("/system/config/{ids}",                             "delete", "参数配置", "ids");
    addPath("/system/config/{id}",                              "get", "参数配置", "id");

    // 字典管理
    addPath("/system/dict/data",                                "post", "字典管理", "data");
    addPath("/system/dict/data",                                "put", "字典管理", "data");
    addPath("/system/dict/data/list",                           "get", "字典管理", "list");
    addPath("/system/dict/data/type/{type}",                    "get", "字典管理", "type");
    addPath("/system/dict/data/{dictCode}",                     "get", "字典管理", "dictCode");
    addPath("/system/dict/data/{ids}",                          "delete", "字典管理", "ids");
    addPath("/system/dict/type",                                "post", "字典管理", "type");
    addPath("/system/dict/type",                                "put", "字典管理", "type");
    addPath("/system/dict/type/list",                           "get", "字典管理", "list");
    addPath("/system/dict/type/optionselect",                   "get", "字典管理", "optionselect");
    addPath("/system/dict/type/refreshCache",                   "delete", "字典管理", "refreshCache");
    addPath("/system/dict/type/{ids}",                          "delete", "字典管理", "ids");
    addPath("/system/dict/type/{id}",                           "get", "字典管理", "id");

    // 通知公告
    addPath("/system/notice",                                   "post", "通知公告", "notice");
    addPath("/system/notice",                                   "put", "通知公告", "notice");
    addPath("/system/notice/list",                              "get", "通知公告", "list");
    addPath("/system/notice/listTop",                           "get", "通知公告", "listTop");
    addPath("/system/notice/markRead",                          "post", "通知公告", "markRead");
    addPath("/system/notice/markReadAll",                       "post", "通知公告", "markReadAll");
    addPath("/system/notice/unreadCount",                       "get", "通知公告", "unreadCount");
    addPath("/system/notice/{ids}",                             "delete", "通知公告", "ids");
    addPath("/system/notice/{id}",                              "get", "通知公告", "id");

    // 站内信
    addPath("/system/message/broadcast",                        "post", "站内信", "broadcast");
    addPath("/system/message/inbox",                            "get", "站内信", "inbox");
    addPath("/system/message/push",                             "post", "站内信", "push");
    addPath("/system/message/readAll",                          "post", "站内信", "readAll");
    addPath("/system/message/unread",                           "get", "站内信", "unread");
    addPath("/system/message/{id}",                             "delete", "站内信", "id");
    addPath("/system/message/{id}/read",                        "post", "站内信", "read");

    // 通知渠道
    addPath("/system/notify/channel",                           "post", "通知渠道", "channel");
    addPath("/system/notify/channel/list",                      "get", "通知渠道", "list");
    addPath("/system/notify/channel/page",                      "get", "通知渠道", "page");
    addPath("/system/notify/channel/{id}",                      "delete", "通知渠道", "id");
    addPath("/system/notify/channel/{id}",                      "put", "通知渠道", "id");
    addPath("/system/notify/channel/{id}/test",                 "post", "通知渠道", "test");
    addPath("/system/notify/send",                              "post", "通知渠道", "send");

    // 邮件配置
    addPath("/system/emailConfig",                              "get", "邮件配置", "emailConfig");
    addPath("/system/emailConfig",                              "post", "邮件配置", "emailConfig");
    addPath("/system/emailConfig/test",                         "post", "邮件配置", "test");

    // 告警配置
    addPath("/system/monitorConfig",                            "get", "告警配置", "monitorConfig");
    addPath("/system/monitorConfig",                            "post", "告警配置", "monitorConfig");
    addPath("/system/monitorConfig/test",                       "post", "告警配置", "test");

    // SSL配置
    addPath("/system/ssl/config",                               "get", "SSL配置", "config");
    addPath("/system/ssl/config",                               "put", "SSL配置", "config");
    addPath("/system/ssl/uploadCert",                           "post", "SSL配置", "uploadCert");
    addPath("/system/ssl/uploadKey",                            "post", "SSL配置", "uploadKey");

    // 证书管理
    addPath("/system/cert/dns-providers",                       "get", "证书管理", "dns-providers");
    addPath("/system/cert/info",                                "get", "证书管理", "info");
    addPath("/system/cert/list",                                "get", "证书管理", "list");
    addPath("/system/cert/obtain",                              "post", "证书管理", "obtain");
    addPath("/system/cert/renew",                               "post", "证书管理", "renew");
    addPath("/system/cert/renew-check",                         "post", "证书管理", "renew-check");
    addPath("/system/cert/revoke",                              "post", "证书管理", "revoke");
    addPath("/system/cert/status",                              "get", "证书管理", "status");

    // 两步验证
    addPath("/system/totp/disable",                             "post", "两步验证", "disable");
    addPath("/system/totp/enable",                              "post", "两步验证", "enable");
    addPath("/system/totp/generate",                            "post", "两步验证", "generate");
    addPath("/system/totp/verify",                              "post", "两步验证", "verify");

    // 数据源
    addPath("/system/datasource",                               "post", "数据源", "datasource");
    addPath("/system/datasource/default/{name}",                "post", "数据源", "name");
    addPath("/system/datasource/list",                          "get", "数据源", "list");
    addPath("/system/datasource/query/{name}",                  "post", "数据源", "name");
    addPath("/system/datasource/test/{name}",                   "post", "数据源", "name");
    addPath("/system/datasource/{name}",                        "delete", "数据源", "name");

    // API Key
    addPath("/system/apikey",                                   "post", "API Key", "apikey");
    addPath("/system/apikey/list",                              "get", "API Key", "list");
    addPath("/system/apikey/page",                              "get", "API Key", "page");
    addPath("/system/apikey/{id}",                              "delete", "API Key", "id");
    addPath("/system/apikey/{id}",                              "put", "API Key", "id");

    // 监控
    addPath("/api/druid",                                       "get", "监控", "druid");
    addPath("/druid/{path}",                                    "get", "监控", "path");
    addPath("/monitor/stats",                                   "get", "监控", "stats");

    // 服务监控
    addPath("/monitor/server",                                  "get", "服务监控", "server");

    // 操作日志
    addPath("/monitor/operlog/clean",                           "delete", "操作日志", "clean");
    addPath("/monitor/operlog/export",                          "post", "操作日志", "export");
    addPath("/monitor/operlog/list",                            "get", "操作日志", "list");
    addPath("/monitor/operlog/{ids}",                           "delete", "操作日志", "ids");

    // 登录日志
    addPath("/monitor/logininfor/clean",                        "delete", "登录日志", "clean");
    addPath("/monitor/logininfor/export",                       "post", "登录日志", "export");
    addPath("/monitor/logininfor/list",                         "get", "登录日志", "list");
    addPath("/monitor/logininfor/unlock/{userName}",            "get", "登录日志", "userName");
    addPath("/monitor/logininfor/{ids}",                        "delete", "登录日志", "ids");

    // 在线用户
    addPath("/monitor/online/list",                             "get", "在线用户", "list");
    addPath("/monitor/online/{tokenId}",                        "delete", "在线用户", "tokenId");

    // 定时任务
    addPath("/monitor/job",                                     "post", "定时任务", "job");
    addPath("/monitor/job",                                     "put", "定时任务", "job");
    addPath("/monitor/job/changeStatus",                        "put", "定时任务", "changeStatus");
    addPath("/monitor/job/list",                                "get", "定时任务", "list");
    addPath("/monitor/job/run",                                 "put", "定时任务", "run");
    addPath("/monitor/job/{ids}",                               "delete", "定时任务", "ids");
    addPath("/monitor/job/{jobId}",                             "get", "定时任务", "jobId");

    // 任务日志
    addPath("/monitor/jobLog/clean",                            "delete", "任务日志", "clean");
    addPath("/monitor/jobLog/export",                           "post", "任务日志", "export");
    addPath("/monitor/jobLog/list",                             "get", "任务日志", "list");
    addPath("/monitor/jobLog/{ids}",                            "delete", "任务日志", "ids");

    // 缓存监控
    addPath("/monitor/cache",                                   "get", "缓存监控", "cache");
    addPath("/monitor/cache/clear",                             "post", "缓存监控", "clear");
    addPath("/monitor/cache/clearCacheAll",                     "delete", "缓存监控", "clearCacheAll");
    addPath("/monitor/cache/clearCacheKey/{cacheKey}",          "delete", "缓存监控", "cacheKey");
    addPath("/monitor/cache/clearCacheName/{cacheName}",        "delete", "缓存监控", "cacheName");
    addPath("/monitor/cache/cluster/nodes",                     "get", "缓存监控", "nodes");
    addPath("/monitor/cache/cluster/slots",                     "get", "缓存监控", "slots");
    addPath("/monitor/cache/events",                            "get", "缓存监控", "events");
    addPath("/monitor/cache/getKeys/{cacheName}",               "get", "缓存监控", "cacheName");
    addPath("/monitor/cache/getNames",                          "get", "缓存监控", "getNames");
    addPath("/monitor/cache/getValue/{cacheName}/{cacheKey}",   "get", "缓存监控", "cacheKey");
    addPath("/monitor/cache/key/{key}",                         "delete", "缓存监控", "key");
    addPath("/monitor/cache/key/{key}",                         "get", "缓存监控", "key");
    addPath("/monitor/cache/keys",                              "get", "缓存监控", "keys");
    addPath("/monitor/cache/stats",                             "get", "缓存监控", "stats");
    addPath("/monitor/cache/warmup",                            "post", "缓存监控", "warmup");

    // IP封禁
    addPath("/monitor/ip/banned",                               "get", "IP封禁", "banned");
    addPath("/monitor/ip/banned/{ip}",                          "delete", "IP封禁", "ip");
    addPath("/monitor/ip/blacklist",                            "get", "IP封禁", "blacklist");
    addPath("/monitor/ip/blacklist",                            "post", "IP封禁", "blacklist");
    addPath("/monitor/ip/blacklist/{ip}",                       "delete", "IP封禁", "ip");

    // WAF
    addPath("/monitor/waf/ban",                                 "post", "WAF", "ban");
    addPath("/monitor/waf/ban/{ip}",                            "delete", "WAF", "ip");
    addPath("/monitor/waf/bans",                                "get", "WAF", "bans");
    addPath("/monitor/waf/cidrs",                               "get", "WAF", "cidrs");
    addPath("/monitor/waf/cidrs",                               "post", "WAF", "cidrs");
    addPath("/monitor/waf/logs",                                "get", "WAF", "logs");
    addPath("/monitor/waf/rules",                               "get", "WAF", "rules");
    addPath("/monitor/waf/rules",                               "post", "WAF", "rules");
    addPath("/monitor/waf/rules/toggle",                        "post", "WAF", "toggle");
    addPath("/monitor/waf/rules/{name}",                        "delete", "WAF", "name");
    addPath("/monitor/waf/stats",                               "get", "WAF", "stats");
    addPath("/monitor/waf/ua-list",                             "delete", "WAF", "ua-list");
    addPath("/monitor/waf/ua-list",                             "get", "WAF", "ua-list");
    addPath("/monitor/waf/ua-list",                             "post", "WAF", "ua-list");
    addPath("/monitor/waf/uri-list",                            "delete", "WAF", "uri-list");
    addPath("/monitor/waf/uri-list",                            "get", "WAF", "uri-list");
    addPath("/monitor/waf/uri-list",                            "post", "WAF", "uri-list");

    // 日志文件
    addPath("/monitor/logfile/clean",                           "delete", "日志文件", "clean");
    addPath("/monitor/logfile/download",                        "get", "日志文件", "download");
    addPath("/monitor/logfile/list",                            "get", "日志文件", "list");
    addPath("/monitor/logfile/page",                            "get", "日志文件", "page");
    addPath("/monitor/logfile/search",                          "get", "日志文件", "search");

    // 慢日志
    addPath("/monitor/slowlog/clean",                           "delete", "慢日志", "clean");
    addPath("/monitor/slowlog/list",                            "get", "慢日志", "list");
    addPath("/monitor/slowlog/queue",                           "get", "慢日志", "queue");
    addPath("/monitor/slowlog/stats",                           "get", "慢日志", "stats");

    // 日志分析
    addPath("/monitor/logs/alerts",                             "get", "日志分析", "alerts");
    addPath("/monitor/logs/analysis",                           "get", "日志分析", "analysis");
    addPath("/monitor/logs/anomalies",                          "get", "日志分析", "anomalies");
    addPath("/monitor/logs/collector",                          "get", "日志分析", "collector");
    addPath("/monitor/logs/errors",                             "get", "日志分析", "errors");
    addPath("/monitor/logs/hot-files",                          "get", "日志分析", "hot-files");
    addPath("/monitor/logs/hot-messages",                       "get", "日志分析", "hot-messages");
    addPath("/monitor/logs/performance",                        "get", "日志分析", "performance");
    addPath("/monitor/logs/search",                             "get", "日志分析", "search");
    addPath("/monitor/logs/stats",                              "get", "日志分析", "stats");
    addPath("/monitor/logs/trends",                             "get", "日志分析", "trends");
    addPath("/monitor/logs/warnings",                           "get", "日志分析", "warnings");

    // 审计检索
    addPath("/monitor/audit/aggs",                              "get", "审计检索", "aggs");
    addPath("/monitor/audit/cleanup",                           "post", "审计检索", "cleanup");
    addPath("/monitor/audit/search",                            "get", "审计检索", "search");
    addPath("/monitor/audit/status",                            "get", "审计检索", "status");

    // 告警
    addPath("/monitor/alert/aggregated",                        "get", "告警", "aggregated");
    addPath("/monitor/alert/alerts",                            "get", "告警", "alerts");
    addPath("/monitor/alert/alerts/{id}",                       "get", "告警", "id");
    addPath("/monitor/alert/alerts/{id}/ack",                   "post", "告警", "ack");
    addPath("/monitor/alert/rules",                             "get", "告警", "rules");
    addPath("/monitor/alert/rules",                             "post", "告警", "rules");
    addPath("/monitor/alert/rules/{id}",                        "delete", "告警", "id");
    addPath("/monitor/alert/rules/{id}",                        "put", "告警", "id");
    addPath("/monitor/alert/stats",                             "get", "告警", "stats");

    // 备份
    addPath("/monitor/backup/list",                             "get", "备份", "list");
    addPath("/monitor/backup/log",                              "get", "备份", "log");
    addPath("/monitor/backup/now",                              "post", "备份", "now");
    addPath("/monitor/backup/restore",                          "post", "备份", "restore");
    addPath("/monitor/backup/{filename}",                       "delete", "备份", "filename");

    // 运维
    addPath("/health",                                          "get", "运维", "health");
    addPath("/live",                                            "get", "运维", "live");
    addPath("/metrics",                                         "get", "运维", "metrics");
    addPath("/monitor/ops/overview",                            "get", "运维", "overview");
    addPath("/monitor/ops/reload",                              "post", "运维", "reload");
    addPath("/monitor/ops/restart",                             "post", "运维", "restart");
    addPath("/monitor/restart/confirm",                         "post", "运维", "confirm");
    addPath("/monitor/restart/online",                          "get", "运维", "online");
    addPath("/monitor/restart/page",                            "get", "运维", "page");
    addPath("/ready",                                           "get", "运维", "ready");
    addPath("/version",                                         "get", "运维", "version");
    addPath("/welcome",                                         "get", "运维", "welcome");

    // 任务队列
    addPath("/monitor/taskqueue/deadletter/{type}",             "delete", "任务队列", "type");
    addPath("/monitor/taskqueue/requeue/{id}",                  "post", "任务队列", "id");
    addPath("/monitor/taskqueue/stats",                         "get", "任务队列", "stats");
    addPath("/monitor/taskqueue/task/{id}",                     "get", "任务队列", "id");
    addPath("/monitor/taskqueue/task/{id}/log",                 "get", "任务队列", "log");

    // WebSocket
    addPath("/monitor/ws/cluster",                              "get", "WebSocket", "cluster");
    addPath("/monitor/ws/online",                               "get", "WebSocket", "online");

    // OA
    addPath("/oa/dashboard",                                    "get", "OA", "dashboard");

    // OA审批
    addPath("/oa/approval",                                     "post", "OA审批", "approval");
    addPath("/oa/approval",                                     "put", "OA审批", "approval");
    addPath("/oa/approval/list",                                "get", "OA审批", "list");
    addPath("/oa/approval/template/list",                       "get", "OA审批", "list");
    addPath("/oa/approval/{id}",                                "get", "OA审批", "id");
    addPath("/oa/approval/{id}/review",                         "post", "OA审批", "review");

    // OA知识库
    addPath("/oa/knowledge",                                    "post", "OA知识库", "knowledge");
    addPath("/oa/knowledge",                                    "put", "OA知识库", "knowledge");
    addPath("/oa/knowledge/list",                               "get", "OA知识库", "list");
    addPath("/oa/knowledge/{id}",                               "get", "OA知识库", "id");
    addPath("/oa/knowledge/{id}/comment",                       "post", "OA知识库", "comment");
    addPath("/oa/knowledge/{id}/comment/list",                  "get", "OA知识库", "list");
    addPath("/oa/knowledge/{id}/favorite",                      "post", "OA知识库", "favorite");
    addPath("/oa/knowledge/{id}/like",                          "post", "OA知识库", "like");

    // OA会议
    addPath("/oa/meeting",                                      "post", "OA会议", "meeting");
    addPath("/oa/meeting",                                      "put", "OA会议", "meeting");
    addPath("/oa/meeting/list",                                 "get", "OA会议", "list");
    addPath("/oa/meeting/room",                                 "post", "OA会议", "room");
    addPath("/oa/meeting/room",                                 "put", "OA会议", "room");
    addPath("/oa/meeting/room/list",                            "get", "OA会议", "list");

    // OA资产
    addPath("/oa/asset/borrow",                                 "post", "OA资产", "borrow");
    addPath("/oa/asset/borrow/list",                            "get", "OA资产", "list");
    addPath("/oa/asset/borrow/{id}/return",                     "post", "OA资产", "return");

    // OA车辆
    addPath("/oa/vehicle/list",                                 "get", "OA车辆", "list");
    addPath("/oa/vehicle/usage",                                "post", "OA车辆", "usage");

    // OA待办
    addPath("/oa/todo/my",                                      "get", "OA待办", "my");

    // OA工作流
    addPath("/oa/workflow/{workflowId}/nodes",                  "get", "OA工作流", "nodes");

    // 流程引擎
    addPath("/flow/definition",                                 "post", "流程引擎", "definition");
    addPath("/flow/definition",                                 "put", "流程引擎", "definition");
    addPath("/flow/definition/list",                            "get", "流程引擎", "list");
    addPath("/flow/definition/{id}",                            "delete", "流程引擎", "id");
    addPath("/flow/instance/list",                              "get", "流程引擎", "list");
    addPath("/flow/instance/start",                             "post", "流程引擎", "start");
    addPath("/flow/instance/{id}",                              "get", "流程引擎", "id");
    addPath("/flow/instance/{id}/cancel",                       "post", "流程引擎", "cancel");
    addPath("/flow/task/done",                                  "get", "流程引擎", "done");
    addPath("/flow/task/todo",                                  "get", "流程引擎", "todo");
    addPath("/flow/task/{id}/approve",                          "post", "流程引擎", "approve");
    addPath("/flow/task/{id}/reject",                           "post", "流程引擎", "reject");

    // 代码生成
    addPath("/tool/gen",                                        "put", "代码生成", "gen");
    addPath("/tool/gen/batchGenCode",                           "get", "代码生成", "batchGenCode");
    addPath("/tool/gen/column/{tableId}",                       "get", "代码生成", "tableId");
    addPath("/tool/gen/createTable",                            "post", "代码生成", "createTable");
    addPath("/tool/gen/db/list",                                "get", "代码生成", "list");
    addPath("/tool/gen/genCode/{tableName}",                    "get", "代码生成", "tableName");
    addPath("/tool/gen/importTable",                            "post", "代码生成", "importTable");
    addPath("/tool/gen/list",                                   "get", "代码生成", "list");
    addPath("/tool/gen/preview/{tableId}",                      "get", "代码生成", "tableId");
    addPath("/tool/gen/synchDb/{tableName}",                    "get", "代码生成", "tableName");
    addPath("/tool/gen/{tableIds}",                             "delete", "代码生成", "tableIds");
    addPath("/tool/gen/{tableId}",                              "get", "代码生成", "tableId");

    // 工具
    addPath("/tool/build",                                      "post", "工具", "build");
    addPath("/tool/build",                                      "put", "工具", "build");
    addPath("/tool/build/list",                                 "get", "工具", "list");
    addPath("/tool/build/{ids}",                                "delete", "工具", "ids");
    addPath("/tool/build/{id}",                                 "get", "工具", "id");
    addPath("/tool/websiteInfo",                                "get", "工具", "websiteInfo");

    // AI推理
    addPath("/ai",                                              "get", "AI推理", "ai");
    addPath("/ai/api/chat",                                     "post", "AI推理", "chat");
    addPath("/ai/api/info",                                     "get", "AI推理", "info");
    addPath("/ai/api/session",                                  "post", "AI推理", "session");
    addPath("/ai/api/session/{id}",                             "delete", "AI推理", "id");
    addPath("/ai/api/session/{id}/clear",                       "post", "AI推理", "clear");
    addPath("/ai/api/session/{id}/messages",                    "get", "AI推理", "messages");
    addPath("/ai/api/sessions",                                 "get", "AI推理", "sessions");
    addPath("/ai/chat",                                         "post", "AI推理", "chat");
    addPath("/ai/generate",                                     "post", "AI推理", "generate");
    addPath("/ai/health",                                       "get", "AI推理", "health");
    addPath("/ai/onnx/infer",                                   "post", "AI推理", "infer");
    addPath("/ai/onnx/load",                                    "post", "AI推理", "load");
    addPath("/ai/onnx/models",                                  "get", "AI推理", "models");
    addPath("/ai/onnx/status",                                  "get", "AI推理", "status");
    addPath("/ai/page",                                         "get", "AI推理", "page");
    addPath("/ai/transcribe",                                   "post", "AI推理", "transcribe");

    // IoT设备
    addPath("/iot/devices",                                     "get", "IoT设备", "devices");
    addPath("/iot/devices",                                     "post", "IoT设备", "devices");
    addPath("/iot/devices/{id}",                                "delete", "IoT设备", "id");
    addPath("/iot/devices/{id}/ping",                           "get", "IoT设备", "ping");
    addPath("/iot/modbus/poll",                                 "post", "IoT设备", "poll");
    addPath("/iot/modbus/read",                                 "post", "IoT设备", "read");
    addPath("/iot/modbus/write",                                "post", "IoT设备", "write");
    addPath("/iot/mqtt/devices",                                "get", "IoT设备", "devices");
    addPath("/iot/mqtt/messages",                               "get", "IoT设备", "messages");
    addPath("/iot/mqtt/publish",                                "post", "IoT设备", "publish");
    addPath("/iot/mqtt/status",                                 "get", "IoT设备", "status");

    // 国密
    addPath("/gm/password/hash",                                "post", "国密", "hash");
    addPath("/gm/password/verify",                              "post", "国密", "verify");
    addPath("/gm/sm2/genkey",                                   "get", "国密", "genkey");
    addPath("/gm/sm2/sign",                                     "post", "国密", "sign");
    addPath("/gm/sm2/verify",                                   "post", "国密", "verify");
    addPath("/gm/sm3",                                          "post", "国密", "sm3");
    addPath("/gm/sm4/decrypt",                                  "post", "国密", "decrypt");
    addPath("/gm/sm4/encrypt",                                  "post", "国密", "encrypt");

    // OAuth2
    addPath("/oauth2/authorize/{provider}",                     "get", "OAuth2", "provider");
    addPath("/oauth2/bind/{provider}",                          "delete", "OAuth2", "provider");
    addPath("/oauth2/bind/{provider}",                          "post", "OAuth2", "provider");
    addPath("/oauth2/callback/{provider}",                      "get", "OAuth2", "provider");
    addPath("/oauth2/providers",                                "get", "OAuth2", "providers");

    // SSO
    addPath("/sso/authorize",                                   "get", "SSO", "authorize");
    addPath("/sso/clients",                                     "get", "SSO", "clients");
    addPath("/sso/clients",                                     "post", "SSO", "clients");
    addPath("/sso/clients/{id}",                                "delete", "SSO", "id");
    addPath("/sso/introspect",                                  "post", "SSO", "introspect");
    addPath("/sso/revoke",                                      "post", "SSO", "revoke");
    addPath("/sso/token",                                       "post", "SSO", "token");
    addPath("/sso/userinfo",                                    "get", "SSO", "userinfo");

    // 短信
    addPath("/sms/code",                                        "post", "短信", "code");
    addPath("/sms/log/list",                                    "get", "短信", "list");
    addPath("/sms/send",                                        "post", "短信", "send");
    addPath("/sms/template",                                    "post", "短信", "template");
    addPath("/sms/template",                                    "put", "短信", "template");
    addPath("/sms/template/list",                               "get", "短信", "list");
    addPath("/sms/template/{id}",                               "delete", "短信", "id");
    addPath("/sms/verify",                                      "post", "短信", "verify");

    // 数据大屏
    addPath("/screen/overview",                                 "get", "数据大屏", "overview");
    addPath("/screen/realtime",                                 "get", "数据大屏", "realtime");

    // 插件
    addPath("/plugin/discover",                                 "get", "插件", "discover");
    addPath("/plugin/list",                                     "get", "插件", "list");
    addPath("/plugin/menus",                                    "get", "插件", "menus");
    addPath("/plugin/register/{name}",                          "post", "插件", "name");
    addPath("/plugin/reload/{name}",                            "post", "插件", "name");
    addPath("/plugin/{name}",                                   "delete", "插件", "name");
    addPath("/plugin/{name}",                                   "get", "插件", "name");
    addPath("/plugin/{name}/frontend/{*path}",                  "get", "插件", "*path");
    addPath("/plugin/{name}/menus",                             "get", "插件", "menus");

    // 通用
    addPath("/common/download",                                 "get", "通用", "download");
    addPath("/common/file",                                     "delete", "通用", "file");
    addPath("/common/files",                                    "get", "通用", "files");
    addPath("/common/upload",                                   "post", "通用", "upload");

    // 仪表盘
    addPath("/dashboard/stats",                                 "get", "仪表盘", "stats");

    // 文档
    addPath("/api-docs",                                        "get", "文档", "api-docs");
    addPath("/api-docs/index.html",                             "get", "文档", "index.html");
    addPath("/api-docs/openapi.json",                           "get", "文档", "openapi.json");
    addPath("/swagger-ui/",                                     "get", "文档", "swagger-ui");
    addPath("/swagger-ui/index.html",                           "get", "文档", "index.html");
    addPath("/v2/api-docs",                                     "get", "文档", "api-docs");
    addPath("/v3/api-docs",                                     "get", "文档", "api-docs");

    // 其他
    addPath("/.well-known/openid-configuration",                "get", "其他", "openid-configuration");
    addPath("/api/%E5%81%A5%E5%BA%B7",                          "get", "其他", "/api/%E5%81%A5%E5%BA%B7");
    addPath("/api/license/heartbeat",                           "post", "其他", "heartbeat");
    addPath("/api/license/issue",                               "post", "其他", "issue");
    addPath("/api/license/list",                                "get", "其他", "list");
    addPath("/api/license/page",                                "get", "其他", "page");
    addPath("/api/license/verify",                              "post", "其他", "verify");
    addPath("/api/license/{id}",                                "delete", "其他", "id");
    addPath("/api/license/{id}/export",                         "get", "其他", "export");
    addPath("/api/path",                                        "get", "其他", "path");
    addPath("/api/services/status",                             "get", "其他", "status");
    addPath("/api/video/random",                                "get", "其他", "random");
    addPath("/ws/ticket",                                       "get", "其他", "ticket");
    return spec;
}

/// 构建 OpenAPI JSON 字符串
inline std::string buildJson() {
    return build().toStyledString();
}

} // namespace OpenApiSpec
