/**
 * @file SysLoginCtrl.h
 * @brief 系统登录控制器 — 用户认证、注册、验证码、密码重置等功能
 * 
 * 功能概述：
 *   - 用户登录：支持用户名/密码认证，返回 JWT 令牌
 *   - 用户注册：支持邮箱验证、密码复杂度检查、IP 限流
 *   - 验证码：支持数学运算、字母、数字、混合四种模式，生成 GIF 格式
 *   - 忘记密码：邮箱验证码重置密码
 *   - 用户信息：获取登录用户详情（含部门、角色、权限）
 *   - 菜单路由：获取用户可访问的菜单和路由
 *   - 健康检查：检查数据库、缓存、会话状态
 *   - 版本信息：返回应用版本和构建时间
 * 
 * API 路由列表：
 *   - POST /login - 用户登录
 *   - POST /logout - 用户登出
 *   - GET /getInfo - 获取登录用户信息（需认证）
 *   - GET /getRouters - 获取用户菜单路由（需认证）
 *   - POST /register - 用户注册
 *   - GET /captchaImage - 获取验证码
 *   - GET /challenge - 获取一次性挑战令牌
 *   - POST /forgotPassword - 忘记密码（发送验证码）
 *   - POST /resetPassword - 重置密码
 *   - POST /sendRegCode - 发送注册邮箱验证码
 *   - GET /health - 健康检查
 *   - GET /version - 获取版本信息
 * 
 * 安全特性：
 *   - IP 限流：防止暴力破解和批量注册
 *   - IP 失败锁：连续失败 10 次后锁定 30 分钟
 *   - 密码复杂度：至少 8 位，含大小写字母、数字、特殊字符
 *   - 邮箱验证：支持邮箱验证码验证
 *   - 验证码防护：支持多种验证码模式，防止验证码洪水
 *   - 日志记录：记录登录、登出、注册等操作
 * 
 * 验证码模式：
 *   - "math" - 数字四则运算（默认）
 *   - "char"/"letter" - 4 位大写字母
 *   - "digit"/"number" - 4 位纯数字
 *   - "mixed" - 随机选择上述模式
 * 
 * 缓存策略：
 *   - userinfo:{userId} - 用户详情缓存（5 分钟）
 *   - routers:{userId} - 菜单路由缓存（30 分钟）
 *   - captcha:{uuid} - 验证码答案缓存（2 分钟）
 *   - regcode:{email} - 注册验证码缓存（5 分钟）
 *   - reset_code:{email} - 密码重置验证码缓存（15 分钟）
 * 
 * @see SysLoginService - 登录业务逻辑
 * @see TokenService - JWT 令牌服务
 * @see SysMenuService - 菜单服务
 * @see SysConfigService - 系统配置服务
 */

#pragma once
#include <drogon/HttpController.h>
#include <drogon/utils/Utilities.h>
#include <sstream>
#include <random>
#include <unordered_map>
#include <algorithm>
#include "../../common/AjaxResult.h"
#include "../../common/I18nService.h"
#include "../../common/TokenCache.h"
#include "../../common/SecurityUtils.h"
#include "../../filters/PermFilter.h"
#include "../../services/DatabaseService.h"
#include "../services/SysLoginService.h"
#include "../services/TokenService.h"
#include "../services/SysMenuService.h"
#include "../services/SysConfigService.h"
#include "../services/SysPasswordService.h"
#include "../../common/IpUtils.h"
#include "../../common/RateLimiter.h"
#include "../../common/MetricsCollector.h"
#include "../../common/SmtpUtils.h"
#include "SysEmailConfigCtrl.h"
#include "../../captcha/CaptchaClient.h"

/**
 * @class SysLoginCtrl
 * @brief 系统登录控制器
 * 
 * 处理用户认证、注册、验证码、密码重置等相关的 HTTP 请求。
 * 
 * API 端点：
 *   - POST /login - 用户登录
 *   - POST /logout - 用户登出
 *   - GET /getInfo - 获取登录用户信息
 *   - GET /getRouters - 获取用户菜单路由
 *   - POST /register - 用户注册
 *   - GET /captchaImage - 获取验证码
 *   - GET /challenge - 获取一次性挑战令牌
 *   - POST /forgotPassword - 忘记密码
 *   - POST /resetPassword - 重置密码
 *   - POST /sendRegCode - 发送注册验证码
 *   - GET /health - 健康检查
 *   - GET /version - 获取版本信息
 */
class SysLoginCtrl : public drogon::HttpController<SysLoginCtrl> {
public:
    METHOD_LIST_BEGIN
        ADD_METHOD_TO(SysLoginCtrl::login,           "/login",          drogon::Post);
        ADD_METHOD_TO(SysLoginCtrl::logout,          "/logout",         drogon::Post);
        ADD_METHOD_TO(SysLoginCtrl::refreshToken,    "/refreshToken",   drogon::Post, "JwtAuthFilter");
        ADD_METHOD_TO(SysLoginCtrl::getInfo,         "/getInfo",        drogon::Get,  "JwtAuthFilter");
        ADD_METHOD_TO(SysLoginCtrl::getRouters,      "/getRouters",     drogon::Get,  "JwtAuthFilter");
        ADD_METHOD_TO(SysLoginCtrl::doRegister,      "/register",       drogon::Post);
        ADD_METHOD_TO(SysLoginCtrl::captcha,         "/captchaImage",   drogon::Get);
        ADD_METHOD_TO(SysLoginCtrl::challenge,       "/challenge",      drogon::Get);
        ADD_METHOD_TO(SysLoginCtrl::forgotPassword,  "/forgotPassword", drogon::Post);
        ADD_METHOD_TO(SysLoginCtrl::resetPassword,   "/resetPassword",  drogon::Post);
        ADD_METHOD_TO(SysLoginCtrl::sendRegCode,     "/sendRegCode",    drogon::Post);
        ADD_METHOD_TO(SysLoginCtrl::health,          "/health",         drogon::Get);
        ADD_METHOD_TO(SysLoginCtrl::version,         "/version",        drogon::Get);
    METHOD_LIST_END

    /**
     * @brief 检查密码复杂度
     * 
     * 验证密码是否满足复杂度要求：
     *   - 长度：8-20 位
     *   - 必须包含大小写字母
     *   - 必须包含数字
     *   - 必须包含特殊字符
     * 
     * @param pwd 待检查的密码
     * @return 空字符串表示通过，否则返回错误提示信息
     */
    static std::string checkPasswordComplexity(const std::string& pwd) {
        // 检查长度
        if (pwd.size() < 8)  return "密码长度不能少于8位";
        if (pwd.size() > 20) return "密码长度不能超过20位";
        
        // 初始化字符类型标志
        bool hasUpper = false, hasLower = false, hasDigit = false, hasSpecial = false;
        
        // 遍历密码，检查字符类型
        for (unsigned char c : pwd) {
            if (std::isupper(c))      hasUpper   = true;    ///< 大写字母
            else if (std::islower(c)) hasLower   = true;    ///< 小写字母
            else if (std::isdigit(c)) hasDigit   = true;    ///< 数字
            else                       hasSpecial = true;    ///< 特殊字符
        }
        
        // 检查是否包含大小写字母
        if (!hasUpper || !hasLower) return "密码必须包含大小写字母";
        
        // 检查是否包含数字
        if (!hasDigit)               return "密码必须包含数字";
        
        // 检查是否包含特殊字符
        if (!hasSpecial)             return "密码必须包含特殊字符";
        
        // 所有检查通过
        return "";
    }

