/**
 * @file SysTenantCtrl.h
 * @brief 租户管理控制器 — sys_tenant CRUD（多租户）
 *
 * 功能概述：
 *   - 租户列表/详情/新增/修改/删除
 *   - 后端 API，官方前端无对应页面，可用 API/脚本管理
 *
 * API 端点：
 *   - GET    /system/tenant/list     租户列表（system:tenant:list）
 *   - GET    /system/tenant/{id}     租户详情（system:tenant:query）
 *   - POST   /system/tenant          新增租户（system:tenant:add）
 *   - PUT    /system/tenant          修改租户（system:tenant:edit）
 *   - DELETE /system/tenant/{ids}    删除租户（system:tenant:remove）
 */

#pragma once
#include <drogon/HttpController.h>
#include <sstream>
#include "../../common/AjaxResult.h"
#include "../../common/OperLogUtils.h"
#include "../../common/PageUtils.h"
#include "../../common/StringUtils.h"
#include "../../filters/PermFilter.h"
#include "../../services/DatabaseService.h"

class SysTenantCtrl : public drogon::HttpController<SysTenantCtrl> {
public:
    METHOD_LIST_BEGIN
        ADD_METHOD_TO(SysTenantCtrl::list,    "/system/tenant/list",  drogon::Get,    "JwtAuthFilter");
        ADD_METHOD_TO(SysTenantCtrl::getById, "/system/tenant/{id}",  drogon::Get,    "JwtAuthFilter");
        ADD_METHOD_TO(SysTenantCtrl::add,     "/system/tenant",       drogon::Post,   "JwtAuthFilter");
        ADD_METHOD_TO(SysTenantCtrl::edit,    "/system/tenant",       drogon::Put,    "JwtAuthFilter");
        ADD_METHOD_TO(SysTenantCtrl::remove,  "/system/tenant/{ids}", drogon::Delete, "JwtAuthFilter");
    METHOD_LIST_END

    void list(const drogon::HttpRequestPtr &req,
              std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        CHECK_PERM(req, cb, "system:tenant:list");
        auto page = PageParam::fromRequest(req);
        auto &db = DatabaseService::instance();
        std::string where = " WHERE 1=1";
        std::vector<std::string> params;
        int idx = 1;
        auto name = req->getParameter("tenantName");
        if (!name.empty()) {
            where += " AND tenant_name LIKE $" + std::to_string(idx++) + " ESCAPE '\\'";
            params.push_back("%" + escapeLikeParam(name) + "%");
        }
        auto status = req->getParameter("status");
        if (!status.empty()) {
            where += " AND status=$" + std::to_string(idx++);
            params.push_back(status);
        }
        auto cnt = params.empty() ? db.query("SELECT COUNT(*) FROM sys_tenant" + where)
                                  : db.queryParams("SELECT COUNT(*) FROM sys_tenant" + where, params);
        long total = (cnt.ok() && cnt.rows() > 0) ? cnt.longVal(0, 0) : 0;
        std::string sql = "SELECT tenant_id,tenant_name,contact_name,contact_phone,status,"
                          "expire_time,remark,create_time FROM sys_tenant" + where +
                          " ORDER BY tenant_id LIMIT " + std::to_string(page.pageSize) +
                          " OFFSET " + std::to_string(page.offset());
        auto res = params.empty() ? db.query(sql) : db.queryParams(sql, params);
        Json::Value rows(Json::arrayValue);
        if (res.ok()) for (int i = 0; i < res.rows(); ++i) rows.append(rowJson(res, i));
        PageResult pr; pr.total = total; pr.rows = rows;
        RESP_JSON(cb, pr.toJson());
    }

    void getById(const drogon::HttpRequestPtr &req,
                 std::function<void(const drogon::HttpResponsePtr &)> &&cb, long id) {
        CHECK_PERM(req, cb, "system:tenant:query");
        auto res = DatabaseService::instance().queryParams(
            "SELECT tenant_id,tenant_name,contact_name,contact_phone,status,"
            "expire_time,remark,create_time FROM sys_tenant WHERE tenant_id=$1",
            {std::to_string(id)});
        if (!res.ok() || res.rows() == 0) { RESP_ERR(cb, "租户不存在"); return; }
        RESP_OK(cb, rowJson(res, 0));
    }

    void add(const drogon::HttpRequestPtr &req,
             std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        CHECK_PERM(req, cb, "system:tenant:add");
        auto b = req->getJsonObject();
        if (!b) { RESP_ERR(cb, "请求体格式错误"); return; }
        auto &t = *b;
        DatabaseService::instance().execParams(
            "INSERT INTO sys_tenant(tenant_name,contact_name,contact_phone,status,expire_time,remark,create_time) "
            "VALUES($1,$2,$3,$4,$5,$6,NOW())",
            {t["tenantName"].asString(), t.get("contactName", "").asString(),
             t.get("contactPhone", "").asString(), t.get("status", "0").asString(),
             t.get("expireTime", "").asString(), t.get("remark", "").asString()});
        LOG_OPER(req, "租户管理", BusinessType::INSERT);
        RESP_MSG(cb, "添加成功");
    }

    void edit(const drogon::HttpRequestPtr &req,
              std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
        CHECK_PERM(req, cb, "system:tenant:edit");
        auto b = req->getJsonObject();
        if (!b) { RESP_ERR(cb, "请求体格式错误"); return; }
        auto &t = *b;
        DatabaseService::instance().execParams(
            "UPDATE sys_tenant SET tenant_name=$1,contact_name=$2,contact_phone=$3,"
            "status=$4,expire_time=$5,remark=$6 WHERE tenant_id=$7",
            {t["tenantName"].asString(), t.get("contactName", "").asString(),
             t.get("contactPhone", "").asString(), t.get("status", "0").asString(),
             t.get("expireTime", "").asString(), t.get("remark", "").asString(),
             std::to_string(t["tenantId"].asInt64())});
        LOG_OPER(req, "租户管理", BusinessType::UPDATE);
        RESP_MSG(cb, "修改成功");
    }

    void remove(const drogon::HttpRequestPtr &req,
                std::function<void(const drogon::HttpResponsePtr &)> &&cb,
                const std::string &ids) {
        CHECK_PERM(req, cb, "system:tenant:remove");
        std::istringstream ss(ids); std::string id;
        auto &db = DatabaseService::instance();
        while (std::getline(ss, id, ',')) {
            if (id.empty()) continue;
            if (id == "1") continue;  // 默认租户不可删
            db.execParams("DELETE FROM sys_tenant WHERE tenant_id=$1", {id});
        }
        LOG_OPER_PARAM(req, "租户管理", BusinessType::REMOVE, ids);
        RESP_MSG(cb, "删除成功");
    }

private:
    static Json::Value rowJson(const DatabaseService::QueryResult &r, int i) {
        Json::Value j;
        j["tenantId"]     = (Json::Int64)r.longVal(i, 0);
        j["tenantName"]   = r.str(i, 1);
        j["contactName"]  = r.str(i, 2);
        j["contactPhone"] = r.str(i, 3);
        j["status"]       = r.str(i, 4);
        j["expireTime"]   = r.str(i, 5);
        j["remark"]       = r.str(i, 6);
        j["createTime"]   = r.str(i, 7);
        return j;
    }
};
