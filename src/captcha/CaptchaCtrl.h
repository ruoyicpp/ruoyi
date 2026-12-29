/**
 * @file CaptchaCtrl.h
 * @brief 行为验证码控制器 — /captcha/get + /captcha/check（anji-plus 惯例）
 *
 * 功能概述：
 *   - POST /captcha/get   获取验证码（slide/rotate，由 config.type 决定）
 *   - POST /captcha/check 校验验证码（一次性，通过即销毁 key）
 *   - 仅 captcha.behavioral.enabled=true 时生效，否则返回 501
 *   - 与旧 /captchaImage（GIF 字符验证码）并存，前端按 captchaType 切换
 *
 * 请求/响应格式（兼容 anji-plus AJ-Captcha 前端组件）：
 *   POST /captcha/get
 *     → { code:200, data:{ captchaType, key, masterImage, tileImage|thumbImage,
 *                          tileX, tileY, tileWidth, tileHeight,
 *                          masterWidth, masterHeight } }
 *   POST /captcha/check  { key, x, y, track } 或 { key, angle, track } 或 { key, track }(点选)
 *     track = [[x,y,t],...] 拖动轨迹/点击序列，必填（人机校验）
 *     → { code:200, data:{ result:true|false, ticket } }
 *   POST /captcha/silent { dur, mm, turns, kd, tch, wd }  无感评分
 *     → { code:200, data:{ pass:true, ticket } | { pass:false } }
 *     仅 sys.captcha.behavioral.invisible=true 时可能放行；同 IP 10 分钟最多 5 次
 *
 * 类型（sys.captcha.behavioral.type）：slide / rotate / click（文字点选）/ random
 *
 * 安全：
 *   - 限流：同 IP 获取验证码 ≤30 次/分钟（复用 RateLimiter::allowKey）
 *   - 答案存 captcha-server 内存，一次性校验，天然防重放
 *   - 校验接口不返回正确答案，只回 true/false
 */

#pragma once
#include <drogon/drogon.h>
#include <drogon/HttpController.h>
#include <json/json.h>
#include "../common/AjaxResult.h"
#include "../common/RateLimiter.h"
#include "../common/IpUtils.h"
#include "../common/TokenCache.h"   // MemCache 定义在此
#include "CaptchaClient.h"
#include "NativeCaptcha.h"   // 本地原生行为验证码（gRPC 不可用时回退）

class CaptchaCtrl : public drogon::HttpController<CaptchaCtrl> {
public:
    METHOD_LIST_BEGIN
        ADD_METHOD_TO(CaptchaCtrl::get,   "/captcha/get",   drogon::Post);
        ADD_METHOD_TO(CaptchaCtrl::check, "/captcha/check", drogon::Post);
        ADD_METHOD_TO(CaptchaCtrl::silent, "/captcha/silent", drogon::Post);
    METHOD_LIST_END

    /// POST /captcha/get — 生成行为验证码
    void get(const drogon::HttpRequestPtr& req,
             std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        auto& cli = CaptchaClient::instance();
        cli.syncFromDb();   // sys_config 参数设置可改 enabled/type（MemCache 缓存，开销可忽略）
        if (!cli.isEnabled()) {
            auto r = drogon::HttpResponse::newHttpResponse();
            r->setStatusCode(drogon::k501NotImplemented);
            r->setContentTypeCode(drogon::CT_APPLICATION_JSON);
            r->setBody(R"({"code":501,"msg":"behavioral captcha not enabled"})");
            cb(r);
            return;
        }
        // 限流：同 IP 30 次/分钟
        std::string ip = IpUtils::getIpAddr(req);
        if (!::RateLimiter::instance().allowKey("captcha:ip:" + ip, 30, 60)) {
            RESP_ERR(cb, "验证码获取过于频繁，请稍后再试");
            return;
        }

        std::string t = cli.type();
        if (t == "random") {
            static const char* kinds[] = {"slide", "rotate", "click"};
            t = kinds[nativecaptcha::randInt(0, 2)];
        }
        Json::Value data;
        data["captchaType"] = t;

        if (t == "click") {
            auto nc = nativecaptcha::genClick();   // 点选仅本地实现
            data["key"]          = nc.key;
            data["masterImage"]  = nc.masterUri;
            data["hint"]         = nc.hint;
            data["masterWidth"]  = nc.mw;
            data["masterHeight"] = nc.mh;
        } else if (t == "rotate") {
            CaptchaClient::RotateData rd;
            if (cli.getRotate(rd)) {
                data["key"]         = rd.key;
                data["masterImage"] = rd.masterImage;
                data["thumbImage"]  = rd.thumbImage;
            } else {
                // 回退：本地原生旋转验证码（不依赖 captcha-server）
                auto nr = nativecaptcha::genRotate();
                data["key"]         = nr.key;
                data["masterImage"] = nr.masterUri;
                data["thumbImage"]  = nr.thumbUri;
            }
        } else {
            CaptchaClient::SlideData sd;
            if (cli.getSlide(sd)) {
                data["key"]          = sd.key;
                data["masterImage"]  = sd.masterImage;
                data["tileImage"]    = sd.tileImage;
                data["tileX"]        = sd.tileX;
                data["tileY"]        = sd.tileY;
                data["tileWidth"]    = sd.tileWidth;
                data["tileHeight"]   = sd.tileHeight;
                data["masterWidth"]  = sd.masterWidth;
                data["masterHeight"] = sd.masterHeight;
            } else {
                // 回退：本地原生滑块验证码（不依赖 captcha-server）
                auto ns = nativecaptcha::genSlide();
                data["key"]          = ns.key;
                data["masterImage"]  = ns.masterUri;
                data["tileImage"]    = ns.tileUri;
                data["tileX"]        = ns.tileX;
                data["tileY"]        = ns.tileY;
                data["tileWidth"]    = ns.tileW;
                data["tileHeight"]   = ns.tileH;
                data["masterWidth"]  = ns.mw;
                data["masterHeight"] = ns.mh;
            }
        }

        Json::Value r = AjaxResult::successMap();
        r["data"] = data;
        RESP_JSON(cb, r);
    }

