/**
 * @file TenantUtils.h
 * @brief 多租户隔离工具 — 租户上下文过滤
 *
 * 功能概述：
 *   - 开关控制：config.json `tenant.enabled`（默认 false，向后兼容）
 *   - 租户过滤：根据当前登录用户的 tenantId 生成 SQL 过滤条件
 *   - 管理员豁免：userId==1 不受租户限制（与 DataScope 一致）
 *
 * 使用示例：
 *   // 在业务查询中追加租户过滤
 *   std::string sql = "SELECT * FROM biz_order WHERE 1=1";
 *   sql += TenantUtils::getTenantFilter(user, "o");
 *
 * 说明：
 *   业务表需含 tenant_id 列；未启用多租户时返回空串，不影响现有逻辑。
 */

#pragma once
#include <string>
#include "LoginUser.h"
#include "../system/services/SysConfigService.h"

namespace TenantUtils {

    /// 是否启用多租户（读数据库 sys_config 的 sys.tenant.enabled，默认 false）
    /// 官方前端「参数设置」页面可改，改后点「刷新缓存」生效
    inline bool enabled() {
        auto val = SysConfigService::instance().selectConfigByKey("sys.tenant.enabled");
        return val == "true";
    }

    /// 生成租户过滤条件；管理员(userId==1)或未启用时返回空串
    inline std::string getTenantFilter(const LoginUser &user, const std::string &alias = "") {
        if (!enabled() || user.userId == 1 || user.tenantId <= 0) return "";
        std::string a = alias.empty() ? "" : alias + ".";
        return " AND " + a + "tenant_id=" + std::to_string(user.tenantId);
    }

    /// 判断某记录是否属于当前用户租户（用于单条记录校验）
    inline bool belongsTo(const LoginUser &user, long recordTenantId) {
        if (!enabled() || user.userId == 1 || user.tenantId <= 0) return true;
        return recordTenantId == user.tenantId;
    }
}