    /**
     * @brief 用户登录
     * 
     * POST /login - 用户名/密码认证，返回 JWT 令牌
     * 
     * 请求体格式：
     *   {
     *     "username": "admin",
     *     "password": "123456",
     *     "code": "1234",           // 验证码答案
     *     "uuid": "uuid-xxx"        // 验证码 UUID
     *   }
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功",
     *     "token": "eyJhbG..."
     *   }
     * 
     * 安全防护：
     *   - IP 限流：每分钟最多 30 次登录尝试
     *   - IP 失败锁：10 次失败后锁定 30 分钟（内网 IP 除外）
     *   - 登录日志：记录所有登录尝试
     *   - 性能指标：记录登录成功/失败
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void login(const drogon::HttpRequestPtr &req,
               std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        // 限流：同 IP 每分钟最多 30 次登录尝试，防止分布式用户名轮换的暴力破解
        std::string ip = IpUtils::getIpAddr(req);
        if (!RateLimiter::instance().allowKey("login:ip:" + ip, 30, 60)) {
            RESP_ERR(cb, "登录尝试过于频繁，请 1 分钟后重试");
            return;
        }

        // IP 失败累计锁：10 次/30 分钟（白名单内网 IP 不计）
        const int   IP_FAIL_THRESHOLD = 10;
        const int   IP_LOCK_SECONDS   = 30 * 60;
        std::string ipFailKey = "login:fail:ip:" + ip;
        if (!IpUtils::isIntranetIp(ip)) {
            auto cur = MemCache::instance().getString(ipFailKey);
            int n = 0;
            if (cur && !cur->empty()) { try { n = std::stoi(*cur); } catch (...) {} }
            if (n >= IP_FAIL_THRESHOLD) {
                LOG_WARN << "[Security] login blocked by IP lock ip=" << ip << " fails=" << n;
                RESP_ERR(cb, "登录失败次数过多，请 30 分钟后再试");
                return;
            }
        }

        auto body = req->getJsonObject();
        if (!body) { RESP_ERR(cb, "请求体格式错误"); return; }

        std::string username = (*body).get("username", "").asString();
        std::string password = (*body).get("password", "").asString();
        std::string code     = (*body).get("code",     "").asString();
        std::string uuid     = (*body).get("uuid",     "").asString();

        try {
            auto token = SysLoginService::instance().login(username, password, code, uuid, req);
            // 登录成功，清空 IP 失败计数
            MemCache::instance().remove(ipFailKey);
            MetricsCollector::instance().onLoginSuccess();
            auto result = AjaxResult::successMap();
            result["token"] = token;
            RESP_JSON(cb, result);
        } catch (const std::exception &e) {
            MetricsCollector::instance().onLoginFail();
            // 失败 IP 计数 +1（白名单内网不计）
            if (!IpUtils::isIntranetIp(ip)) {
                int n = 0;
                auto cur = MemCache::instance().getString(ipFailKey);
                if (cur && !cur->empty()) { try { n = std::stoi(*cur); } catch (...) {} }
                ++n;
                MemCache::instance().setString(ipFailKey, std::to_string(n), IP_LOCK_SECONDS);
                if (n == IP_FAIL_THRESHOLD) {
                    LOG_WARN << "[Security] IP locked due to repeated login failures ip="
                             << ip << " count=" << n;
                }
            }
            RESP_ERR(cb, TR(req, e.what()));
        }
    }

    /**
     * @brief 用户登出
     * 
     * POST /logout - 清除用户会话，记录登出日志
     * 
     * 请求：需要 JWT 认证
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功"
     *   }
     * 
     * 登出流程：
     *   1. 获取登录用户信息
     *   2. 清除令牌缓存
     *   3. 记录登出日志
     *   4. 异步获取 IP 地址信息（非内网）
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void logout(const drogon::HttpRequestPtr &req,
                std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        try {
            // 获取登录用户信息
            auto userOpt = TokenService::instance().getLoginUser(req);
            if (userOpt) {
                // 清除令牌缓存
                TokenService::instance().delLoginUser(userOpt->token);
                
                // 获取请求信息
                std::string ip       = IpUtils::getIpAddr(req);
                std::string user     = userOpt->userName;
                std::string location = IpUtils::getIpLocation(ip);
                
                // 记录登出日志
                auto insRes = DatabaseService::instance().queryParams(
                    "INSERT INTO sys_logininfor(user_name,ipaddr,login_location,status,msg,login_time) "
                    "VALUES($1,$2,$3,'0','退出成功',NOW()) RETURNING info_id",
                    {user, ip, location});
                
                // 异步获取精确的 IP 地址信息（非内网）
                if (!IpUtils::isIntranetIp(ip) && insRes.ok() && insRes.rows() > 0) {
                    std::string infoId = insRes.str(0, 0);
                    // 异步更新地理位置信息
                    IpUtils::getIpLocationAsync(ip, [infoId](std::string loc) {
                        DatabaseService::instance().execParams(
                            "UPDATE sys_logininfor SET login_location=$1 WHERE info_id=$2",
                            {loc, infoId});
                    });
                }
            }
        } catch (...) {}
        
        // 返回成功响应
        RESP_MSG(cb, "操作成功");
    }

    /**
     * @brief 刷新令牌（续期）
     *
     * POST /refreshToken - 用当前有效 JWT 换新 token，旧 token 立即失效
     *
     * 机制：createToken 生成新 uuid 的 JWT 并重置过期时间；
     *       delLoginUser 删除旧 token 的 TokenCache 条目 →
     *       JwtAuthFilter 下次校验旧 token 时 cache miss → 401。
     *       等效于"旧 token 拉黑"（有状态 JWT 天然支持）。
     *
     * 响应：{"code":200, "token":"<new_jwt>"}
     */
    void refreshToken(const drogon::HttpRequestPtr &req,
                      std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        auto userOpt = TokenService::instance().getLoginUser(req);
        if (!userOpt) {
            RESP_401(cb); return;
        }
        LoginUser u = *userOpt;
        std::string oldUuid = u.token;              // user.token 存的是 uuid
        std::string newJwt  = TokenService::instance().createToken(u, req);
        TokenService::instance().delLoginUser(oldUuid);   // 旧 token 立即失效
        auto result = AjaxResult::successMap();
        result["token"] = newJwt;
        RESP_JSON(cb, result);
    }