    /// POST /captcha/check — 校验行为验证码（一次性）
    void check(const drogon::HttpRequestPtr& req,
               std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        auto& cli = CaptchaClient::instance();
        cli.syncFromDb();
        if (!cli.isEnabled()) {
            auto r = drogon::HttpResponse::newHttpResponse();
            r->setStatusCode(drogon::k501NotImplemented);
            r->setContentTypeCode(drogon::CT_APPLICATION_JSON);
            r->setBody(R"({"code":501,"msg":"behavioral captcha not enabled"})");
            cb(r);
            return;
        }
        auto body = req->getJsonObject();
        if (!body || !body->isMember("key")) {
            RESP_ERR(cb, "missing key");
            return;
        }
        std::string ip = IpUtils::getIpAddr(req);
        if (!::RateLimiter::instance().allowKey("captcha:chk:" + ip, 30, 60)) {
            RESP_ERR(cb, "验证过于频繁，请稍后再试");
            return;
        }
        std::string key = (*body)["key"].asString();
        const Json::Value track = body->get("track", Json::Value());
        bool ok = false;

        // 安全取 int：前端传字符串/对象时 asInt() 会抛 LogicError → 500
        auto getInt = [](const Json::Value& b, const char* k) -> int {
            const auto& v = b[k];
            if (v.isInt())    return v.asInt();
            if (v.isDouble()) return (int)v.asDouble();
            return 0;
        };

        // nc: 前缀 key = 本地原生验证码，走 MemCache 校验（内含轨迹校验）；其余走 gRPC
        if (key.rfind("nc:s:", 0) == 0) {
            ok = nativecaptcha::verifySlide(key.substr(5), getInt(*body, "x"), track);
        } else if (key.rfind("nc:r:", 0) == 0) {
            ok = nativecaptcha::verifyRotate(key.substr(5), getInt(*body, "angle"), track);
        } else if (key.rfind("nc:c:", 0) == 0) {
            ok = nativecaptcha::verifyClick(key.substr(5), track);
        } else if (body->isMember("angle")) {
            ok = nativecaptcha::humanTrack(track, 0, false)
                 && cli.verifyRotate(key, getInt(*body, "angle"));
        } else {
            int x = getInt(*body, "x");
            ok = nativecaptcha::humanTrack(track, x, true)
                 && cli.verifySlide(key, x, getInt(*body, "y"));
        }

        Json::Value r = AjaxResult::successMap();
        r["data"]["result"] = ok;
        if (ok) r["data"]["ticket"] = issueTicket();
        RESP_JSON(cb, r);
    }

    /// POST /captcha/silent — 无感验证：行为评分达标直接发票据，否则前端弹出挑战
    void silent(const drogon::HttpRequestPtr& req,
                std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        auto& cli = CaptchaClient::instance();
        cli.syncFromDb();
        Json::Value r = AjaxResult::successMap();
        r["data"]["pass"] = false;
        auto& sc = SysConfigService::instance();
        if (!cli.isEnabled() || sc.selectConfigByKey("sys.captcha.behavioral.invisible") != "true") {
            RESP_JSON(cb, r);
            return;
        }
        // 同 IP 10 分钟最多 5 次免挑战机会，超出一律走挑战（防伪造统计刷票据）
        std::string ip = IpUtils::getIpAddr(req);
        if (!::RateLimiter::instance().allowKey("captcha:silent:" + ip, 5, 600)) {
            RESP_JSON(cb, r);
            return;
        }
        auto body = req->getJsonObject();
        if (!body) { RESP_JSON(cb, r); return; }

        int threshold = 70;
        std::string ts = sc.selectConfigByKey("sys.captcha.behavioral.invisible_score");
        if (!ts.empty()) { try { threshold = std::clamp(std::stoi(ts), 0, 100); } catch (...) {} }

        int score = nativecaptcha::silentScore(*body);
        if (score >= threshold) {
            r["data"]["pass"]   = true;
            r["data"]["ticket"] = issueTicket();
        } else {
            LOG_DEBUG << "[Captcha] silent score=" << score << " < " << threshold << " ip=" << ip;
        }
        RESP_JSON(cb, r);   // 不回传分数，避免被用来调参绕过
    }

private:
    /// 一次性登录票据（2 分钟），前端以 code=ticket,uuid=bhc 提交登录
    static std::string issueTicket() {
        std::string ticket = drogon::utils::getUuid();
        MemCache::instance().setString("bhc:" + ticket, "1", 120);
        return ticket;
    }
};
