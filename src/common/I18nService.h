/**
 * @file I18nService.h
 * @brief 后端国际化服务 — 消息包 + 语言检测 + 翻译
 *
 * 功能概述：
 *   - 语言检测：优先 `lang` 查询参数，其次 `Accept-Language` 头，最后默认语言
 *   - 消息翻译：中文原文 → 英文（未命中返回原文，保证向后兼容）
 *   - 消息包导出：供前端拉取完整翻译表
 *   - 默认语言：config.json `i18n.default_lang`（默认 zh-CN）
 *
 * 使用示例：
 *   // 在控制器中翻译消息
 *   RESP_MSG(cb, TR(req, "操作成功"));
 *   RESP_ERR(cb, TR(req, "用户不存在"));
 *
 *   // 前端拉取语言包
 *   GET /common/i18n?lang=en-US
 */

#pragma once
#include <string>
#include <unordered_map>
#include <drogon/drogon.h>
#include <json/json.h>

class I18nService {
public:
    static I18nService &instance() { static I18nService s; return s; }

    /**
     * @brief 检测请求语言
     * 优先级：lang 参数 > Accept-Language 头 > 默认语言
     */
    std::string detectLang(const drogon::HttpRequestPtr &req) {
        std::string lang = req->getParameter("lang");
        if (!lang.empty()) return normalize(lang);

        std::string al = req->getHeader("Accept-Language");
        if (!al.empty()) {
            size_t comma = al.find(',');
            std::string first = comma == std::string::npos ? al : al.substr(0, comma);
            size_t semi = first.find(';');
            if (semi != std::string::npos) first = first.substr(0, semi);
            return normalize(first);
        }
        return defaultLang();
    }

    /**
     * @brief 翻译消息
     * 非英文语言直接返回原文；英文查表，未命中返回原文。
     */
    std::string tr(const std::string &lang, const std::string &msg) {
        if (lang.rfind("en", 0) != 0) return msg;
        auto it = zh2en_.find(msg);
        return it != zh2en_.end() ? it->second : msg;
    }

    std::string tr(const drogon::HttpRequestPtr &req, const std::string &msg) {
        return tr(detectLang(req), msg);
    }

    /**
     * @brief 导出某语言完整消息包（供前端拉取）
     */
    Json::Value bundle(const std::string &lang) {
        Json::Value j;
        if (lang.rfind("en", 0) == 0) {
            for (auto &kv : zh2en_) j[kv.first] = kv.second;
        } else {
            for (auto &kv : zh2en_) j[kv.first] = kv.first;  // 中文 key 即 value
        }
        return j;
    }

    void setDefaultLang(const std::string &l) { defaultLang_ = normalize(l); }

    std::string defaultLang() {
        // 懒加载 config.json 的 i18n.default_lang
        if (!defaultLangLoaded_) {
            defaultLangLoaded_ = true;
            auto &cfg = drogon::app().getCustomConfig();
            if (cfg.isMember("i18n"))
                defaultLang_ = normalize(cfg["i18n"].get("default_lang", "zh-CN").asString());
        }
        return defaultLang_;
    }

private:
    std::string defaultLang_ = "zh-CN";
    bool defaultLangLoaded_ = false;

    std::string normalize(const std::string &l) {
        if (l.rfind("en", 0) == 0) return "en-US";
        if (l.rfind("zh", 0) == 0) return "zh-CN";
        return l;
    }

    // 中文原文 → 英文 消息表（常见后端消息，可逐步扩充）
    std::unordered_map<std::string, std::string> zh2en_ = {
        {"操作成功", "Operation successful"},
        {"操作失败", "Operation failed"},
        {"添加成功", "Added successfully"},
        {"修改成功", "Modified successfully"},
        {"删除成功", "Deleted successfully"},
        {"查询成功", "Query successful"},
        {"导入成功", "Imported successfully"},
        {"同步成功", "Synchronized successfully"},
        {"参数错误", "Invalid parameter"},
        {"请求体格式错误", "Invalid request body"},
        {"系统繁忙", "System busy"},
        {"请勿重复提交", "Please do not resubmit"},
        {"用户不存在", "User does not exist"},
        {"记录不存在", "Record does not exist"},
        {"表不存在", "Table does not exist"},
        {"密码错误", "Incorrect password"},
        {"密码不能为空", "Password cannot be empty"},
        {"用户名不能为空", "Username cannot be empty"},
        {"用户名或密码错误", "Incorrect username or password"},
        {"验证码错误", "Incorrect captcha"},
        {"验证码已过期", "Captcha expired"},
        {"登录成功", "Login successful"},
        {"登录失败", "Login failed"},
        {"退出成功", "Logout successful"},
        {"账号已锁定", "Account locked"},
        {"账号已停用", "Account disabled"},
        {"未授权", "Unauthorized"},
        {"授权失败", "Authorization failed"},
        {"无权限访问", "Access denied"},
        {"文件名不能为空", "File name cannot be empty"},
        {"非法文件名", "Invalid file name"},
        {"文件不存在", "File does not exist"},
        {"文件读取失败", "Failed to read file"},
        {"上传文件异常", "Upload error"},
        {"上传文件不能为空", "Upload file cannot be empty"},
        {"删除失败或文件不存在", "Delete failed or file does not exist"},
        {"不允许上传该类型文件", "This file type is not allowed"},
        {"文件大小超过限制", "File size exceeds limit"},
        {"请选择要导入的表", "Please select a table to import"},
        {"请选择要删除的数据", "Please select data to delete"},
        {"请输入建表语句", "Please enter the CREATE TABLE statement"},
    };
};

// 快捷宏：按请求语言翻译消息
#define TR(req, msg) I18nService::instance().tr(req, msg)