    /**
     * @brief 获取登录用户信息
     * 
     * GET /getInfo - 获取当前登录用户的详细信息
     * 
     * 请求：需要 JWT 认证（JwtAuthFilter）
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功",
     *     "user": {
     *       "userId": 1,
     *       "userName": "admin",
     *       "nickName": "管理员",
     *       "email": "admin@example.com",
     *       "phonenumber": "15888888888",
     *       "sex": "0",
     *       "avatar": "",
     *       "status": "0",
     *       "loginIp": "127.0.0.1",
     *       "loginDate": "2026-06-10 12:00:00",
     *       "createTime": "2026-01-01 00:00:00",
     *       "remark": "管理员",
     *       "admin": true,
     *       "dept": {
     *         "deptId": 100,
     *         "deptName": "深圳总公司",
     *         "leader": "若依"
     *       },
     *       "roles": [...]
     *     },
     *     "roles": ["admin"],
     *     "permissions": ["*:*:*"]
     *   }
     * 
     * 缓存策略：
     *   - 缓存键：userinfo:{userId}
     *   - 有效期：5 分钟
     *   - 失效触发：用户信息修改、角色变更
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void getInfo(const drogon::HttpRequestPtr &req,
                 std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        auto user = GET_LOGIN_USER(req);
        long userId = user.userId;

        // 优先读缓存（user 详情 + 嵌套 dept + 嵌套 roles），permissions/roles 仍取自 TokenCache 保持最新
        auto cacheKey = "userinfo:" + std::to_string(userId);
        auto cachedUser = MemCache::instance().getJson(cacheKey);
        Json::Value userJson;
        if (cachedUser) {
            userJson = *cachedUser;
        } else {
            auto& db = DatabaseService::instance();
            auto res = db.queryParams(
                "SELECT u.user_id,u.dept_id,u.user_name,u.nick_name,u.email,"
                "u.phonenumber,u.sex,u.avatar,u.status,u.login_ip,u.login_date,"
                "u.create_time,u.remark,"
                "d.dept_id,d.dept_name,COALESCE(d.leader,'') "
                "FROM sys_user u LEFT JOIN sys_dept d ON u.dept_id=d.dept_id "
                "WHERE u.user_id=$1", {std::to_string(userId)});

            if (!res.ok() || res.rows() == 0) { RESP_401(cb); return; }

            userJson["userId"]      = (Json::Int64)res.longVal(0, 0);
            userJson["deptId"]      = (Json::Int64)res.longVal(0, 1);
            userJson["userName"]    = res.str(0, 2);
            userJson["nickName"]    = res.str(0, 3);
            userJson["email"]       = res.str(0, 4);
            userJson["phonenumber"] = res.str(0, 5);
            userJson["sex"]         = res.str(0, 6);
            userJson["avatar"]      = res.str(0, 7);
            userJson["status"]      = res.str(0, 8);
            userJson["loginIp"]     = res.str(0, 9);
            userJson["loginDate"]   = fmtTs(res.str(0, 10));
            userJson["createTime"]  = fmtTs(res.str(0, 11));
            userJson["remark"]      = res.str(0, 12);
            userJson["admin"]       = SecurityUtils::isAdmin(userId);

            Json::Value dept;
            dept["deptId"]   = (Json::Int64)res.longVal(0, 13);
            dept["deptName"] = res.str(0, 14);
            dept["leader"]   = res.str(0, 15);
            userJson["dept"] = dept;

            auto roleRes = db.queryParams(
                "SELECT r.role_id,r.role_name,r.role_key,r.role_sort,r.status "
                "FROM sys_role r INNER JOIN sys_user_role ur ON r.role_id=ur.role_id "
                "WHERE ur.user_id=$1 AND r.del_flag='0'", {std::to_string(userId)});
            Json::Value userRoles(Json::arrayValue);
            if (roleRes.ok()) for (int i = 0; i < roleRes.rows(); ++i) {
                Json::Value r;
                r["roleId"]   = (Json::Int64)roleRes.longVal(i, 0);
                r["roleName"] = roleRes.str(i, 1);
                r["roleKey"]  = roleRes.str(i, 2);
                r["roleSort"] = roleRes.str(i, 3);
                r["status"]   = roleRes.str(i, 4);
                r["admin"]    = (roleRes.longVal(i, 0) == 1);
                userRoles.append(r);
            }
            userJson["roles"] = userRoles;

            // 5 分钟 TTL；用户信息修改/角色变更时由各 Ctrl 主动失效
            MemCache::instance().setJson(cacheKey, userJson, 300);
        }

        // permissions/roles 字段每次从 TokenCache 取最新
        Json::Value roles(Json::arrayValue);
        for (auto &r : user.roles) roles.append(r);
        Json::Value perms(Json::arrayValue);
        for (auto &p : user.permissions) perms.append(p);

        auto result = AjaxResult::successMap();
        result["user"]        = userJson;
        result["roles"]       = roles;
        result["permissions"] = perms;
        RESP_JSON(cb, result);
    }

    // 失效指定用户的 getInfo 缓存（profile/role/dept 变更时调用）
    static void invalidateUserInfoCache(long userId) {
        MemCache::instance().remove("userinfo:" + std::to_string(userId));
    }
    static void invalidateAllUserInfoCache() {
        MemCache::instance().removeByPrefix("userinfo:");
    }

    /**
     * @brief 获取用户菜单路由
     * 
     * GET /getRouters - 获取当前用户可访问的菜单和路由
     * 
     * 请求：需要 JWT 认证（JwtAuthFilter）
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功",
     *     "data": [
     *       {
     *         "name": "System",
     *         "path": "system",
     *         "hidden": false,
     *         "redirect": "noRedirect",
     *         "component": "Layout",
     *         "alwaysShow": true,
     *         "meta": {
     *           "title": "系统管理",
     *           "icon": "system",
     *           "noCache": false,
     *           "link": null
     *         },
     *         "children": [...]
     *       }
     *     ]
     *   }
     * 
     * 缓存策略：
     *   - 缓存键：routers:{userId}
     *   - 有效期：30 分钟
     *   - 失效触发：角色权限变更、菜单变更
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void getRouters(const drogon::HttpRequestPtr &req,
                    std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        // 获取用户 ID
        long userId = GET_USER_ID(req);
        
        // 构建缓存键
        auto cacheKey = "routers:" + std::to_string(userId);
        
        // 优先读缓存
        auto cached = MemCache::instance().getJson(cacheKey);
        if (cached) { 
            RESP_OK(cb, *cached); 
            return; 
        }
        
        // 从数据库构建菜单树
        auto menus = SysMenuService::instance().buildMenusForUser(userId);
        
        // 缓存菜单树（30 分钟）
        MemCache::instance().setJson(cacheKey, menus, 1800);
        
        // 返回菜单树
        RESP_OK(cb, menus);
    }

    /**
     * @brief 失效指定用户的菜单缓存
     * 
     * 在角色权限或菜单配置变更后调用，清除该用户的菜单缓存。
     * 
     * @param userId 用户 ID
     */
    static void invalidateRouterCache(long userId) {
        MemCache::instance().remove("routers:" + std::to_string(userId));
    }

    /**
     * @brief 失效所有用户的菜单缓存
     * 
     * 在全局角色权限或菜单配置变更后调用，清除所有用户的菜单缓存。
     */
    static void invalidateAllRouterCache() {
        MemCache::instance().removeByPrefix("routers:");
    }

    /**
     * @brief 用户注册
     * 
     * POST /register - 新用户注册
     * 
     * 请求体格式：
     *   {
     *     "username": "newuser",
     *     "password": "Abc123!@#",
     *     "code": "1234",           // 验证码答案
     *     "uuid": "uuid-xxx",       // 验证码 UUID
     *     "email": "user@example.com",
     *     "emailCode": "123456"     // 邮箱验证码（可选）
     *   }
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功"
     *   }
     * 
     * 注册流程：
     *   1. 检查系统是否开启注册功能
     *   2. IP 限流检查（防止批量注册）
     *   3. 验证码校验
     *   4. 内容校验（用户名、密码、邮箱）
     *   5. 邮箱验证码校验（如果启用）
     *   6. 用户名唯一性检查
     *   7. 创建用户账户
     *   8. 绑定默认角色
     *   9. 记录注册日志
     * 
     * 安全防护：
     *   - IP 限流：每分钟 5 次，每小时 5 次（内网除外）
     *   - 密码复杂度：至少 8 位，含大小写字母、数字、特殊字符
     *   - 邮箱验证：可选的邮箱验证码验证
     *   - 用户名唯一性：防止重复注册
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void doRegister(const drogon::HttpRequestPtr &req,
                    std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        // 检查系统是否开启注册功能
        if (!SysConfigService::instance().isRegisterEnabled()) {
            RESP_ERR(cb, "当前系统没有开启注册功能！");
            return;
        }
        // 严格 IP 限频，防止脚本批量注册：每分钟 5 次 + 每小时 5 次（白名单内网放行）
        std::string regIp = IpUtils::getIpAddr(req);
        if (!IpUtils::isIntranetIp(regIp)) {
            if (!RateLimiter::instance().allowKey("register:ip:1m:" + regIp, 5,   60)) {
                RESP_ERR(cb, "注册过于频繁，请稍后再试"); return;
            }
            if (!RateLimiter::instance().allowKey("register:ip:1h:" + regIp, 5, 3600)) {
                LOG_WARN << "[Security] register hourly limit ip=" << regIp;
                RESP_ERR(cb, "今日注册次数已达上限，请明日再试"); return;
            }
        }
        auto body = req->getJsonObject();
        if (!body) { RESP_ERR(cb, "请求体格式错误"); return; }

        std::string username  = (*body).get("username",  "").asString();
        std::string password  = (*body).get("password",  "").asString();
        std::string code      = (*body).get("code",      "").asString();
        std::string uuid      = (*body).get("uuid",      "").asString();
        std::string email     = (*body).get("email",     "").asString();
        std::string emailCode = (*body).get("emailCode", "").asString();

        // 1. 验证码java 顺序：先验证码，再内容校验）
        if (SysConfigService::instance().isCaptchaEnabled()) {
            auto cacheKey = Constants::CAPTCHA_CODE_KEY + uuid;
            auto cached = MemCache::instance().getString(cacheKey);
            MemCache::instance().remove(cacheKey);
            if (!cached || *cached != code) {
                RESP_ERR(cb, TR(req, "验证码错误")); return;
            }
        }

        // 2. 内容校验
        if (username.empty()) { RESP_ERR(cb, "用户名不能为空"); return; }
        if (password.empty()) { RESP_ERR(cb, "用户密码不能为空"); return; }
        if (username.size() < 2 || username.size() > 20)
            { RESP_ERR(cb, "账户长度必须在2到20个字符之间"); return; }
        {
            auto err = checkPasswordComplexity(password);
            if (!err.empty()) { RESP_ERR(cb, err); return; }
        }

        // 2a. email 选填：仅在非空时做格式和唯一性校验（旧前端不传 email 时直接跳过）
        if (!email.empty()) {
            auto at = email.find('@'), dot = email.rfind('.');
            if (at == std::string::npos || dot == std::string::npos || dot < at)
                { RESP_ERR(cb, "邮箱格式不正确"); return; }
            auto eExist = DatabaseService::instance().queryParams(
                "SELECT user_id FROM sys_user WHERE email=$1 AND del_flag='0' LIMIT 1", {email});
            if (eExist.ok() && eExist.rows() > 0)
                { RESP_ERR(cb, "该邮箱已被注册"); return; }
        }

        // 2b. 邮箱验证码（sys_config sys.account.emailVerify=true 时启用）
        {
            auto emailVerify = DatabaseService::instance().queryParams(
                "SELECT config_value FROM sys_config WHERE config_key='sys.account.emailVerify' LIMIT 1", {});
            bool requireEmail = emailVerify.ok() && emailVerify.rows() > 0
                && emailVerify.str(0,0) == "true";
            if (requireEmail) {
                if (email.empty()) { RESP_ERR(cb, "请填写邮箱地址"); return; }
                if (emailCode.empty()) { RESP_ERR(cb, "请输入邮箱验证码"); return; }
                auto cached = MemCache::instance().getString("regcode:" + email);
                if (!cached || *cached != emailCode) {
                    RESP_ERR(cb, "邮箱验证码错误或已过期"); return;
                }
                MemCache::instance().remove("regcode:" + email);
            }
        }

        // 3. 用户名唯一性（对应 java CheckUserNameUniqueAsync）
        auto& db = DatabaseService::instance();
        auto exist = db.queryParams(
            "SELECT user_id FROM sys_user WHERE user_name=$1 AND del_flag!='2' LIMIT 1", {username});
        if (exist.ok() && exist.rows() > 0)
            { RESP_ERR(cb, "保存用户'" + username + "'失败，注册账号已存在"); return; }

        // 4. 注册（对应 java RegisterUserAsync）
        std::string encPwd = SecurityUtils::encryptPassword(password);
        auto ins = db.queryParams(
            "INSERT INTO sys_user(user_name,nick_name,password,email,status,del_flag,create_time) "
            "VALUES($1,$1,$2,$3,'0','0',NOW()) RETURNING user_id",
            {username, encPwd, email});
        if (!ins.ok() || ins.rows() == 0) { RESP_ERR(cb, "注册失败，请联系系统管理人员"); return; }

        // 5. 绑定默认角色（如果管理员在系统参数中配置了 sys.account.initRoleId）
        long initRoleId = SysConfigService::instance().getInitRoleId();
        if (initRoleId > 0) {
            std::string newUserId = ins.str(0, 0);
            db.execParams(
                "INSERT INTO sys_user_role(user_id,role_id) VALUES($1,$2) ON CONFLICT DO NOTHING",
                {newUserId, std::to_string(initRoleId)});
        }

        // 6. 注册成功写登录日志（对应java SysLogininforService.AddAsync）
        std::string ip = IpUtils::getIpAddr(req);
        db.execParams(
            "INSERT INTO sys_logininfor(user_name,ipaddr,login_location,browser,os,status,msg,login_time) "
            "VALUES($1,$2,'','','','0','注册成功',NOW())",
            {username, ip});
        RESP_MSG(cb, "操作成功");
    }

    /**
     * @brief 健康检查
     * 
     * GET /health - 检查系统健康状态（数据库、缓存、会话）
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功",
     *     "status": "ok",
     *     "db": {
     *       "ok": true,
     *       "latency": 5,
     *       "backend": "PostgreSQL",
     *       "sqliteFallback": false
     *     },
     *     "cache": {
     *       "ok": true,
     *       "latency": 2,
     *       "backend": "Redis"
     *     },
     *     "sessions": {
     *       "online": 42
     *     },
     *     "time": "2026-06-10 12:00:00"
     *   }
     * 
     * 健康检查项：
     *   - 数据库连接：执行 SELECT 1 查询
     *   - 缓存连接：写入随机 key，立即读取，再删除
     *   - 会话统计：在线用户数
     *   - 系统时间：当前服务器时间
     * 
     * HTTP 状态码：
     *   - 200 OK：系统正常或降级（SQLite 模式）
     *   - 503 Service Unavailable：数据库不可用且未降级 SQLite
     * 
     * 用途：
     *   - Kubernetes liveness/readiness 探针
     *   - 监控系统健康状态
     *   - 检测数据库和缓存连接
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void health(const drogon::HttpRequestPtr&,
                std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        auto& db = DatabaseService::instance();

        // DB 探测（带耗时）
        auto t0 = std::chrono::steady_clock::now();
        bool dbOk = db.query("SELECT 1").ok();
        long dbMs = (long)std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();

        // 缓存探测（写入随机 key，立即读取，再删除）
        std::string probeKey = "_health_" + drogon::utils::getUuid();
        std::string probeVal = std::to_string(std::time(nullptr));
        auto t1 = std::chrono::steady_clock::now();
        MemCache::instance().setString(probeKey, probeVal, 10);
        auto got = MemCache::instance().getString(probeKey);
        bool cacheOk = got && *got == probeVal;
        if (got) MemCache::instance().remove(probeKey);
        long cacheMs = (long)std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t1).count();

        bool overall = dbOk && cacheOk;
        auto result = AjaxResult::successMap();
        result["status"]   = overall ? "ok" : "degraded";

        Json::Value dbInfo;
        dbInfo["ok"]      = dbOk;
        dbInfo["latency"] = (Json::Int64)dbMs;
        dbInfo["backend"] = db.backendInfo();
        dbInfo["sqliteFallback"] = db.isUsingSqlite();
        result["db"] = dbInfo;

        Json::Value cacheInfo;
        cacheInfo["ok"]      = cacheOk;
        cacheInfo["latency"] = (Json::Int64)cacheMs;
        cacheInfo["backend"] = MemCache::backendInfo();
        result["cache"] = cacheInfo;

        Json::Value sessions;
        sessions["online"] = (Json::Int64)TokenCache::instance().size();
        result["sessions"] = sessions;

        auto now = std::chrono::system_clock::now();
        auto t   = std::chrono::system_clock::to_time_t(now);
        char buf[32]; std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", std::localtime(&t));
        result["time"] = buf;

        auto resp = drogon::HttpResponse::newHttpJsonResponse(result);
        // DB 不可用且未降级 SQLite → 503；其它情况一律 200，让 K8s 不重启容器
        resp->setStatusCode(overall ? drogon::k200OK : drogon::k503ServiceUnavailable);
        cb(resp);
    }

    /**
     * @brief 获取版本信息
     * 
     * GET /version - 返回应用版本和构建时间
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功",
     *     "name": "RuoYi-Cpp",
     *     "version": "1.0.0",
     *     "buildTime": "Jun 10 2026 12:00:00"
     *   }
     * 
     * 版本信息来源：
     *   - name：从 config.json 的 ruoyi.name 读取，默认 "RuoYi-Cpp"
     *   - version：从 config.json 的 ruoyi.version 读取，默认 "unknown"
     *   - buildTime：编译时间（__DATE__ 和 __TIME__ 宏）
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void version(const drogon::HttpRequestPtr&,
                 std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        // 获取应用配置
        auto& cfg = drogon::app().getCustomConfig();
        
        // 构建响应
        auto result = AjaxResult::successMap();
        
        // 从配置中读取应用名称和版本
        if (cfg.isMember("ruoyi")) {
            result["name"]    = cfg["ruoyi"].get("name",    "RuoYi-Cpp").asString();
            result["version"] = cfg["ruoyi"].get("version", "unknown").asString();
        } else {
            // 配置不存在时使用默认值
            result["name"]    = "RuoYi-Cpp";
            result["version"] = "unknown";
        }
        
        // 添加编译时间
        result["buildTime"] = __DATE__ " " __TIME__;
        
        // 返回版本信息
        RESP_JSON(cb, result);
    }

    // POST /sendRegCode — 发送注册邮箱验证码（6位，5min TTL）
    void sendRegCode(const drogon::HttpRequestPtr& req,
                     std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        // 限流：同 IP 每小时最多 5 次发送验证码（避免邮件炸弹）
        std::string regIp = IpUtils::getIpAddr(req);
        if (!RateLimiter::instance().allowKey("regcode:ip:" + regIp, 5, 3600)) {
            RESP_ERR(cb, "发送验证码过于频繁，请稍后再试"); return;
        }
        auto body = req->getJsonObject();
        if (!body) { RESP_ERR(cb, "请求体格式错误"); return; }
        std::string email = (*body).get("email", "").asString();
        if (email.empty() || email.find('@') == std::string::npos) {
            RESP_ERR(cb, "邮箱格式不正确"); return;
        }
        // 60s 内不重复发送
        auto limitKey = "regcode_limit:" + email;
        if (MemCache::instance().getString(limitKey)) {
            RESP_ERR(cb, "发送过于频繁，请60秒后重试"); return;
        }
        // 生成 6 位数字验证码
        std::random_device rd; std::mt19937 gen(rd());
        std::uniform_int_distribution<> dis(100000, 999999);
        std::string code = std::to_string(dis(gen));
        MemCache::instance().setString("regcode:" + email, code, 300);  // 5min
        MemCache::instance().setString(limitKey, "1", 60);              // 60s 防重发
        SysEmailConfigCtrl::reloadSmtp();
        bool sent = SmtpUtils::instance().send(email, "注册验证码",
            "您的验证码是" + code + "，有效期为5分钟，请勿泄露给他人！");
        if (!sent)
            LOG_INFO << "[RegCode] email=" << email << " code=" << code
                     << " ip=" << IpUtils::getIpAddr(req) << " (SMTP 未配置，验证码已记录到日志)";
        RESP_MSG(cb, sent ? "验证码发送成功，请注意查收邮件" : "验证码发送失败，请稍后重试");
    }

    // GET /challenge — 生成一次性挑战令牌（60s TTL），浏览器动能接口用此替代 Secret
    void challenge(const drogon::HttpRequestPtr&,
                   std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        auto token = drogon::utils::getUuid();
        MemCache::instance().setString("challenge:" + token, "1", 60);
        auto result = AjaxResult::successMap();
        result["token"] = token;
        RESP_JSON(cb, result);
    }

    // POST /forgotPassword — 通过邮箱发送6位重置验证码（15min TTL，60s 防重发）
    void forgotPassword(const drogon::HttpRequestPtr& req,
                        std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        if (!SysConfigService::instance().isForgotPwdEnabled()) {
            RESP_ERR(cb, "当前系统未开启忘记密码功能！");
            return;
        }
        // 限流：同 IP 每小时最多 5 次重置密码请求
        std::string forgotIp = IpUtils::getIpAddr(req);
        if (!RateLimiter::instance().allowKey("forgot:ip:" + forgotIp, 5, 3600)) {
            RESP_ERR(cb, "请求过于频繁，请稍后再试"); return;
        }
        auto body = req->getJsonObject();
        if (!body) { RESP_ERR(cb, "请求体格式错误"); return; }
        std::string email = (*body).get("email", "").asString();
        if (email.empty()) { RESP_ERR(cb, "请输入邮箱地址"); return; }

        // 60s 防重发
        auto limitKey = "reset_limit:" + email;
        if (MemCache::instance().getString(limitKey)) {
            RESP_ERR(cb, "发送过于频繁，请60秒后重试"); return;
        }

        auto& db = DatabaseService::instance();
        auto res = db.queryParams(
            "SELECT user_name FROM sys_user WHERE email=$1 AND del_flag='0' LIMIT 1", {email});
        // 不泄露邮箱是否存在，统一回复相同消息
        if (res.ok() && res.rows() > 0) {
            std::string code;
            for (int i = 0; i < 6; ++i)
                code += std::to_string(std::rand() % 10);
            MemCache::instance().setString("reset_code:" + email, code, 900); // 15min
            MemCache::instance().setString(limitKey, "1", 60);
            SysEmailConfigCtrl::reloadSmtp();
            bool sent = SmtpUtils::instance().send(email, "忘记密码",
                "您的验证码是" + code + "，有效期为15分钟，请勿泄露给他人！");
            if (!sent)
                LOG_INFO << "[ForgotPwd] email=" << email << " code=" << code
                         << " ip=" << IpUtils::getIpAddr(req) << " (SMTP 未配置，已记录日志)";
        }
        RESP_MSG(cb, "验证码发送成功，请注意查收邮件");
    }

    // POST /resetPassword — 邮箱 + 验证码 + 新密码 三要素重置
    void resetPassword(const drogon::HttpRequestPtr& req,
                       std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        if (!SysConfigService::instance().isForgotPwdEnabled()) {
            RESP_ERR(cb, "当前系统未开启忘记密码功能！");
            return;
        }
        auto body = req->getJsonObject();
        if (!body) { RESP_ERR(cb, "请求体格式错误"); return; }
        std::string email  = (*body).get("email",       "").asString();
        std::string code   = (*body).get("code",        "").asString();
        std::string newPwd = (*body).get("newPassword", "").asString();
        if (email.empty()) { RESP_ERR(cb, "请输入邮箱地址"); return; }
        if (code.empty())  { RESP_ERR(cb, "请输入验证码"); return; }

        auto cacheKey = "reset_code:" + email;
        auto cached   = MemCache::instance().getString(cacheKey);
        if (!cached || *cached != code) { RESP_ERR(cb, "验证码错误或已过期"); return; }

        auto err = checkPasswordComplexity(newPwd);
        if (!err.empty()) { RESP_ERR(cb, err); return; }

        auto& db = DatabaseService::instance();
        auto res = db.queryParams(
            "SELECT user_name FROM sys_user WHERE email=$1 AND del_flag='0' LIMIT 1", {email});
        if (!res.ok() || res.rows() == 0) { RESP_ERR(cb, "邮箱未注册"); return; }
        std::string username = res.str(0, 0);

        std::string encPwd = SecurityUtils::encryptPassword(newPwd);
        db.execParams("UPDATE sys_user SET password=$1,update_time=NOW() WHERE user_name=$2",
                      {encPwd, username});
        MemCache::instance().remove(cacheKey);
        MemCache::instance().remove("reset_limit:" + email);
        LOG_INFO << "[ResetPwd] 密码已重置 user=" << username
                 << " ip=" << IpUtils::getIpAddr(req);
        RESP_MSG(cb, "密码重置成功");
    }

    /**
     * @brief 获取验证码
     * 
     * GET /captchaImage - 生成验证码图片（GIF 格式）
     * 
     * 验证码模式（由 sys_config.sys.account.captchaType 控制）：
     *   - "math" - 数字四则运算（默认）
     *     例：3+5=?
     *   - "char"/"letter" - 4 位大写字母（排除易混淆字符 I/L/O/Q/V）
     *     例：ABCD
     *   - "digit"/"number" - 4 位纯数字（首位不为 0）
     *     例：1234
     *   - "mixed" - 随机选择上述模式（每次随机）
     *   - 其他值或缺省 - 使用默认的数学运算模式
     * 
     * 响应格式：
     *   {
     *     "code": 200,
     *     "msg": "操作成功",
     *     "uuid": "uuid-xxx",
     *     "img": "base64-encoded-gif",
     *     "captchaEnabled": true,
     *     "registerEnabled": true,
     *     "forgotPwdEnabled": true
     *   }
     * 
     * 验证码特性：
     *   - 格式：GIF 图片，160x60 像素
     *   - 有效期：2 分钟
     *   - 干扰线：3 条随机干扰线
     *   - 噪点：30 个随机噪点
     *   - 字符抖动：±3 像素随机抖动
     *   - 彩色：随机颜色字符和干扰线
     * 
     * 安全防护：
     *   - IP 限流：每分钟最多 30 次获取验证码
     *   - 防止验证码洪水：限制同 IP 的验证码获取频率
     * 
     * @param req HTTP 请求对象
     * @param cb 响应回调函数
     */
    void captcha(const drogon::HttpRequestPtr &req,
                 std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        // 限流：同 IP 验证码获取不超过 30/分钟，防止验证码洪水
        std::string captchaIp = IpUtils::getIpAddr(req);
        if (!RateLimiter::instance().allowKey("captcha:ip:" + captchaIp, 30, 60)) {
            RESP_ERR(cb, "验证码获取过于频繁，请稍后再试");
            return;
        }
        auto uuid = drogon::utils::getUuid();
        std::string ctype = SysConfigService::instance().selectConfigByKey("sys.account.captchaType");
        if (ctype.empty()) ctype = "math";
        // 0:math 1:letter 2:digit
        int mode;
        if      (ctype == "char"  || ctype == "letter") mode = 1;
        else if (ctype == "digit" || ctype == "number") mode = 2;
        else if (ctype == "mixed")                      mode = randInt(0, 2);
        else                                            mode = 0; // math 默认

        std::string answer;
        std::vector<RenderCmd> cmds;
        switch (mode) {
            case 1:  makeLetterCaptcha(cmds, answer); break;
            case 2:  makeDigitCaptcha(cmds, answer);  break;
            default: makeMathCaptcha(cmds, answer);   break;
        }

        MemCache::instance().setString(Constants::CAPTCHA_CODE_KEY + uuid, answer, 120);

        std::string gifData = generateCaptchaGif(cmds);
        std::string base64Img = drogon::utils::base64Encode(
            (const unsigned char*)gifData.data(), gifData.size());

        Json::Value result = AjaxResult::successMap();
        result["uuid"]            = uuid;
        result["img"]             = base64Img;
        result["captchaEnabled"]    = SysConfigService::instance().isCaptchaEnabled();
        result["registerEnabled"]   = SysConfigService::instance().isRegisterEnabled();
        result["forgotPwdEnabled"]  = SysConfigService::instance().isForgotPwdEnabled();
        // 行为验证码（滑块/旋转）：开启后前端应改用 /captcha/get + /captcha/check
        CaptchaClient::instance().syncFromDb();
        auto bcfg = CaptchaClient::instance().config();
        result["behavioralEnabled"] = bcfg.enabled;
        if (bcfg.enabled) {
            result["behavioralType"] = bcfg.type;
            result["behavioralInvisible"] =
                SysConfigService::instance().selectConfigByKey("sys.captcha.behavioral.invisible") == "true";
        }
        RESP_JSON(cb, result);
    }

private:
    // ===================== 随机数工具 =====================
    static std::mt19937& rng() {
        static std::mt19937 gen(std::random_device{}());
        return gen;
    }
    static int randInt(int lo, int hi) {
        std::uniform_int_distribution<int> dist(lo, hi);
        return dist(rng());
    }

    // ===================== 渲染命令定义 =====================
    struct RenderCmd {
        enum Type { ASCII, CN_DIGIT } type;
        char ch;      // ASCII 字符
        int  digit;   // 中文数字字符编号 1-9
    };
    static RenderCmd asciiCmd(char c)  { return {RenderCmd::ASCII,    c, 0}; }
    static RenderCmd cnCmd(int d)      { return {RenderCmd::CN_DIGIT, 0, d}; }

    // ===================== 验证码模式1：数字运算 =====================
    static void makeMathCaptcha(std::vector<RenderCmd>& cmds, std::string& answer) {
        int a = randInt(1, 10), b = randInt(1, 10);
        int op = randInt(0, 3);   // 0:+ 1:- 2:x 3:÷
        std::string expr;
        switch (op) {
            case 0: expr = std::to_string(a) + "+" + std::to_string(b) + "=?";
                    answer = std::to_string(a + b); break;
            case 1: if (a < b) std::swap(a, b);
                    expr = std::to_string(a) + "-" + std::to_string(b) + "=?";
                    answer = std::to_string(a - b); break;
            case 2: a = randInt(1,9); b = randInt(1,9);
                    expr = std::to_string(a) + "x" + std::to_string(b) + "=?";
                    answer = std::to_string(a * b); break;
            default: b = randInt(2,9); a = b * randInt(1,9);   // 保证整除
                    expr = std::to_string(a) + "/" + std::to_string(b) + "=?";
                    answer = std::to_string(a / b); break;
        }
        for (char c : expr) cmds.push_back(asciiCmd(c));
    }

    // ===================== 验证码模式2：字母 =====================
    static void makeLetterCaptcha(std::vector<RenderCmd>& cmds, std::string& answer) {
        static const char pool[] = "ABCDEFGHJKMNPRSTUWXYZ"; // 排除易混淆字符 I/L/O/Q/V
        answer.clear();
        for (int i = 0; i < 4; i++) {
            char c = pool[randInt(0, (int)sizeof(pool) - 2)];
            cmds.push_back(asciiCmd(c));
            answer += (char)std::tolower(c);
        }
    }

    // ===================== 验证码模式：纯数字（4 位） =====================
    // 首位排除 0，避免前导零造成 "0731" 与 "731" 输入歧义
    static void makeDigitCaptcha(std::vector<RenderCmd>& cmds, std::string& answer) {
        answer.clear();
        for (int i = 0; i < 4; i++) {
            int d = (i == 0) ? randInt(1, 9) : randInt(0, 9);
            char c = (char)('0' + d);
            cmds.push_back(asciiCmd(c));
            answer += c;
        }
    }

    // ===================== 验证码模式3：中文数字算式 =====================
    static void makeChineseCaptcha(std::vector<RenderCmd>& cmds, std::string& answer) {
        int a = randInt(1, 9), b = randInt(1, 9);
        int op = randInt(0, 1); // 0:加法 1:减法
        if (op == 1 && a < b) std::swap(a, b);
        cmds.push_back(cnCmd(a));
        cmds.push_back(asciiCmd(op == 0 ? '+' : '-'));
        cmds.push_back(cnCmd(b));
        cmds.push_back(asciiCmd('='));
        cmds.push_back(asciiCmd('?'));
        answer = std::to_string(op == 0 ? a + b : a - b);
    }

    // ===================== 5x7 ASCII 点阵 =====================
    static const std::vector<uint8_t>& getGlyph(char c) {
        static const std::unordered_map<char, std::vector<uint8_t>> font = {
            {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
            {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
            {'2', {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}},
            {'3', {0x0E,0x11,0x01,0x06,0x01,0x11,0x0E}},
            {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
            {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
            {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
            {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
            {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
            {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
            {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
            {'+', {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
            {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
            {'x', {0x00,0x11,0x0A,0x04,0x0A,0x11,0x00}},
            {'=', {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}},
            {'?', {0x0E,0x11,0x01,0x06,0x04,0x00,0x04}},
            {'A', {0x04,0x0A,0x11,0x1F,0x11,0x11,0x11}},
            {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
            {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
            {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
            {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
            {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
            {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
            {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
            {'J', {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
            {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
            {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
            {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
            {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
            {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
            {'S', {0x0E,0x11,0x10,0x0E,0x01,0x11,0x0E}},
            {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
            {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
            {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
            {'X', {0x11,0x0A,0x04,0x04,0x0A,0x11,0x11}},
            {'Y', {0x11,0x0A,0x04,0x04,0x04,0x04,0x04}},
            {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
        };
        static const std::vector<uint8_t> blank = {0,0,0,0,0,0,0};
        auto it = font.find(c);
        return it != font.end() ? it->second : blank;
    }

    // ===================== 中文数字笔画定义（12x12 简化字形）=====================
    struct Stroke { int x0, y0, x1, y1; };
    using StrokeVec = std::vector<Stroke>;

    static const StrokeVec& getCnStrokes(int d) {
        // 简化笔画，仅用于验证码可辨识显示
        static const std::vector<StrokeVec> defs = {
            {},                                                        // 0 (unused)
            {{1,5, 10,5}},                                             // 一
            {{2,3, 9,3}, {1,8, 10,8}},                                 // 二
            {{2,1, 9,1}, {3,5, 8,5}, {1,10, 10,10}},                   // 三
            {{1,0,10,0},{1,0,1,10},{10,0,10,10},{1,10,10,10},           // 四
             {4,0,4,7},{7,0,7,7},{4,7,7,7}},
            {{1,0,10,0},{5,0,5,5},{2,5,9,5},{2,5,1,10},{1,10,10,10}},  // 五
            {{5,0,6,1},{1,3,10,3},{4,4,1,10},{7,4,10,10}},             // 六
            {{1,4,10,4},{6,0,6,10},{6,10,10,10}},                      // 七
            {{5,1,1,10},{6,1,10,10}},                                  // 八
            {{2,2,10,2},{4,2,4,6},{4,6,1,10},{4,6,10,9}},              // 九
        };
        if (d >= 1 && d <= 9) return defs[(size_t)d];
        static const StrokeVec empty;
        return empty;
    }

    // ===================== GIF 生成 =====================
    static std::string generateCaptchaGif(const std::vector<RenderCmd>& cmds) {
        const int W = 160, H = 60;
        struct Color { uint8_t r, g, b; };
        std::vector<Color> palette(256);
        palette[0] = {240, 240, 240};
        palette[1] = {0, 0, 0};
        for (int i = 2; i < 8; ++i)
            palette[i] = {(uint8_t)randInt(40,220), (uint8_t)randInt(40,220), (uint8_t)randInt(40,220)};
        for (int i = 8; i < 16; ++i)
            palette[i] = {(uint8_t)randInt(20,140), (uint8_t)randInt(20,140), (uint8_t)randInt(20,140)};
        for (int i = 16; i < 256; ++i)
            palette[i] = {240, 240, 240};

        std::vector<uint8_t> pixels(W * H, 0);

        // Bresenham 画线
        auto drawLine = [&](int x0, int y0, int x1, int y1, uint8_t color) {
            int dx = abs(x1-x0), dy = abs(y1-y0);
            int sx = x0<x1?1:-1, sy = y0<y1?1:-1;
            int err = dx-dy;
            while (true) {
                if (x0>=0 && x0<W && y0>=0 && y0<H) pixels[y0*W+x0] = color;
                if (x0==x1 && y0==y1) break;
                int e2 = 2*err;
                if (e2 > -dy) { err -= dy; x0 += sx; }
                if (e2 < dx)  { err += dx; y0 += sy; }
            }
        };

        // 干扰线
        for (int i = 0; i < 3; ++i) {
            int x0 = randInt(0,W-1), y0 = randInt(0,H-1);
            int x1 = std::min(W-1, std::max(0, x0+randInt(-30,30)));
            int y1 = std::min(H-1, std::max(0, y0+randInt(-15,15)));
            drawLine(x0, y0, x1, y1, 2+(i%6));
        }
        // 噪点
        for (int i = 0; i < 30; ++i) {
            int px = randInt(0,W-1), py = randInt(0,H-1);
            pixels[py*W+px] = 2 + randInt(0,5);
        }

        // 居中布局字符
        const int asciiCharW = 17; // 5*3+2
        const int cnCharW    = 26; // 12*2+2
        int totalW = 0;
        for (auto& cmd : cmds)
            totalW += (cmd.type == RenderCmd::ASCII ? asciiCharW : cnCharW);
        int curX = (W - totalW) / 2;

        // 绘制字符
        for (size_t ci = 0; ci < cmds.size(); ++ci) {
            uint8_t color = 8 + (ci % 8);
            int jitter = randInt(-3, 3);

            if (cmds[ci].type == RenderCmd::ASCII) {
                // 5x7 ASCII 字形，放大 3 倍
                int scale = 3;
                auto& glyph = getGlyph(cmds[ci].ch);
                int oy = (H - 7*scale) / 2 + jitter;
                for (int row = 0; row < 7; ++row)
                    for (int col = 0; col < 5; ++col)
                        if (glyph[row] & (0x10 >> col))
                            for (int sy = 0; sy < scale; ++sy)
                                for (int sx = 0; sx < scale; ++sx) {
                                    int px = curX + col*scale + sx;
                                    int py = oy + row*scale + sy;
                                    if (px>=0 && px<W && py>=0 && py<H)
                                        pixels[py*W+px] = color;
                                }
                curX += asciiCharW;
            } else {
                // 中文数字按笔画绘制，缩放 scale=2
                int scale = 2;
                auto& strokes = getCnStrokes(cmds[ci].digit);
                int oy = (H - 12*scale) / 2 + jitter;
                for (auto& s : strokes) {
                    for (int t = 0; t < scale; ++t) {
                        drawLine(curX+s.x0*scale, oy+s.y0*scale+t,
                                 curX+s.x1*scale, oy+s.y1*scale+t, color);
                        drawLine(curX+s.x0*scale+t, oy+s.y0*scale,
                                 curX+s.x1*scale+t, oy+s.y1*scale, color);
                    }
                }
                curX += cnCharW;
            }
        }

        // ========== GIF89a 编码 ==========
        std::string gif;
        auto w8  = [&](uint8_t  v) { gif += (char)v; };
        auto w16 = [&](uint16_t v) { gif += (char)(v&0xFF); gif += (char)((v>>8)&0xFF); };

        gif += "GIF89a";
        w16(W); w16(H);
        w8(0xF7); w8(0); w8(0);
        for (int i = 0; i < 256; ++i) { w8(palette[i].r); w8(palette[i].g); w8(palette[i].b); }
        w8(0x2C); w16(0); w16(0); w16(W); w16(H); w8(0);

        const int minCodeSize = 8;
        w8((uint8_t)minCodeSize);
        const int clearCode = 1 << minCodeSize; // 256
        const int eoiCode   = clearCode + 1;    // 257

        // --- 最小实现的 LZW 编码 ---
        std::vector<uint8_t> lzwBytes;
        uint32_t bitBuf = 0; int bitCnt = 0; int codeSize = minCodeSize + 1;
        int nextCode = eoiCode + 1, maxCode = 1 << codeSize;

        auto emitCode = [&](int code) {
            bitBuf |= ((uint32_t)code << bitCnt); bitCnt += codeSize;
            while (bitCnt >= 8) { lzwBytes.push_back(bitBuf & 0xFF); bitBuf >>= 8; bitCnt -= 8; }
        };

        // 字典项：key = prefix<<8 | suffix，value = code
        std::unordered_map<uint32_t,int> dict;
        auto resetDict = [&]() {
            dict.clear(); codeSize = minCodeSize + 1;
            nextCode = eoiCode + 1; maxCode = 1 << codeSize;
        };

        resetDict();
        emitCode(clearCode);

        int prefix = pixels[0];
        for (size_t i = 1; i < pixels.size(); ++i) {
            uint32_t key = ((uint32_t)prefix << 8) | pixels[i];
            auto it = dict.find(key);
            if (it != dict.end()) {
                prefix = it->second;
            } else {
                emitCode(prefix);
                if (nextCode < 4096) {
                    dict[key] = nextCode++;
                    if (nextCode > maxCode && codeSize < 12) { ++codeSize; maxCode <<= 1; }
                } else {
                    emitCode(clearCode); resetDict();
                }
                prefix = pixels[i];
            }
        }
        emitCode(prefix);
        emitCode(eoiCode);
        if (bitCnt > 0) lzwBytes.push_back(bitBuf & 0xFF);

        size_t pos = 0;
        while (pos < lzwBytes.size()) {
            size_t chunk = std::min<size_t>(255, lzwBytes.size() - pos);
            w8((uint8_t)chunk);
            for (size_t j = 0; j < chunk; ++j) w8(lzwBytes[pos + j]);
            pos += chunk;
        }
        w8(0);
        w8(0x3B);
        return gif;
    }
};
