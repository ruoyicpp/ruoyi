#include "DatabaseInit.h"
#include <fstream>
#include <json/json.h>

std::vector<std::string> DatabaseInit::getCreateTableSqls() {
    return {
        // -------------------------------------------------------
        // 1. sys_dept 部门表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_dept (
            dept_id     BIGSERIAL    PRIMARY KEY,
            parent_id   BIGINT       NOT NULL DEFAULT 0,
            ancestors   VARCHAR(50)  NOT NULL DEFAULT '',
            dept_name   VARCHAR(30)  NOT NULL DEFAULT '',
            order_num   INT          NOT NULL DEFAULT 0,
            leader      VARCHAR(20),
            phone       VARCHAR(11),
            email       VARCHAR(50),
            status      CHAR(1)      NOT NULL DEFAULT '0',
            del_flag    CHAR(1)      NOT NULL DEFAULT '0',
            create_by   VARCHAR(64)  NOT NULL DEFAULT '',
            create_time TIMESTAMP,
            update_by   VARCHAR(64)  NOT NULL DEFAULT '',
            update_time TIMESTAMP
        ))",

        // -------------------------------------------------------
        // 2. sys_user 用户表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_user (
            user_id     BIGSERIAL    PRIMARY KEY,
            dept_id     BIGINT,
            tenant_id   BIGINT       NOT NULL DEFAULT 1,
            user_name   VARCHAR(30)  NOT NULL DEFAULT '',
            nick_name   VARCHAR(30)  NOT NULL DEFAULT '',
            user_type   VARCHAR(2)   NOT NULL DEFAULT '00',
            email       VARCHAR(50)  NOT NULL DEFAULT '',
            phonenumber VARCHAR(11)  NOT NULL DEFAULT '',
            sex         CHAR(1)      NOT NULL DEFAULT '0',
            avatar      VARCHAR(100) NOT NULL DEFAULT '',
            password    VARCHAR(200) NOT NULL DEFAULT '',
            status      CHAR(1)      NOT NULL DEFAULT '0',
            del_flag    CHAR(1)      NOT NULL DEFAULT '0',
            login_ip    VARCHAR(128) NOT NULL DEFAULT '',
            login_date  TIMESTAMP,
            create_by   VARCHAR(64)  NOT NULL DEFAULT '',
            create_time TIMESTAMP,
            update_by   VARCHAR(64)  NOT NULL DEFAULT '',
            update_time TIMESTAMP,
            remark      VARCHAR(500)
        ))",
        // 添加 user_type 列（如果旧表缺少）
        R"(DO $$ BEGIN
            ALTER TABLE sys_user ADD COLUMN IF NOT EXISTS user_type VARCHAR(2) NOT NULL DEFAULT '00';
        EXCEPTION WHEN others THEN NULL; END $$)",
        // 添加 tenant_id 列（多租户，旧表迁移，默认租户 1）
        R"(DO $$ BEGIN
            ALTER TABLE sys_user ADD COLUMN IF NOT EXISTS tenant_id BIGINT NOT NULL DEFAULT 1;
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // sys_tenant 租户表（多租户）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_tenant (
            tenant_id     BIGSERIAL    PRIMARY KEY,
            tenant_name   VARCHAR(64)  NOT NULL DEFAULT '',
            contact_name  VARCHAR(64)  NOT NULL DEFAULT '',
            contact_phone VARCHAR(20)  NOT NULL DEFAULT '',
            status        CHAR(1)      NOT NULL DEFAULT '0',
            expire_time   TIMESTAMP,
            remark        VARCHAR(500) NOT NULL DEFAULT '',
            create_time   TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",

        // -------------------------------------------------------
        // sys_role 角色表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_role (
            role_id             BIGSERIAL   PRIMARY KEY,
            role_name           VARCHAR(30) NOT NULL DEFAULT '',
            role_key            VARCHAR(100)NOT NULL DEFAULT '',
            role_sort           INT         NOT NULL DEFAULT 0,
            data_scope          CHAR(1)     NOT NULL DEFAULT '1',
            menu_check_strictly BOOLEAN     NOT NULL DEFAULT TRUE,
            dept_check_strictly BOOLEAN     NOT NULL DEFAULT TRUE,
            status              CHAR(1)     NOT NULL DEFAULT '0',
            del_flag            CHAR(1)     NOT NULL DEFAULT '0',
            create_by           VARCHAR(64) NOT NULL DEFAULT '',
            create_time         TIMESTAMP,
            update_by           VARCHAR(64) NOT NULL DEFAULT '',
            update_time         TIMESTAMP,
            remark              VARCHAR(500)
        ))",

        // -------------------------------------------------------
        // sys_menu 菜单权限表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_menu (
            menu_id     BIGSERIAL    PRIMARY KEY,
            menu_name   VARCHAR(50)  NOT NULL DEFAULT '',
            parent_id   BIGINT       NOT NULL DEFAULT 0,
            order_num   INT          NOT NULL DEFAULT 0,
            path        VARCHAR(200) NOT NULL DEFAULT '',
            component   VARCHAR(255),
            query       VARCHAR(255),
            is_frame    CHAR(1)      NOT NULL DEFAULT '1',
            is_cache    CHAR(1)      NOT NULL DEFAULT '0',
            menu_type   CHAR(1)      NOT NULL DEFAULT '',
            visible     CHAR(1)      NOT NULL DEFAULT '0',
            status      CHAR(1)      NOT NULL DEFAULT '0',
            perms       VARCHAR(100),
            icon        VARCHAR(100) NOT NULL DEFAULT '#',
            create_by   VARCHAR(64)  NOT NULL DEFAULT '',
            create_time TIMESTAMP,
            update_by   VARCHAR(64)  NOT NULL DEFAULT '',
            update_time TIMESTAMP,
            remark      VARCHAR(500) NOT NULL DEFAULT ''
        ))",

        // -------------------------------------------------------
        // sys_user_role 用户-角色关联表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_user_role (
            user_id BIGINT NOT NULL,
            role_id BIGINT NOT NULL,
            PRIMARY KEY (user_id, role_id)
        ))",

        // -------------------------------------------------------
        // sys_role_menu 角色-菜单关联表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_role_menu (
            role_id BIGINT NOT NULL,
            menu_id BIGINT NOT NULL,
            PRIMARY KEY (role_id, menu_id)
        ))",

        // -------------------------------------------------------
        // sys_role_dept 角色-部门关联表（数据权限）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_role_dept (
            role_id BIGINT NOT NULL,
            dept_id BIGINT NOT NULL,
            PRIMARY KEY (role_id, dept_id)
        ))",

        // -------------------------------------------------------
        // sys_post 岗位表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_post (
            post_id     BIGSERIAL   PRIMARY KEY,
            post_code   VARCHAR(64) NOT NULL DEFAULT '',
            post_name   VARCHAR(50) NOT NULL DEFAULT '',
            post_sort   INT         NOT NULL DEFAULT 0,
            status      CHAR(1)     NOT NULL DEFAULT '0',
            create_by   VARCHAR(64) NOT NULL DEFAULT '',
            create_time TIMESTAMP,
            update_by   VARCHAR(64) NOT NULL DEFAULT '',
            update_time TIMESTAMP,
            remark      VARCHAR(500)
        ))",

        // -------------------------------------------------------
        // sys_user_post 用户-岗位关联表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_user_post (
            user_id BIGINT NOT NULL,
            post_id BIGINT NOT NULL,
            PRIMARY KEY (user_id, post_id)
        ))",

        // -------------------------------------------------------
        // sys_dict_type 字典类型表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_dict_type (
            dict_id     BIGSERIAL    PRIMARY KEY,
            dict_name   VARCHAR(100) NOT NULL DEFAULT '',
            dict_type   VARCHAR(100) NOT NULL DEFAULT '',
            status      CHAR(1)      NOT NULL DEFAULT '0',
            create_by   VARCHAR(64)  NOT NULL DEFAULT '',
            create_time TIMESTAMP,
            update_by   VARCHAR(64)  NOT NULL DEFAULT '',
            update_time TIMESTAMP,
            remark      VARCHAR(500),
            CONSTRAINT uk_dict_type UNIQUE (dict_type)
        ))",

        // -------------------------------------------------------
        // sys_dict_data 字典数据表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_dict_data (
            dict_code   BIGSERIAL    PRIMARY KEY,
            dict_sort   INT          NOT NULL DEFAULT 0,
            dict_label  VARCHAR(100) NOT NULL DEFAULT '',
            dict_value  VARCHAR(100) NOT NULL DEFAULT '',
            dict_type   VARCHAR(100) NOT NULL DEFAULT '',
            css_class   VARCHAR(100),
            list_class  VARCHAR(100),
            is_default  CHAR(1)      NOT NULL DEFAULT 'N',
            status      CHAR(1)      NOT NULL DEFAULT '0',
            create_by   VARCHAR(64)  NOT NULL DEFAULT '',
            create_time TIMESTAMP,
            update_by   VARCHAR(64)  NOT NULL DEFAULT '',
            update_time TIMESTAMP,
            remark      VARCHAR(500)
        ))",

        // -------------------------------------------------------
        // sys_config 参数配置表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_config (
            config_id    SERIAL       PRIMARY KEY,
            config_name  VARCHAR(100) NOT NULL DEFAULT '',
            config_key   VARCHAR(100) NOT NULL DEFAULT '' UNIQUE,
            config_value VARCHAR(500) NOT NULL DEFAULT '',
            config_type  CHAR(1)      NOT NULL DEFAULT 'N',
            create_by    VARCHAR(64)  NOT NULL DEFAULT '',
            create_time  TIMESTAMP,
            update_by    VARCHAR(64)  NOT NULL DEFAULT '',
            update_time  TIMESTAMP,
            remark       VARCHAR(500)
        ))",

        // -------------------------------------------------------
        // sys_logininfor 登录日志表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_logininfor (
            info_id        BIGSERIAL    PRIMARY KEY,
            user_name      VARCHAR(50)  NOT NULL DEFAULT '',
            ipaddr         VARCHAR(128) NOT NULL DEFAULT '',
            login_location VARCHAR(255) NOT NULL DEFAULT '',
            browser        VARCHAR(50)  NOT NULL DEFAULT '',
            os             VARCHAR(50)  NOT NULL DEFAULT '',
            status         CHAR(1)      NOT NULL DEFAULT '0',
            msg            VARCHAR(255) NOT NULL DEFAULT '',
            login_time     TIMESTAMP
        ))",

        // -------------------------------------------------------
        // sys_oper_log 操作日志表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_oper_log (
            oper_id        BIGSERIAL    PRIMARY KEY,
            title          VARCHAR(50)  NOT NULL DEFAULT '',
            business_type  INT          NOT NULL DEFAULT 0,
            method         VARCHAR(200) NOT NULL DEFAULT '',
            request_method VARCHAR(10)  NOT NULL DEFAULT '',
            operator_type  INT          NOT NULL DEFAULT 0,
            oper_name      VARCHAR(50)  NOT NULL DEFAULT '',
            dept_name      VARCHAR(50)  NOT NULL DEFAULT '',
            oper_url       VARCHAR(255) NOT NULL DEFAULT '',
            oper_ip        VARCHAR(128) NOT NULL DEFAULT '',
            oper_location  VARCHAR(255) NOT NULL DEFAULT '',
            oper_param     VARCHAR(2000)NOT NULL DEFAULT '',
            json_result    VARCHAR(2000)NOT NULL DEFAULT '',
            status         INT          NOT NULL DEFAULT 0,
            error_msg      VARCHAR(2000)NOT NULL DEFAULT '',
            oper_time      TIMESTAMP,
            cost_time      BIGINT       NOT NULL DEFAULT 0,
            before_data    TEXT         NOT NULL DEFAULT '',
            after_data     TEXT         NOT NULL DEFAULT ''
        ))",
        // 旧库无损迁移：补 before_data / after_data 列（PG only；SQLite 直接重建表得到新列）
        R"(DO $$ BEGIN
            ALTER TABLE sys_oper_log ADD COLUMN IF NOT EXISTS before_data TEXT NOT NULL DEFAULT '';
            ALTER TABLE sys_oper_log ADD COLUMN IF NOT EXISTS after_data  TEXT NOT NULL DEFAULT '';
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // sys_apikey API 密钥管理表（f16）
        // - api_key: 48 位随机字符（仅生成时返回，DB 存储 sha256(key) 防泄漏）
        // - user_id: 该 key 关联的虚拟登录用户（继承其权限）
        // - 鉴权方式：HTTP 请求头 X-API-Key 或 ?apiKey= 查询参数
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_apikey (
            id            BIGSERIAL    PRIMARY KEY,
            name          VARCHAR(64)  NOT NULL DEFAULT '',
            key_hash      VARCHAR(64)  NOT NULL,
            key_prefix    VARCHAR(12)  NOT NULL DEFAULT '',
            user_id       BIGINT       NOT NULL DEFAULT 0,
            expire_time   TIMESTAMP,
            enabled       SMALLINT     NOT NULL DEFAULT 1,
            last_used_at  TIMESTAMP,
            create_by     VARCHAR(64)  NOT NULL DEFAULT '',
            create_time   TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            remark        VARCHAR(255) NOT NULL DEFAULT ''
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_apikey_hash ON sys_apikey(key_hash))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_apikey_user_id ON sys_apikey(user_id))",
        R"(DO $$ BEGIN
            ALTER TABLE sys_apikey ADD COLUMN IF NOT EXISTS rate_limit INT NOT NULL DEFAULT 0;
            ALTER TABLE sys_apikey ADD COLUMN IF NOT EXISTS call_count BIGINT NOT NULL DEFAULT 0;
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // sys_license 远程授权服务表（移植自 ruoyi-server LicenseApiCtrl）
        // 服务端：管理员签发 license_key + 客户端启动时验证 + 心跳保活
        // 客户端：仍用 LicenseManager 验证本地 license.lic 文件签名
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_license (
            id              BIGSERIAL    PRIMARY KEY,
            license_key     VARCHAR(64)  NOT NULL UNIQUE,
            licensee        VARCHAR(128) NOT NULL DEFAULT '',
            fp_hash         VARCHAR(128) NOT NULL DEFAULT '',
            fp_primary      VARCHAR(128) NOT NULL DEFAULT '',
            expire_date     VARCHAR(20)  NOT NULL DEFAULT 'PERPETUAL',
            max_users       INT          NOT NULL DEFAULT 0,
            features        VARCHAR(255) NOT NULL DEFAULT 'FULL',
            grace_days      INT          NOT NULL DEFAULT 7,
            machine_id      VARCHAR(128) NOT NULL DEFAULT '',
            mac             VARCHAR(64)  NOT NULL DEFAULT '',
            cpu             VARCHAR(255) NOT NULL DEFAULT '',
            status          SMALLINT     NOT NULL DEFAULT 1,
            created_at      TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            last_heartbeat  TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_license_key ON sys_license(license_key))",

        // -------------------------------------------------------
        // sys_notify_channel 通知渠道配置（f15）
        // - channel_type: 'dingtalk' | 'feishu' | 'wxwork' | 'webhook'
        // - webhook_url + secret 用于 HMAC-SHA256 签名
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_notify_channel (
            id            BIGSERIAL    PRIMARY KEY,
            name          VARCHAR(64)  NOT NULL DEFAULT '',
            channel_type  VARCHAR(20)  NOT NULL DEFAULT 'webhook',
            webhook_url   VARCHAR(512) NOT NULL DEFAULT '',
            secret        VARCHAR(255) NOT NULL DEFAULT '',
            enabled       SMALLINT     NOT NULL DEFAULT 1,
            create_by     VARCHAR(64)  NOT NULL DEFAULT '',
            create_time   TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            remark        VARCHAR(255) NOT NULL DEFAULT ''
        ))",

        // -------------------------------------------------------
        // sys_message 站内消息收件箱（f15）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_message (
            id            BIGSERIAL    PRIMARY KEY,
            user_id       BIGINT       NOT NULL DEFAULT 0,
            title         VARCHAR(128) NOT NULL DEFAULT '',
            content       TEXT         NOT NULL DEFAULT '',
            level         VARCHAR(10)  NOT NULL DEFAULT 'info',
            is_read       SMALLINT     NOT NULL DEFAULT 0,
            create_time   TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            read_time     TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_message_user ON sys_message(user_id, is_read, create_time DESC))",

        // -------------------------------------------------------
        // sys_notice 通知公告表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_notice (
            notice_id      SERIAL       PRIMARY KEY,
            notice_title   VARCHAR(50)  NOT NULL DEFAULT '',
            notice_type    CHAR(1)      NOT NULL DEFAULT '',
            notice_content TEXT,
            status         CHAR(1)      NOT NULL DEFAULT '0',
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP,
            remark         VARCHAR(255)
        ))",

        // -------------------------------------------------------
        // sys_notice_read 用户-公告 已读关系表（顶栏未读徽标 + 全部已读）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_notice_read (
            user_id    BIGINT    NOT NULL,
            notice_id  BIGINT    NOT NULL,
            read_at    TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
            PRIMARY KEY (user_id, notice_id)
        ))",

        // -------------------------------------------------------
        // oa_approval 轻量审批单
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_approval (
            id             BIGSERIAL    PRIMARY KEY,
            title          VARCHAR(128) NOT NULL DEFAULT '',
            approval_type  VARCHAR(32)  NOT NULL DEFAULT 'general',
            status         VARCHAR(16)  NOT NULL DEFAULT 'draft',
            applicant_id   BIGINT       NOT NULL DEFAULT 0,
            applicant_name VARCHAR(64)  NOT NULL DEFAULT '',
            reviewer_id    BIGINT       NOT NULL DEFAULT 0,
            reviewer_name  VARCHAR(64)  NOT NULL DEFAULT '',
            form_data      TEXT         NOT NULL DEFAULT '{}',
            current_step   VARCHAR(32)  NOT NULL DEFAULT 'submitted',
            review_comment VARCHAR(500) NOT NULL DEFAULT '',
            review_time    TIMESTAMP,
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_approval_status ON oa_approval(status, create_time DESC))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_approval_applicant ON oa_approval(applicant_id, create_time DESC))",

        // -------------------------------------------------------
        // oa_meeting_room_booking 会议室预约
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_meeting_room_booking (
            id             BIGSERIAL    PRIMARY KEY,
            subject        VARCHAR(128) NOT NULL DEFAULT '',
            room_name      VARCHAR(64)  NOT NULL DEFAULT '',
            organizer_id   BIGINT       NOT NULL DEFAULT 0,
            organizer_name VARCHAR(64)  NOT NULL DEFAULT '',
            start_time     TIMESTAMP,
            end_time       TIMESTAMP,
            status         VARCHAR(16)  NOT NULL DEFAULT 'scheduled',
            attendees      TEXT         NOT NULL DEFAULT '[]',
            remark         VARCHAR(500) NOT NULL DEFAULT '',
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_meeting_time ON oa_meeting_room_booking(start_time, end_time))",

        // -------------------------------------------------------
        // oa_knowledge_article 知识库
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_knowledge_article (
            id             BIGSERIAL    PRIMARY KEY,
            title          VARCHAR(200) NOT NULL DEFAULT '',
            category       VARCHAR(64)  NOT NULL DEFAULT 'general',
            summary        VARCHAR(500) NOT NULL DEFAULT '',
            content        TEXT         NOT NULL DEFAULT '',
            author_id      BIGINT       NOT NULL DEFAULT 0,
            author_name    VARCHAR(64)  NOT NULL DEFAULT '',
            status         VARCHAR(16)  NOT NULL DEFAULT 'published',
            view_count     BIGINT       NOT NULL DEFAULT 0,
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_knowledge_category ON oa_knowledge_article(category, status, create_time DESC))",

        // -------------------------------------------------------
        // oa_approval_template 审批模板
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_approval_template (
            id             BIGSERIAL    PRIMARY KEY,
            name           VARCHAR(64)  NOT NULL DEFAULT '',
            approval_type  VARCHAR(32)  NOT NULL DEFAULT 'general',
            form_schema    TEXT         NOT NULL DEFAULT '{}',
            status         VARCHAR(16)  NOT NULL DEFAULT 'active',
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",

        // oa_approval 已有字段追加：template_id, cc_users, review_comment, review_time
        // 多级审批追加：workflow_id, next_reviewer_id, step_order, timeout_hours, transfer_target_id
        R"(DO $$ BEGIN
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS template_id BIGINT NOT NULL DEFAULT 0;
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS cc_users TEXT NOT NULL DEFAULT '[]';
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS review_comment VARCHAR(500) NOT NULL DEFAULT '';
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS review_time TIMESTAMP;
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS workflow_id BIGINT NOT NULL DEFAULT 0;
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS next_reviewer_id BIGINT NOT NULL DEFAULT 0;
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS step_order INT NOT NULL DEFAULT 1;
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS timeout_hours INT NOT NULL DEFAULT 72;
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS transfer_target_id BIGINT NOT NULL DEFAULT 0;
            ALTER TABLE oa_approval ADD COLUMN IF NOT EXISTS submitted_at TIMESTAMP;
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // oa_workflow_node 多级审批工作流节点
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_workflow_node (
            id             BIGSERIAL    PRIMARY KEY,
            workflow_id    BIGINT       NOT NULL DEFAULT 0,
            node_order     INT          NOT NULL DEFAULT 1,
            node_name      VARCHAR(64)  NOT NULL DEFAULT '',
            reviewer_id    BIGINT       NOT NULL DEFAULT 0,
            reviewer_name  VARCHAR(64)  NOT NULL DEFAULT '',
            timeout_hours  INT          NOT NULL DEFAULT 72,
            node_type      VARCHAR(16)  NOT NULL DEFAULT 'approval',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_workflow_node_wid ON oa_workflow_node(workflow_id))",

        // oa_knowledge_article 已有字段追加：tags, attachments, scope
        R"(DO $$ BEGIN
            ALTER TABLE oa_knowledge_article ADD COLUMN IF NOT EXISTS tags TEXT NOT NULL DEFAULT '[]';
            ALTER TABLE oa_knowledge_article ADD COLUMN IF NOT EXISTS attachments TEXT NOT NULL DEFAULT '[]';
            ALTER TABLE oa_knowledge_article ADD COLUMN IF NOT EXISTS scope VARCHAR(16) NOT NULL DEFAULT 'public';
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // oa_vehicle 公务车辆台账
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_vehicle (
            id             BIGSERIAL    PRIMARY KEY,
            plate_number   VARCHAR(20)  NOT NULL DEFAULT '',
            model          VARCHAR(64)  NOT NULL DEFAULT '',
            driver_name    VARCHAR(64)  NOT NULL DEFAULT '',
            driver_phone   VARCHAR(20)  NOT NULL DEFAULT '',
            status         VARCHAR(16)  NOT NULL DEFAULT 'available',
            remark         VARCHAR(500) NOT NULL DEFAULT '',
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_vehicle_plate ON oa_vehicle(plate_number))",

        // -------------------------------------------------------
        // oa_vehicle_usage 用车申请
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_vehicle_usage (
            id             BIGSERIAL    PRIMARY KEY,
            vehicle_id     BIGINT       NOT NULL DEFAULT 0,
            applicant_id   BIGINT       NOT NULL DEFAULT 0,
            applicant_name VARCHAR(64)  NOT NULL DEFAULT '',
            driver_name    VARCHAR(64)  NOT NULL DEFAULT '',
            use_date       DATE,
            start_time     TIMESTAMP,
            end_time       TIMESTAMP,
            destination    VARCHAR(200) NOT NULL DEFAULT '',
            purpose        VARCHAR(500) NOT NULL DEFAULT '',
            status         VARCHAR(16)  NOT NULL DEFAULT 'pending',
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_vehicle_usage_vehicle ON oa_vehicle_usage(vehicle_id, start_time, end_time))",

        // -------------------------------------------------------
        // oa_meeting_room 会议室台账
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_meeting_room (
            id             BIGSERIAL    PRIMARY KEY,
            room_name      VARCHAR(64)  NOT NULL DEFAULT '',
            capacity       INT          NOT NULL DEFAULT 0,
            location       VARCHAR(128) NOT NULL DEFAULT '',
            manager_id     BIGINT       NOT NULL DEFAULT 0,
            manager_name   VARCHAR(64)  NOT NULL DEFAULT '',
            equipment      TEXT         NOT NULL DEFAULT '[]',
            status         VARCHAR(16)  NOT NULL DEFAULT 'enabled',
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_meeting_room_name ON oa_meeting_room(room_name))",

        // -------------------------------------------------------
        // oa_knowledge_comment / like / favorite 知识互动
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_knowledge_comment (
            id             BIGSERIAL    PRIMARY KEY,
            article_id     BIGINT       NOT NULL DEFAULT 0,
            user_id        BIGINT       NOT NULL DEFAULT 0,
            user_name      VARCHAR(64)  NOT NULL DEFAULT '',
            content        VARCHAR(1000) NOT NULL DEFAULT '',
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_knowledge_comment_article ON oa_knowledge_comment(article_id, create_time DESC))",
        R"(CREATE TABLE IF NOT EXISTS oa_knowledge_like (
            id             BIGSERIAL    PRIMARY KEY,
            article_id     BIGINT       NOT NULL DEFAULT 0,
            user_id        BIGINT       NOT NULL DEFAULT 0,
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE UNIQUE INDEX IF NOT EXISTS uq_oa_knowledge_like_user ON oa_knowledge_like(article_id, user_id))",
        R"(CREATE TABLE IF NOT EXISTS oa_knowledge_favorite (
            id             BIGSERIAL    PRIMARY KEY,
            article_id     BIGINT       NOT NULL DEFAULT 0,
            user_id        BIGINT       NOT NULL DEFAULT 0,
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE UNIQUE INDEX IF NOT EXISTS uq_oa_knowledge_favorite_user ON oa_knowledge_favorite(article_id, user_id))",

        // oa_knowledge_article 补互动计数字段
        R"(DO $$ BEGIN
            ALTER TABLE oa_knowledge_article ADD COLUMN IF NOT EXISTS like_count BIGINT NOT NULL DEFAULT 0;
            ALTER TABLE oa_knowledge_article ADD COLUMN IF NOT EXISTS favorite_count BIGINT NOT NULL DEFAULT 0;
            ALTER TABLE oa_knowledge_article ADD COLUMN IF NOT EXISTS comment_count BIGINT NOT NULL DEFAULT 0;
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // sys_mobile_device 移动端推送终端
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_mobile_device (
            id             BIGSERIAL    PRIMARY KEY,
            user_id        BIGINT       NOT NULL DEFAULT 0,
            device_type    VARCHAR(16)  NOT NULL DEFAULT 'android',
            push_token     VARCHAR(255) NOT NULL DEFAULT '',
            channel_type   VARCHAR(32)  NOT NULL DEFAULT 'ws',
            enabled        SMALLINT     NOT NULL DEFAULT 1,
            create_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_time    TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_mobile_device_user ON sys_mobile_device(user_id, enabled))",

        // -------------------------------------------------------
        // oa_asset_borrow 资产借用
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS oa_asset_borrow (
            id                 BIGSERIAL    PRIMARY KEY,
            asset_name         VARCHAR(128) NOT NULL DEFAULT '',
            asset_code         VARCHAR(64)  NOT NULL DEFAULT '',
            applicant_id       BIGINT       NOT NULL DEFAULT 0,
            applicant_name     VARCHAR(64)  NOT NULL DEFAULT '',
            borrow_date        DATE,
            expect_return_date DATE,
            actual_return_date DATE,
            purpose            VARCHAR(500) NOT NULL DEFAULT '',
            status             VARCHAR(16)  NOT NULL DEFAULT 'pending',
            create_by          VARCHAR(64)  NOT NULL DEFAULT '',
            create_time        TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            update_by          VARCHAR(64)  NOT NULL DEFAULT '',
            update_time        TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_oa_asset_borrow_code ON oa_asset_borrow(asset_code))",

        // -------------------------------------------------------
        // sys_job 定时任务表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_job (
            job_id          BIGSERIAL    PRIMARY KEY,
            job_name        VARCHAR(64)  NOT NULL DEFAULT '',
            job_group       VARCHAR(64)  NOT NULL DEFAULT 'DEFAULT',
            invoke_target   VARCHAR(500) NOT NULL DEFAULT '',
            cron_expression VARCHAR(255) NOT NULL DEFAULT '',
            misfire_policy  VARCHAR(20)  NOT NULL DEFAULT '3',
            concurrent      CHAR(1)      NOT NULL DEFAULT '1',
            status          CHAR(1)      NOT NULL DEFAULT '0',
            create_by       VARCHAR(64)  NOT NULL DEFAULT '',
            create_time     TIMESTAMP,
            update_by       VARCHAR(64)  NOT NULL DEFAULT '',
            update_time     TIMESTAMP,
            remark          VARCHAR(500) NOT NULL DEFAULT ''
        ))",

        // -------------------------------------------------------
        // sys_job_log 定时任务日志表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_job_log (
            job_log_id    BIGSERIAL    PRIMARY KEY,
            job_name      VARCHAR(64)  NOT NULL DEFAULT '',
            job_group     VARCHAR(64)  NOT NULL DEFAULT '',
            invoke_target VARCHAR(500) NOT NULL DEFAULT '',
            job_message   VARCHAR(500),
            status        CHAR(1)      NOT NULL DEFAULT '0',
            exception_info VARCHAR(2000) NOT NULL DEFAULT '',
            create_time   TIMESTAMP
        ))",

        // -------------------------------------------------------
        // gen_table 代码生成业务表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS gen_table (
            table_id         BIGSERIAL    PRIMARY KEY,
            table_name       VARCHAR(200) NOT NULL DEFAULT '',
            table_comment    VARCHAR(500) NOT NULL DEFAULT '',
            sub_table_name   VARCHAR(64),
            sub_table_fk_name VARCHAR(64),
            class_name       VARCHAR(100) NOT NULL DEFAULT '',
            tpl_category     VARCHAR(200) NOT NULL DEFAULT 'crud',
            tpl_webtype      VARCHAR(100),
            package_name     VARCHAR(100),
            module_name      VARCHAR(30),
            business_name    VARCHAR(30),
            function_name    VARCHAR(50),
            function_author  VARCHAR(50),
            gen_type         CHAR(1)      NOT NULL DEFAULT '0',
            gen_path         VARCHAR(200) NOT NULL DEFAULT '/',
            options          VARCHAR(1000),
            create_by        VARCHAR(64)  NOT NULL DEFAULT '',
            create_time      TIMESTAMP,
            update_by        VARCHAR(64)  NOT NULL DEFAULT '',
            update_time      TIMESTAMP,
            remark           VARCHAR(500)
        ))",

        // -------------------------------------------------------
        // gen_table_column 代码生成字段表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS gen_table_column (
            column_id      BIGSERIAL    PRIMARY KEY,
            table_id       BIGINT,
            column_name    VARCHAR(200),
            column_comment VARCHAR(500),
            column_type    VARCHAR(100),
            cpp_type       VARCHAR(500),
            cpp_field      VARCHAR(200),
            is_pk          CHAR(1),
            is_increment   CHAR(1),
            is_required    CHAR(1),
            is_insert      CHAR(1),
            is_edit        CHAR(1),
            is_list        CHAR(1),
            is_query       CHAR(1),
            query_type     VARCHAR(200) NOT NULL DEFAULT 'EQ',
            html_type      VARCHAR(200),
            dict_type      VARCHAR(200) NOT NULL DEFAULT '',
            sort           INT,
            create_by      VARCHAR(64)  NOT NULL DEFAULT '',
            create_time    TIMESTAMP,
            update_by      VARCHAR(64)  NOT NULL DEFAULT '',
            update_time    TIMESTAMP
        ))",

        // -------------------------------------------------------
        // AI 智能助手 — 会话表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS ai_chat_session (
            session_id  BIGSERIAL    PRIMARY KEY,
            user_id     BIGINT       NOT NULL DEFAULT 0,
            user_name   VARCHAR(64)  NOT NULL DEFAULT '',
            title       VARCHAR(200) NOT NULL DEFAULT '新对话',
            model_name  VARCHAR(100) NOT NULL DEFAULT '',
            create_time TIMESTAMP    NOT NULL DEFAULT NOW(),
            update_time TIMESTAMP    NOT NULL DEFAULT NOW()
        ))",

        // -------------------------------------------------------
        // AI 智能助手 — 消息表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS ai_chat_message (
            msg_id      BIGSERIAL    PRIMARY KEY,
            session_id  BIGINT       NOT NULL,
            role        VARCHAR(16)  NOT NULL DEFAULT 'user',
            content     TEXT         NOT NULL DEFAULT '',
            tokens      INT          NOT NULL DEFAULT 0,
            create_time TIMESTAMP    NOT NULL DEFAULT NOW()
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_ai_msg_session ON ai_chat_message(session_id))",

        // -------------------------------------------------------
        // sys_token — Token 持久化表（重启后恢复在线会话）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_token (
            token_key   VARCHAR(200) PRIMARY KEY,
            token_value TEXT         NOT NULL,
            expire_time BIGINT       NOT NULL,
            user_id     BIGINT,
            create_time TIMESTAMP    DEFAULT NOW()
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_token_expire ON sys_token(expire_time))",
        // 旧版无 user_id 列时的迁移：PG 支持 IF NOT EXISTS 列；失败也不影响主流程
        R"(ALTER TABLE sys_token ADD COLUMN IF NOT EXISTS user_id BIGINT)",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_token_user_id ON sys_token(user_id))",

        // -------------------------------------------------------
        // 表单构建配置表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS tool_form_conf (
            form_id     BIGSERIAL    PRIMARY KEY,
            form_name   VARCHAR(100) NOT NULL,
            form_conf   TEXT,
            form_fields TEXT,
            remark      VARCHAR(500),
            create_by   VARCHAR(64),
            create_time TIMESTAMP,
            update_by   VARCHAR(64),
            update_time TIMESTAMP
        ))",

        // -------------------------------------------------------
        // 设备绑定表（硬件指纹 + RSA 签名，单行 id=1）
        // 重置方法：DELETE FROM sys_device_binding WHERE id=1
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_device_binding (
            id          INTEGER     PRIMARY KEY DEFAULT 1,
            fingerprint VARCHAR(64) NOT NULL,
            signature   TEXT        NOT NULL,
            public_key  TEXT        NOT NULL,
            bound_at    TIMESTAMP   NOT NULL DEFAULT NOW(),
            CONSTRAINT single_device CHECK (id = 1)
        ))",

        // -------------------------------------------------------
        // TOTP 两步验证字段（热升级，旧表无损迁移）
        // -------------------------------------------------------
        R"(DO $$ BEGIN
            ALTER TABLE sys_user ADD COLUMN IF NOT EXISTS totp_secret     VARCHAR(64) NOT NULL DEFAULT '';
            ALTER TABLE sys_user ADD COLUMN IF NOT EXISTS totp_secret_tmp VARCHAR(64) NOT NULL DEFAULT '';
            ALTER TABLE sys_user ADD COLUMN IF NOT EXISTS totp_enabled    SMALLINT    NOT NULL DEFAULT 0;
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // OAuth2 第三方登录绑定表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_user_oauth (
            id          BIGSERIAL    PRIMARY KEY,
            user_id     BIGINT       NOT NULL,
            provider    VARCHAR(32)  NOT NULL,
            open_id     VARCHAR(128) NOT NULL,
            create_time TIMESTAMP,
            UNIQUE(provider, open_id)
        ))",

        // -------------------------------------------------------
        // sys_sms_template 短信模板表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_sms_template (
            id            BIGSERIAL    PRIMARY KEY,
            name          VARCHAR(64)  NOT NULL DEFAULT '',
            provider      VARCHAR(16)  NOT NULL DEFAULT 'aliyun',
            template_code VARCHAR(64)  NOT NULL DEFAULT '',
            sign_name     VARCHAR(64)  NOT NULL DEFAULT '',
            content       VARCHAR(500) NOT NULL DEFAULT '',
            status        CHAR(1)      NOT NULL DEFAULT '0',
            create_time   TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",

        // -------------------------------------------------------
        // sys_sms_log 短信发送日志表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_sms_log (
            id            BIGSERIAL    PRIMARY KEY,
            phone         VARCHAR(20)  NOT NULL DEFAULT '',
            template_code VARCHAR(64)  NOT NULL DEFAULT '',
            provider      VARCHAR(16)  NOT NULL DEFAULT '',
            status        VARCHAR(16)  NOT NULL DEFAULT '',
            response      TEXT         NOT NULL DEFAULT '',
            create_time   TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_sms_log_phone ON sys_sms_log(phone, create_time DESC))",

        // -------------------------------------------------------
        // sys_datasource 多数据源注册表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_datasource (
            id          BIGSERIAL    PRIMARY KEY,
            name        VARCHAR(64)  NOT NULL UNIQUE,
            db_type     VARCHAR(16)  NOT NULL DEFAULT 'postgres',
            host        VARCHAR(128) NOT NULL DEFAULT '127.0.0.1',
            port        INT          NOT NULL DEFAULT 5432,
            dbname      VARCHAR(128) NOT NULL DEFAULT '',
            username    VARCHAR(64)  NOT NULL DEFAULT '',
            passwd      VARCHAR(128) NOT NULL DEFAULT '',
            status      CHAR(1)      NOT NULL DEFAULT '0',
            is_default  CHAR(1)      NOT NULL DEFAULT '0',
            create_time TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",

        // -------------------------------------------------------
        // wf_definition 工作流定义表（nodes JSON 顺序审批节点）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS wf_definition (
            id          BIGSERIAL    PRIMARY KEY,
            name        VARCHAR(64)  NOT NULL DEFAULT '',
            def_key     VARCHAR(64)  NOT NULL DEFAULT '',
            version     INT          NOT NULL DEFAULT 1,
            nodes       TEXT         NOT NULL DEFAULT '[]',
            status      CHAR(1)      NOT NULL DEFAULT '0',
            remark      VARCHAR(500) NOT NULL DEFAULT '',
            create_time TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_wf_def_key ON wf_definition(def_key, status, version DESC))",

        // -------------------------------------------------------
        // wf_instance 工作流实例表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS wf_instance (
            id           BIGSERIAL    PRIMARY KEY,
            def_id       BIGINT       NOT NULL DEFAULT 0,
            business_key VARCHAR(128) NOT NULL DEFAULT '',
            title        VARCHAR(200) NOT NULL DEFAULT '',
            starter_id   BIGINT       NOT NULL DEFAULT 0,
            starter_name VARCHAR(64)  NOT NULL DEFAULT '',
            current_node VARCHAR(64)  NOT NULL DEFAULT '',
            status       VARCHAR(16)  NOT NULL DEFAULT 'running',
            variables    TEXT         NOT NULL DEFAULT '{}',
            create_time  TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            end_time     TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_wf_inst_starter ON wf_instance(starter_id, create_time DESC))",
        R"(CREATE INDEX IF NOT EXISTS idx_wf_inst_status ON wf_instance(status))",

        // -------------------------------------------------------
        // wf_task 工作流审批任务表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS wf_task (
            id          BIGSERIAL    PRIMARY KEY,
            instance_id BIGINT       NOT NULL DEFAULT 0,
            node_key    VARCHAR(64)  NOT NULL DEFAULT '',
            node_name   VARCHAR(64)  NOT NULL DEFAULT '',
            assignee_id BIGINT       NOT NULL DEFAULT 0,
            status      VARCHAR(16)  NOT NULL DEFAULT 'pending',
            comment     VARCHAR(500) NOT NULL DEFAULT '',
            create_time TIMESTAMP    DEFAULT CURRENT_TIMESTAMP,
            finish_time TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_wf_task_assignee ON wf_task(assignee_id, status))",
        R"(CREATE INDEX IF NOT EXISTS idx_wf_task_inst ON wf_task(instance_id, node_key))",

        // -------------------------------------------------------
        // sys_slow_log SQL 慢查询审计表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_slow_log (
            id          BIGSERIAL    PRIMARY KEY,
            op          VARCHAR(20)  NOT NULL DEFAULT '',
            sql_text    TEXT         NOT NULL DEFAULT '',
            cost_ms     BIGINT       NOT NULL DEFAULT 0,
            create_time TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_slow_log_time ON sys_slow_log(create_time DESC))",
        R"(CREATE INDEX IF NOT EXISTS idx_sys_slow_log_cost ON sys_slow_log(cost_ms DESC))",

        // -------------------------------------------------------
        // sys_backup_log 数据库备份日志表
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_backup_log (
            id          BIGSERIAL    PRIMARY KEY,
            filename    VARCHAR(200) NOT NULL DEFAULT '',
            size_bytes  BIGINT       NOT NULL DEFAULT 0,
            status      VARCHAR(16)  NOT NULL DEFAULT '',
            error_msg   TEXT         NOT NULL DEFAULT '',
            create_time TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",

        // -------------------------------------------------------
        // iot_device 扩展：MQTT 在线状态/最后上线时间
        // （IotCtrl 懒建基础表，这里补 MQTT 需要的列）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS iot_device (
            id          VARCHAR(64)  PRIMARY KEY,
            name        VARCHAR(128) NOT NULL DEFAULT '',
            host        VARCHAR(128) NOT NULL DEFAULT '',
            port        INT          NOT NULL DEFAULT 502,
            unit_id     INT          NOT NULL DEFAULT 1,
            timeout_ms  INT          NOT NULL DEFAULT 2000,
            description VARCHAR(256) NOT NULL DEFAULT '',
            status      VARCHAR(16)  NOT NULL DEFAULT 'offline',
            last_seen   TIMESTAMP
        ))",
        R"(DO $$ BEGIN
            ALTER TABLE iot_device ADD COLUMN IF NOT EXISTS status    VARCHAR(16) NOT NULL DEFAULT 'offline';
            ALTER TABLE iot_device ADD COLUMN IF NOT EXISTS last_seen TIMESTAMP;
        EXCEPTION WHEN others THEN NULL; END $$)",

        // -------------------------------------------------------
        // iot_message MQTT 消息持久化表（可选，mqtt.persist=true 时启用）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS iot_message (
            id          BIGSERIAL    PRIMARY KEY,
            topic       VARCHAR(256) NOT NULL DEFAULT '',
            payload     TEXT         NOT NULL DEFAULT '',
            create_time TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
        R"(CREATE INDEX IF NOT EXISTS idx_iot_message_topic ON iot_message(topic, create_time DESC))",

        // -------------------------------------------------------
        // sys_sync_dead 双库同步死信表（回写 PG 失败 >=3 次的写入）
        // -------------------------------------------------------
        R"(CREATE TABLE IF NOT EXISTS sys_sync_dead (
            id          BIGSERIAL    PRIMARY KEY,
            sql_text    TEXT         NOT NULL DEFAULT '',
            params      TEXT         NOT NULL DEFAULT '',
            retries     INT          NOT NULL DEFAULT 0,
            resolved    SMALLINT     NOT NULL DEFAULT 0,
            create_time TIMESTAMP    DEFAULT CURRENT_TIMESTAMP
        ))",
    };
}

// ── sys.cfg.* 覆盖层播种 ─────────────────────────────────────────
// 键名 = sys.cfg. + config.json 点号路径；留空=跟随文件，填值即覆盖。
// 备注动态带当前文件值，管理员一眼知道改的是什么。
static std::vector<std::string> cfgOverrideSqls() {
    struct Item { int id; const char* name; const char* path; const char* hint; };
    static const Item items[] = {
        {27, "JWT-令牌过期分钟",      "jwt.expire_minutes",               "示例: 30"},
        {28, "JWT-刷新过期天数",      "jwt.jwt_expire_days",              "示例: 7"},
        {29, "限流-开关",            "security.rate_limit.enabled",      "填 true 或 false"},
        {30, "限流-窗口最大请求",     "security.rate_limit.max_requests", "示例: 200"},
        {31, "限流-窗口秒数",         "security.rate_limit.window_seconds","示例: 60"},
        {32, "限流-封禁秒数",         "security.rate_limit.ban_seconds",  "示例: 300"},
        {33, "WAF-开关",             "security.waf.enabled",             "填 true 或 false"},
        {34, "WAF-模式",             "security.waf.mode",                "填 log（仅记录）或 block（拦截）"},
        {35, "WAF-命中封禁",         "security.waf.ban_on_hit",          "填 true 或 false"},
        {36, "WAF-封禁秒数",         "security.waf.ban_seconds",         "示例: 600"},
        {37, "审计上报-开关",         "security.audit.enabled",           "填 true 或 false"},
        {38, "审计上报-地址",         "security.audit.endpoint",          "示例: http://127.0.0.1:9308"},
        {39, "SSO-开关",             "security.sso.enabled",             "填 true 或 false"},
        {40, "SSO-签发方",           "security.sso.issuer",              "示例: http://127.0.0.1"},
        {41, "MQTT-开关",            "security.mqtt.enabled",            "填 true 或 false"},
        {42, "MQTT-主机",            "security.mqtt.host",               "示例: 127.0.0.1"},
        {43, "MQTT-端口",            "security.mqtt.port",               "示例: 1883"},
        {44, "短信-开关",            "sms.enabled",                      "填 true 或 false"},
        {45, "短信-通道",            "sms.provider",                     "填 aliyun 或 tencent"},
        {46, "备份-开关",            "backup.enabled",                   "填 true 或 false"},
        {47, "备份-保留份数",         "backup.keep_count",                "示例: 7"},
        {48, "备份-每日小时",         "backup.schedule_hour",             "示例: 3（-1=禁用定时）"},
        {49, "日志保留-操作日志天数",  "log.retention.oper_log_days",      "示例: 90"},
        {50, "日志保留-登录日志天数",  "log.retention.login_log_days",     "示例: 180"},
        {51, "日志保留-本地日志天数",  "log.retention.local_log_days",     "示例: 30"},
        {52, "慢查询-WARN阈值ms",    "database.slow_query_warn_ms",      "示例: 200"},
        {53, "行为验证码-服务地址",   "captcha.behavioral.server_addr",   "示例: 127.0.0.1:18090；填 native=纯本地出图不连 captcha-server（无3s超时等待），留空=跟随文件"},
        {54, "可信代理-名单",         "security.trusted_proxies",          "JSON数组，示例: [\"127.0.0.1\",\"10.0.0.0/8\"]，部署在nginx后必填"},
        {55, "嵌入式Nginx-开关",      "nginx_embedded.enabled",            "填 true 或 false；启用需 RUOYI_USE_NGINX=ON 编译且 nginx/ 目录+SSL证书就绪，80/443端口需root"},
        {56, "日志索引-开关",         "log.manticore.enabled",             "填 true 或 false；需 Manticore searchd 运行中"},
        {57, "日志索引-地址",         "log.manticore.endpoint",            "示例: http://127.0.0.1:7700；留空复用 security.audit.endpoint"},
        {58, "日志保留-文件数上限",    "log.retention.max_files",           "示例: 5000，logs目录超限按时间从旧到新删"},
        {59, "日志保留-总大小MB上限",  "log.retention.max_total_mb",        "示例: 2048"},
        {60, "许可证远程-开关",        "license.remote.enabled",            "填 true 或 false；lic 内嵌 server 时自动启用"},
        {61, "许可证远程-服务端",      "license.remote.url",                "留空=本服务自身（自动推导 menu.api_base_url→listeners）；客户lic内嵌server优先"},
        {62, "许可证远程-心跳间隔秒",   "license.remote.interval_sec",       "示例: 3600（下限60）"},
        {63, "许可证远程-离线宽限天",   "license.remote.offline_days",       "示例: 7；服务端不可达时最多离线运行天数"},
        {64, "许可证远程-超时毫秒",     "license.remote.timeout_ms",         "示例: 5000"},
    };

    // 读 config.json，解析每个路径的当前文件值
    Json::Value root;
    {
        std::ifstream f("config.json");
        if (f.is_open()) {
            Json::CharReaderBuilder rb;
            std::string errs;
            Json::parseFromStream(rb, f, &root, &errs);
        }
    }
    auto resolve = [&](const std::string& path) -> std::string {
        const Json::Value* n = &root;
        size_t pos = 0;
        while (true) {
            size_t dot = path.find('.', pos);
            std::string k = (dot == std::string::npos) ? path.substr(pos)
                                                     : path.substr(pos, dot - pos);
            if (!n->isObject() || !n->isMember(k)) return "";
            n = &(*n)[k];
            if (dot == std::string::npos) break;
            pos = dot + 1;
        }
        if (n->isString())  return n->asString();
        if (n->isBool())    return n->asBool() ? "true" : "false";
        if (n->isNumeric()) return n->asString();
        if (n->isArray()) {   // 短数组显示紧凑 JSON（如 trusted_proxies）
            std::string s = Json::writeString(Json::StreamWriterBuilder(), *n);
            while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
            return s.size() <= 120 ? s : "";
        }
        return "";  // 对象不在备注里显示
    };
    auto esc = [](std::string s) {  // SQL 单引号转义
        for (size_t i = 0; (i = s.find('\'', i)) != std::string::npos; i += 2)
            s.replace(i, 1, "''");
        return s;
    };

    std::vector<std::string> out;
    out.reserve(sizeof(items) / sizeof(items[0]));
    for (const auto& it : items) {
        std::string cur = resolve(it.path);
        std::string remark = "覆盖 " + std::string(it.path) +
            (cur.empty() ? "（当前: 未设置）" : "（当前: " + cur + "）") +
            "，留空=跟随文件。" + it.hint;
        out.push_back(
            "INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)"
            " VALUES (" + std::to_string(it.id) + ",'" + it.name + "','sys.cfg." + it.path +
            "','','N','admin',NOW(),'" + esc(remark) + "')"
            " ON CONFLICT (config_key) DO UPDATE SET remark=EXCLUDED.remark");
    }
    return out;
}

std::vector<std::string> DatabaseInit::getInitDataSqls() {
    std::vector<std::string> sqls = {
        // =====================================================================
        // 0. 清理旧版本遗留的重复字典数据（旧代码每次重启都会追加）
        // =====================================================================
        R"(DELETE FROM sys_dict_data WHERE dict_code NOT IN (
            SELECT MIN(dict_code) FROM sys_dict_data GROUP BY dict_type, dict_value
        ))",

        // =====================================================================
        // 1. 部门初始数据 (与 java版本 完全一致)
        // =====================================================================
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (100,0,'0','若依科技',0,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (101,100,'0,100','深圳总公司',1,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (102,100,'0,100','长沙分公司',2,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (103,101,'0,100,101','研发部门',1,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (104,101,'0,100,101','市场部门',2,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (105,101,'0,100,101','测试部门',3,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (106,101,'0,100,101','财务部门',4,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (107,101,'0,100,101','运维部门',5,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (108,102,'0,100,102','市场部门',1,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",
        R"(INSERT INTO sys_dept (dept_id,parent_id,ancestors,dept_name,order_num,leader,phone,email,status,del_flag,create_by,create_time)
           VALUES (109,102,'0,100,102','财务部门',2,'若依','15888888888','ry@qq.com','0','0','admin',NOW()) ON CONFLICT (dept_id) DO NOTHING)",

        // =====================================================================
        // 2. 用户初始数据
        // =====================================================================
        R"(INSERT INTO sys_user (user_id,dept_id,user_name,nick_name,user_type,email,phonenumber,sex,avatar,password,status,del_flag,login_ip,login_date,create_by,create_time,remark)
           VALUES (1,103,'admin','若依','00','ry@163.com','15888888888','1','',
                   '$2a$10$7JB720yubVSZvUI0rEqK/.VqGOZTH.ulu33dHOiBE8ByOhJIrdAu2','0','0','127.0.0.1',NOW(),'admin',NOW(),'管理员')
           ON CONFLICT (user_id) DO NOTHING)",
        R"(INSERT INTO sys_user (user_id,dept_id,user_name,nick_name,user_type,email,phonenumber,sex,avatar,password,status,del_flag,login_ip,login_date,create_by,create_time,remark)
           VALUES (2,105,'ry','若依','00','ry@qq.com','15666666666','1','',
                   '$2a$10$7JB720yubVSZvUI0rEqK/.VqGOZTH.ulu33dHOiBE8ByOhJIrdAu2','0','0','127.0.0.1',NOW(),'admin',NOW(),'测试员')
           ON CONFLICT (user_id) DO NOTHING)",

        // =====================================================================
        // 3. 角色初始数据
        // =====================================================================
        R"(INSERT INTO sys_role (role_id,role_name,role_key,role_sort,data_scope,menu_check_strictly,dept_check_strictly,status,del_flag,create_by,create_time,remark)
           VALUES (1,'超级管理员','admin',1,'1',TRUE,TRUE,'0','0','admin',NOW(),'超级管理员') ON CONFLICT (role_id) DO NOTHING)",
        R"(INSERT INTO sys_role (role_id,role_name,role_key,role_sort,data_scope,menu_check_strictly,dept_check_strictly,status,del_flag,create_by,create_time,remark)
           VALUES (2,'普通角色','common',2,'2',TRUE,TRUE,'0','0','admin',NOW(),'普通角色') ON CONFLICT (role_id) DO NOTHING)",

        // =====================================================================
        // 4. 菜单初始数据 — 一级菜单
        // =====================================================================
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1,'系统管理',0,1,'system',NULL,'','1','0','M','0','0','','system','admin',NOW(),'系统管理目录') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (2,'系统监控',0,2,'monitor',NULL,'','1','0','M','0','0','','monitor','admin',NOW(),'系统监控目录') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3,'系统工具',0,3,'tool',NULL,'','1','0','M','0','0','','tool','admin',NOW(),'系统工具目录') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (4,'若依官网',0,4,'http://ruoyi.vip','InnerLink','','0','0','C','0','0','','guide','admin',NOW(),'若依官网地址') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_type='C', component='InnerLink', is_frame='0'
           WHERE menu_id=4)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (2000,'AI智能助手',0,5,'http://localhost:5001','InnerLink','','0','0','C','0','0','','robot','admin',NOW(),'AI聊天助手') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_type='C', component='InnerLink', is_frame='0', path='http://localhost:5001'
           WHERE menu_id=2000)",

        // AI 会话（远程 fallback chain：图灵机器人 + 讯飞星火 Lite），与 AI智能助手同级
        // 后端路由 /ai/page 提供自包含 HTML 聊天 UI，POST /ai/chat 走 fallback 链
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (2100,'AI会话',0,6,'http://localhost:18080/ai/page','InnerLink','','0','0','C','0','0','','cascader','admin',NOW(),'远程 AI 助手（图灵机器人 + 讯飞星火 fallback）') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_type='C', component='InnerLink', is_frame='0', path='http://localhost:18080/ai/page'
           WHERE menu_id=2100)",

        // HTTPS/SSL 配置页（顶级内嵌，与 AI智能助手同级，才能正确触发 InnerLink 路由）
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1100,'HTTPS配置',0,7,'http://localhost:18080/ssl-config','InnerLink','','0','0','C','0','0','system:ssl:query','lock','admin',NOW(),'SSL/HTTPS证书配置') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_name='HTTPS配置',parent_id=0,order_num=7,
           path='http://localhost:18080/ssl-config',component='InnerLink',is_frame='0',
           menu_type='C',perms='system:ssl:query',icon='lock'
           WHERE menu_id=1100)",

        // 二级菜单
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (100,'用户管理',1,1,'user','system/user/index','','1','0','C','0','0','system:user:list','user','admin',NOW(),'用户管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (101,'角色管理',1,2,'role','system/role/index','','1','0','C','0','0','system:role:list','peoples','admin',NOW(),'角色管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (102,'菜单管理',1,3,'menu','system/menu/index','','1','0','C','0','0','system:menu:list','tree-table','admin',NOW(),'菜单管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (103,'部门管理',1,4,'dept','system/dept/index','','1','0','C','0','0','system:dept:list','tree','admin',NOW(),'部门管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (104,'岗位管理',1,5,'post','system/post/index','','1','0','C','0','0','system:post:list','post','admin',NOW(),'岗位管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (105,'字典管理',1,6,'dict','system/dict/index','','1','0','C','0','0','system:dict:list','dict','admin',NOW(),'字典管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (106,'参数设置',1,7,'config','system/config/index','','1','0','C','0','0','system:config:list','edit','admin',NOW(),'参数设置菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (107,'通知公告',1,8,'notice','system/notice/index','','1','0','C','0','0','system:notice:list','message','admin',NOW(),'通知公告菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (140,'OA协同',1,9,'oa','','','1','0','M','0','0','','peoples','admin',NOW(),'轻量OA目录') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (141,'审批中心',140,1,'approval','oa/approval/index','','1','0','C','0','0','oa:approval:list','form','admin',NOW(),'审批中心菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (142,'会议室预约',140,2,'meeting','oa/meeting/index','','1','0','C','0','0','oa:meeting:list','date','admin',NOW(),'会议室预约菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (143,'知识库',140,3,'knowledge','oa/knowledge/index','','1','0','C','0','0','oa:knowledge:list','documentation','admin',NOW(),'知识库菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (144,'OA看板',140,4,'dashboard','oa/dashboard/index','','1','0','C','0','0','oa:dashboard:view','dashboard','admin',NOW(),'OA看板菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (145,'车辆管理',140,5,'vehicle','oa/vehicle/index','','1','0','C','0','0','oa:vehicle:list','car','admin',NOW(),'公务车辆管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (146,'用车申请',140,6,'vehicleUsage','oa/vehicleUsage/index','','1','0','C','0','0','oa:vehicle:usage','visa','admin',NOW(),'用车申请菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (147,'资产借用',140,7,'assetBorrow','oa/assetBorrow/index','','1','0','C','0','0','oa:asset:borrow','shopping','admin',NOW(),'资产借用菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (2001,'邮件发件箱',1,10,'emailConfig','system/emailConfig','','1','0','C','1','0','system:emailConfig:query','email','admin',NOW(),'邮件发件箱配置') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (2002,'查询',2001,1,'','','','1','0','F','0','0','system:emailConfig:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (2003,'修改',2001,2,'','','','1','0','F','0','0','system:emailConfig:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (108,'日志管理',1,10,'log','','','1','0','M','0','0','','log','admin',NOW(),'日志管理菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (109,'在线用户',2,1,'online','monitor/online/index','','1','0','C','0','0','monitor:online:list','online','admin',NOW(),'在线用户菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (110,'定时任务',2,2,'job','monitor/job/index','','1','0','C','0','0','monitor:job:list','job','admin',NOW(),'定时任务菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (111,'数据监控',2,3,'druid','monitor/druid/index','','1','0','C','0','0','monitor:druid:list','druid','admin',NOW(),'数据监控菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (112,'服务监控',2,4,'server','monitor/server/index','','1','0','C','0','0','monitor:server:list','server','admin',NOW(),'服务监控菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (113,'缓存监控',2,5,'cache','monitor/cache/index','','1','0','C','0','0','monitor:cache:list','redis','admin',NOW(),'缓存监控菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (114,'缓存列表',2,6,'cacheList','monitor/cache/list','','1','0','C','0','0','monitor:cache:list','redis-list','admin',NOW(),'缓存列表菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (119,'运维面板',2,7,'ops','monitor/ops/index','','1','0','C','0','0','monitor:ops:overview','monitor','admin',NOW(),'系统运维面板') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3150,'运维查询',119,1,'','','','1','0','F','0','0','monitor:ops:overview','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3151,'热重载',119,2,'','','','1','0','F','0','0','monitor:ops:reload','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3152,'重启服务',119,3,'','','','1','0','F','0','0','monitor:ops:restart','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (115,'表单构建',3,1,'build','tool/build/index','','1','0','C','0','0','tool:build:list','build','admin',NOW(),'表单构建菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (116,'代码生成',3,2,'gen','tool/gen/index','','1','0','C','0','0','tool:gen:list','code','admin',NOW(),'代码生成菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (117,'系统接口',3,3,'swagger','tool/swagger/index','','1','0','C','0','0','tool:swagger:list','swagger','admin',NOW(),'系统接口菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (118,'网站信息查询',3,4,'websiteInfo','tool/websiteInfo/index','','1','0','C','0','0','tool:websiteInfo:query','search','admin',NOW(),'查询网站IP/标题/图标等基础信息') ON CONFLICT (menu_id) DO NOTHING)",

        // 三级菜单 — 操作日志 / 登录日志
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (500,'操作日志',108,1,'operlog','monitor/operlog/index','','1','0','C','0','0','monitor:operlog:list','form','admin',NOW(),'操作日志菜单') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (501,'登录日志',108,2,'logininfor','monitor/logininfor/index','','1','0','C','0','0','monitor:logininfor:list','logininfor','admin',NOW(),'登录日志菜单') ON CONFLICT (menu_id) DO NOTHING)",

        // 用户管理按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1000,'用户查询',100,1,'','','','1','0','F','0','0','system:user:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1001,'用户新增',100,2,'','','','1','0','F','0','0','system:user:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1002,'用户修改',100,3,'','','','1','0','F','0','0','system:user:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1003,'用户删除',100,4,'','','','1','0','F','0','0','system:user:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1004,'用户导出',100,5,'','','','1','0','F','0','0','system:user:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1005,'用户导入',100,6,'','','','1','0','F','0','0','system:user:import','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1006,'重置密码',100,7,'','','','1','0','F','0','0','system:user:resetPwd','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 角色管理按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1007,'角色查询',101,1,'','','','1','0','F','0','0','system:role:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1008,'角色新增',101,2,'','','','1','0','F','0','0','system:role:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1009,'角色修改',101,3,'','','','1','0','F','0','0','system:role:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1010,'角色删除',101,4,'','','','1','0','F','0','0','system:role:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1011,'角色导出',101,5,'','','','1','0','F','0','0','system:role:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 菜单管理按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1012,'菜单查询',102,1,'','','','1','0','F','0','0','system:menu:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1013,'菜单新增',102,2,'','','','1','0','F','0','0','system:menu:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1014,'菜单修改',102,3,'','','','1','0','F','0','0','system:menu:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1015,'菜单删除',102,4,'','','','1','0','F','0','0','system:menu:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 部门管理按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1016,'部门查询',103,1,'','','','1','0','F','0','0','system:dept:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1017,'部门新增',103,2,'','','','1','0','F','0','0','system:dept:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1018,'部门修改',103,3,'','','','1','0','F','0','0','system:dept:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1019,'部门删除',103,4,'','','','1','0','F','0','0','system:dept:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 岗位管理按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1020,'岗位查询',104,1,'','','','1','0','F','0','0','system:post:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1021,'岗位新增',104,2,'','','','1','0','F','0','0','system:post:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1022,'岗位修改',104,3,'','','','1','0','F','0','0','system:post:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1023,'岗位删除',104,4,'','','','1','0','F','0','0','system:post:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1024,'岗位导出',104,5,'','','','1','0','F','0','0','system:post:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 字典管理按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1025,'字典查询',105,1,'#','','','1','0','F','0','0','system:dict:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1026,'字典新增',105,2,'#','','','1','0','F','0','0','system:dict:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1027,'字典修改',105,3,'#','','','1','0','F','0','0','system:dict:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1028,'字典删除',105,4,'#','','','1','0','F','0','0','system:dict:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1029,'字典导出',105,5,'#','','','1','0','F','0','0','system:dict:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 参数设置按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1030,'参数查询',106,1,'#','','','1','0','F','0','0','system:config:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1031,'参数新增',106,2,'#','','','1','0','F','0','0','system:config:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1032,'参数修改',106,3,'#','','','1','0','F','0','0','system:config:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1033,'参数删除',106,4,'#','','','1','0','F','0','0','system:config:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1034,'参数导出',106,5,'#','','','1','0','F','0','0','system:config:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 通知公告按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1035,'公告查询',107,1,'#','','','1','0','F','0','0','system:notice:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1036,'公告新增',107,2,'#','','','1','0','F','0','0','system:notice:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1037,'公告修改',107,3,'#','','','1','0','F','0','0','system:notice:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1038,'公告删除',107,4,'#','','','1','0','F','0','0','system:notice:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 操作日志按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1039,'操作查询',500,1,'#','','','1','0','F','0','0','monitor:operlog:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1040,'操作删除',500,2,'#','','','1','0','F','0','0','monitor:operlog:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1041,'日志导出',500,3,'#','','','1','0','F','0','0','monitor:operlog:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 登录日志按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1042,'登录查询',501,1,'#','','','1','0','F','0','0','monitor:logininfor:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1043,'登录删除',501,2,'#','','','1','0','F','0','0','monitor:logininfor:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1044,'日志导出',501,3,'#','','','1','0','F','0','0','monitor:logininfor:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1045,'账户解锁',501,4,'#','','','1','0','F','0','0','monitor:logininfor:unlock','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 在线用户按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1046,'在线查询',109,1,'#','','','1','0','F','0','0','monitor:online:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1047,'批量强退',109,2,'#','','','1','0','F','0','0','monitor:online:batchLogout','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1048,'单条强退',109,3,'#','','','1','0','F','0','0','monitor:online:forceLogout','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 定时任务按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1049,'任务查询',110,1,'#','','','1','0','F','0','0','monitor:job:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1050,'任务新增',110,2,'#','','','1','0','F','0','0','monitor:job:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1051,'任务修改',110,3,'#','','','1','0','F','0','0','monitor:job:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1052,'任务删除',110,4,'#','','','1','0','F','0','0','monitor:job:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1053,'状态修改',110,5,'#','','','1','0','F','0','0','monitor:job:changeStatus','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1054,'任务导出',110,6,'#','','','1','0','F','0','0','monitor:job:export','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // 代码生成按钮
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1055,'生成查询',116,1,'#','','','1','0','F','0','0','tool:gen:query','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1056,'生成修改',116,2,'#','','','1','0','F','0','0','tool:gen:edit','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1057,'生成删除',116,3,'#','','','1','0','F','0','0','tool:gen:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1058,'导入代码',116,4,'#','','','1','0','F','0','0','tool:gen:import','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1059,'预览代码',116,5,'#','','','1','0','F','0','0','tool:gen:preview','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (1060,'生成代码',116,6,'#','','','1','0','F','0','0','tool:gen:code','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // =====================================================================
        // 4-ext. 国密算法菜单（挂在 系统工具=3 下）
        // =====================================================================
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3000,'国密算法',3,5,'gm','tool/gm/index','','1','0','C','0','0','tool:gm:use','lock','admin',NOW(),'SM2/SM3/SM4 国密算法工具') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3001,'SM3哈希',3000,1,'#','','','1','0','F','0','0','tool:gm:sm3','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3002,'SM4加解密',3000,2,'#','','','1','0','F','0','0','tool:gm:sm4','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (3003,'SM2签名',3000,3,'#','','','1','0','F','0','0','tool:gm:sm2','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // =====================================================================
        // 4-ext. AI推理目录（一级菜单）
        // =====================================================================
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (4000,'AI推理',0,8,'ai',NULL,'','1','0','M','0','0','','robot','admin',NOW(),'AI推理目录') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (4001,'ONNX推理',4000,1,'onnx','ai/onnx/index','','1','0','C','0','0','ai:onnx:use','component','admin',NOW(),'ONNX Runtime 模型推理') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (4002,'加载模型',4001,1,'#','','','1','0','F','0','0','ai:onnx:load','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (4003,'执行推理',4001,2,'#','','','1','0','F','0','0','ai:onnx:infer','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // =====================================================================
        // 4-ext. IoT设备目录（一级菜单）
        // =====================================================================
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (5000,'IoT设备',0,9,'iot',NULL,'','1','0','M','0','0','','guide','admin',NOW(),'IoT设备管理目录') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (5001,'Modbus设备',5000,1,'device','iot/device/index','','1','0','C','0','0','iot:device:list','monitor','admin',NOW(),'Modbus TCP 设备管理') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (5002,'注册设备',5001,1,'#','','','1','0','F','0','0','iot:device:add','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (5003,'删除设备',5001,2,'#','','','1','0','F','0','0','iot:device:remove','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (5004,'读取数据',5001,3,'#','','','1','0','F','0','0','iot:modbus:read','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (5005,'写入数据',5001,4,'#','','','1','0','F','0','0','iot:modbus:write','#','admin',NOW(),'') ON CONFLICT (menu_id) DO NOTHING)",

        // =====================================================================
        // 5. 用户-角色关联
        // =====================================================================
        R"(INSERT INTO sys_user_role (user_id,role_id) VALUES (1,1) ON CONFLICT DO NOTHING)",
        R"(INSERT INTO sys_user_role (user_id,role_id) VALUES (2,2) ON CONFLICT DO NOTHING)",

        // =====================================================================
        // 6. 角色-菜单关联（role_id=2 普通角色 拥有所有菜单权限）
        // =====================================================================
        R"(INSERT INTO sys_role_menu (role_id,menu_id) VALUES
           (2,1),(2,2),(2,3),(2,4),
           (2,100),(2,101),(2,102),(2,103),(2,104),(2,105),(2,106),(2,107),(2,108),
           (2,109),(2,110),(2,111),(2,112),(2,113),(2,114),(2,115),(2,116),(2,117),(2,118),
           (2,500),(2,501),
           (2,1000),(2,1001),(2,1002),(2,1003),(2,1004),(2,1005),(2,1006),
           (2,1007),(2,1008),(2,1009),(2,1010),(2,1011),
           (2,1012),(2,1013),(2,1014),(2,1015),
           (2,1016),(2,1017),(2,1018),(2,1019),
           (2,1020),(2,1021),(2,1022),(2,1023),(2,1024),
           (2,1025),(2,1026),(2,1027),(2,1028),(2,1029),
           (2,1030),(2,1031),(2,1032),(2,1033),(2,1034),
           (2,1035),(2,1036),(2,1037),(2,1038),
           (2,1039),(2,1040),(2,1041),
           (2,1042),(2,1043),(2,1044),(2,1045),
           (2,1046),(2,1047),(2,1048),
           (2,1049),(2,1050),(2,1051),(2,1052),(2,1053),(2,1054),
           (2,1055),(2,1056),(2,1057),(2,1058),(2,1059),(2,1060),
           (2,3000),(2,3001),(2,3002),(2,3003),
           (2,4000),(2,4001),(2,4002),(2,4003),
           (2,5000),(2,5001),(2,5002),(2,5003),(2,5004),(2,5005)
           ON CONFLICT DO NOTHING)",

        // =====================================================================
        // 7. 角色-部门关联
        // =====================================================================
        R"(INSERT INTO sys_role_dept (role_id,dept_id) VALUES (2,100) ON CONFLICT DO NOTHING)",
        R"(INSERT INTO sys_role_dept (role_id,dept_id) VALUES (2,101) ON CONFLICT DO NOTHING)",
        R"(INSERT INTO sys_role_dept (role_id,dept_id) VALUES (2,105) ON CONFLICT DO NOTHING)",

        // =====================================================================
        // 8. 用户-岗位关联
        // =====================================================================
        R"(INSERT INTO sys_user_post (user_id,post_id) VALUES (1,1) ON CONFLICT DO NOTHING)",
        R"(INSERT INTO sys_user_post (user_id,post_id) VALUES (2,2) ON CONFLICT DO NOTHING)",

        // =====================================================================
        // 9. 岗位初始数据
        // =====================================================================
        R"(INSERT INTO sys_post (post_id,post_code,post_name,post_sort,status,create_by,create_time)
           VALUES (1,'ceo','董事长',1,'0','admin',NOW()) ON CONFLICT (post_id) DO NOTHING)",
        R"(INSERT INTO sys_post (post_id,post_code,post_name,post_sort,status,create_by,create_time)
           VALUES (2,'se','项目经理',2,'0','admin',NOW()) ON CONFLICT (post_id) DO NOTHING)",
        R"(INSERT INTO sys_post (post_id,post_code,post_name,post_sort,status,create_by,create_time)
           VALUES (3,'hr','人力资源',3,'0','admin',NOW()) ON CONFLICT (post_id) DO NOTHING)",
        R"(INSERT INTO sys_post (post_id,post_code,post_name,post_sort,status,create_by,create_time)
           VALUES (4,'user','普通员工',4,'0','admin',NOW()) ON CONFLICT (post_id) DO NOTHING)",

        // =====================================================================
        // 10. 参数配置
        // =====================================================================
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (1,'主框架页-默认皮肤样式名称','sys.index.skinName','skin-blue','Y','admin',NOW(),'蓝色 skin-blue、绿色 skin-green、紫色 skin-purple、红色 skin-red、黄色 skin-yellow')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (2,'用户管理-账号初始密码','sys.user.initPassword','123456','Y','admin',NOW(),'初始化密码 123456')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (3,'主框架页-侧边栏主题','sys.index.sideTheme','theme-dark','Y','admin',NOW(),'深色主题theme-dark，浅色主题theme-light')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (4,'账号自助-验证码开关','sys.account.captchaEnabled','true','Y','admin',NOW(),'是否开启验证码功能（true开启，false关闭）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (5,'账号自助-是否开启用户注册功能','sys.account.registerUser','false','Y','admin',NOW(),'是否开启注册用户功能（true开启，false关闭）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (6,'用户登录-黑名单列表','sys.login.blackIPList','','Y','admin',NOW(),'设置登录IP黑名单限制，多个匹配项以;分隔，支持匹配（*通配、网段）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (7,'账号自助-注册用户默认角色','sys.account.initRoleId','','Y','admin',NOW(),'注册用户自动分配的角色ID，留空则不分配角色')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (12,'随机视频-是否启用','sys.video.enabled','true','Y','admin',NOW(),'是否开启随机视频功能（true=开启，false=关闭）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (13,'账号自助-忘记密码开关','sys.account.forgotPwdEnabled','true','Y','admin',NOW(),'是否开启忘记密码功能（true=开启，false=关闭）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (20,'子进程-KoboldCpp AI引擎','sys.subprocess.koboldcpp','false','N','admin',NOW(),'true=启动本地AI子进程，false=自动关闭（路径在config.json的koboldcpp节）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (21,'子进程-外部Nginx反代','sys.subprocess.nginx','false','N','admin',NOW(),'外部nginx.exe/sbin子进程版（区别于嵌入式nginx_embedded.enabled）。true=启动，false=关闭（路径在config.json的nginx节）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (22,'子进程-DDNS-go动态域名','sys.subprocess.ddns','false','N','admin',NOW(),'true=启动DDNS-go子进程，false=自动关闭（路径在config.json的ddns节）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(DELETE FROM sys_config WHERE config_key='sys.subprocess.vault')",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (23,'随机视频-功能开关','sys.video.enabled','true','Y','admin',NOW(),'true=开启随机视频功能，false=关闭')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_id,config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES (24,'随机视频-API地址','sys.video.api','https://api.pearktrue.cn/api/video/','N','admin',NOW(),'随机视频外部API，需返回JSON含url/src/data字段')
           ON CONFLICT (config_key) DO NOTHING)",
        // 不写死 config_id：老库自增 id 可能已占用，主键冲突会让 INSERT 静默失败；仅靠 config_key 去重
        // 先把序列推到当前最大 id，防 nextval 撞号（SQLite 转换会自动跳过 setval）
        "SELECT setval('sys_config_config_id_seq', GREATEST((SELECT COALESCE(MAX(config_id),1) FROM sys_config), 1))",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('行为验证码-功能开关','sys.captcha.behavioral.enabled','','N','admin',NOW(),'true=启用滑块/旋转行为验证码，false=强制关闭；留空=跟随config.json。出图默认走本地原生实现；server_addr 填 native 跳过外部服务探测')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('行为验证码-类型','sys.captcha.behavioral.type','slide','N','admin',NOW(),'slide=滑块拼图，rotate=旋转角度，click=文字点选，random=每次随机；均校验拖动/点击轨迹')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('行为验证码-无感验证','sys.captcha.behavioral.invisible','false','N','admin',NOW(),'true=先按鼠标/键盘行为评分，达标免挑战直接登录，不达标再弹验证码；同IP 10分钟最多5次免挑战')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('行为验证码-严格模式','sys.captcha.behavioral.strict','false','N','admin',NOW(),'true=行为验证码开启时拒绝传统GIF验证码（防绕过，官方原版前端将无法登录）；false=两者都接受（兼容官方前端）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('行为验证码-无感阈值','sys.captcha.behavioral.invisible_score','70','N','admin',NOW(),'0~100，行为评分≥该值免挑战；越高越严格，建议 60~85')
           ON CONFLICT (config_key) DO NOTHING)",
        // 接口文档白名单（/swagger-ui、/api-docs、/v*/api-docs；默认关闭=完全开放）
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('接口文档-白名单开关','sys.apidoc.enabled','false','N','admin',NOW(),'true=启用IP白名单限制接口文档访问，false=完全开放（默认）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('接口文档-IP白名单','sys.apidoc.allow_ips','127.0.0.1,::1','N','admin',NOW(),'允许访问接口文档的IP/CIDR，逗号分隔；示例: 127.0.0.1,::1,192.168.0.0/24')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('接口文档-拒绝响应码','sys.apidoc.deny_404','true','N','admin',NOW(),'true=未授权返回404隐藏文档存在（默认），false=返回403')
           ON CONFLICT (config_key) DO NOTHING)",
        // 国际化 i18n（后端消息包 /common/i18n）
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('国际化-功能开关','sys.i18n.enabled','true','N','admin',NOW(),'true=启用后端国际化（/common/i18n 返回语言包），false=关闭')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('国际化-默认语言','sys.i18n.default_lang','zh-CN','N','admin',NOW(),'默认语言：zh-CN 或 en-US；请求可用 lang 参数或 Accept-Language 头覆盖')
           ON CONFLICT (config_key) DO NOTHING)",
        // 多租户（sys_tenant + sys_user.tenant_id）
        R"(INSERT INTO sys_config (config_name,config_key,config_value,config_type,create_by,create_time,remark)
           VALUES ('多租户-功能开关','sys.tenant.enabled','false','N','admin',NOW(),'true=启用租户硬隔离（业务表需含 tenant_id 列），false=关闭（默认）')
           ON CONFLICT (config_key) DO NOTHING)",
        R"(INSERT INTO sys_tenant (tenant_id,tenant_name,contact_name,contact_phone,status,remark,create_time)
           VALUES (1,'默认租户','','','0','系统默认租户',NOW())
           ON CONFLICT (tenant_id) DO NOTHING)",


        // =====================================================================
        // 11. 字典类型
        // =====================================================================
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (1,'用户性别','sys_user_sex','0','admin',NOW(),'用户性别列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (2,'菜单状态','sys_show_hide','0','admin',NOW(),'菜单状态列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (3,'系统开关','sys_normal_disable','0','admin',NOW(),'系统开关列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (4,'任务状态','sys_job_status','0','admin',NOW(),'任务状态列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (5,'任务分组','sys_job_group','0','admin',NOW(),'任务分组列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (6,'系统是否','sys_yes_no','0','admin',NOW(),'系统是否列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (7,'通知类型','sys_notice_type','0','admin',NOW(),'通知类型列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (8,'通知状态','sys_notice_status','0','admin',NOW(),'通知状态列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (9,'操作类型','sys_oper_type','0','admin',NOW(),'操作类型列表') ON CONFLICT (dict_type) DO NOTHING)",
        R"(INSERT INTO sys_dict_type (dict_id,dict_name,dict_type,status,create_by,create_time,remark)
           VALUES (10,'系统状态','sys_common_status','0','admin',NOW(),'登录状态列表') ON CONFLICT (dict_type) DO NOTHING)",

        // =====================================================================
        // 12. 字典数据 (与java版本  完全一致，包含全部29条)
        // =====================================================================
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (1,1,'男','0','sys_user_sex','','','Y','0','admin',NOW(),'性别男') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (2,2,'女','1','sys_user_sex','','','N','0','admin',NOW(),'性别女') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (3,3,'未知','2','sys_user_sex','','','N','0','admin',NOW(),'性别未知') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (4,1,'显示','0','sys_show_hide','','primary','Y','0','admin',NOW(),'显示菜单') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (5,2,'隐藏','1','sys_show_hide','','danger','N','0','admin',NOW(),'隐藏菜单') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (6,1,'正常','0','sys_normal_disable','','primary','Y','0','admin',NOW(),'正常状态') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (7,2,'停用','1','sys_normal_disable','','danger','N','0','admin',NOW(),'停用状态') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (8,1,'正常','0','sys_job_status','','primary','Y','0','admin',NOW(),'正常状态') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (9,2,'暂停','1','sys_job_status','','danger','N','0','admin',NOW(),'停用状态') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (10,1,'默认','DEFAULT','sys_job_group','','','Y','0','admin',NOW(),'默认分组') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (11,2,'系统','SYSTEM','sys_job_group','','','N','0','admin',NOW(),'系统分组') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (12,1,'是','Y','sys_yes_no','','primary','Y','0','admin',NOW(),'系统默认是') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (13,2,'否','N','sys_yes_no','','danger','N','0','admin',NOW(),'系统默认否') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (14,1,'通知','1','sys_notice_type','','warning','Y','0','admin',NOW(),'通知') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (15,2,'公告','2','sys_notice_type','','success','N','0','admin',NOW(),'公告') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (16,1,'正常','0','sys_notice_status','','primary','Y','0','admin',NOW(),'正常状态') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (17,2,'关闭','1','sys_notice_status','','danger','N','0','admin',NOW(),'关闭状态') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (18,99,'其他','0','sys_oper_type','','info','N','0','admin',NOW(),'其他操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (19,1,'新增','1','sys_oper_type','','info','N','0','admin',NOW(),'新增操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (20,2,'修改','2','sys_oper_type','','info','N','0','admin',NOW(),'修改操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (21,3,'删除','3','sys_oper_type','','danger','N','0','admin',NOW(),'删除操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (22,4,'授权','4','sys_oper_type','','primary','N','0','admin',NOW(),'授权操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (23,5,'导出','5','sys_oper_type','','warning','N','0','admin',NOW(),'导出操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (24,6,'导入','6','sys_oper_type','','warning','N','0','admin',NOW(),'导入操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (25,7,'强退','7','sys_oper_type','','danger','N','0','admin',NOW(),'强退操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (26,8,'生成代码','8','sys_oper_type','','warning','N','0','admin',NOW(),'生成操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (27,9,'清空数据','9','sys_oper_type','','danger','N','0','admin',NOW(),'清空操作') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (28,1,'成功','0','sys_common_status','','primary','N','0','admin',NOW(),'正常状态') ON CONFLICT (dict_code) DO NOTHING)",
        R"(INSERT INTO sys_dict_data (dict_code,dict_sort,dict_label,dict_value,dict_type,css_class,list_class,is_default,status,create_by,create_time,remark)
           VALUES (29,2,'失败','1','sys_common_status','','danger','N','0','admin',NOW(),'停用状态') ON CONFLICT (dict_code) DO NOTHING)",

        // =====================================================================
        // 13. 通知公告初始数据
        // =====================================================================
        R"(INSERT INTO sys_notice (notice_id,notice_title,notice_type,notice_content,status,create_by,create_time,remark)
           VALUES (1,'温馨提醒：2018-07-01 若依新版本发布啦','2','新版本内容','0','admin',NOW(),'管理员') ON CONFLICT (notice_id) DO NOTHING)",
        R"(INSERT INTO sys_notice (notice_id,notice_title,notice_type,notice_content,status,create_by,create_time,remark)
           VALUES (2,'维护通知：2018-07-01 若依系统凌晨维护','1','维护内容','0','admin',NOW(),'管理员') ON CONFLICT (notice_id) DO NOTHING)",

        // =====================================================================
        // 14. 定时任务初始数据
        // =====================================================================
        R"(INSERT INTO sys_job (job_id,job_name,job_group,invoke_target,cron_expression,misfire_policy,concurrent,status,create_by,create_time)
           VALUES (1,'系统默认（无参）','DEFAULT','ryTask.RyNoParams','0/10 * * * * ?','3','1','1','admin',NOW()) ON CONFLICT (job_id) DO NOTHING)",
        R"(INSERT INTO sys_job (job_id,job_name,job_group,invoke_target,cron_expression,misfire_policy,concurrent,status,create_by,create_time)
           VALUES (2,'系统默认（有参）','DEFAULT','ryTask.RyParams(''ry'')','0/15 * * * * ?','3','1','1','admin',NOW()) ON CONFLICT (job_id) DO NOTHING)",
        R"(INSERT INTO sys_job (job_id,job_name,job_group,invoke_target,cron_expression,misfire_policy,concurrent,status,create_by,create_time)
           VALUES (3,'系统默认（多参）','DEFAULT','ryTask.RyMultipleParams(''ry'', true, 2000L, 316.50D, 100)','0/20 * * * * ?','3','1','1','admin',NOW()) ON CONFLICT (job_id) DO NOTHING)",
        R"(INSERT INTO sys_job (job_id,job_name,job_group,invoke_target,cron_expression,misfire_policy,concurrent,status,create_by,create_time)
           VALUES (4,'OA审批超时转交巡检','DEFAULT','oaTask.approvalTimeoutTransfer','0 0/10 * * * ?','3','1','0','admin',NOW()) ON CONFLICT (job_id) DO NOTHING)",
        R"(INSERT INTO sys_job (job_id,job_name,job_group,invoke_target,cron_expression,misfire_policy,concurrent,status,create_by,create_time)
           VALUES (5,'OA资产逾期提醒巡检','DEFAULT','oaTask.assetOverdueReminder','0 0 9 * * ?','3','1','0','admin',NOW()) ON CONFLICT (job_id) DO NOTHING)",

        // =====================================================================
        // 14.1 OA 二阶段初始化数据
        // =====================================================================
        R"(INSERT INTO oa_approval_template (id,name,approval_type,form_schema,status,create_by,create_time)
           VALUES (1,'通用费用审批','expense','{"fields":[{"name":"amount","label":"金额","type":"number"},{"name":"reason","label":"事由","type":"textarea"}]}','active','admin',NOW()) ON CONFLICT (id) DO NOTHING)",
        R"(INSERT INTO oa_approval_template (id,name,approval_type,form_schema,status,create_by,create_time)
           VALUES (2,'用车审批','vehicle','{"fields":[{"name":"destination","label":"目的地","type":"input"},{"name":"purpose","label":"用途","type":"textarea"}]}','active','admin',NOW()) ON CONFLICT (id) DO NOTHING)",
        R"(INSERT INTO oa_workflow_node (id,workflow_id,node_order,node_name,reviewer_id,reviewer_name,timeout_hours,node_type,create_time)
           VALUES (1,1,1,'部门负责人审批',1,'admin',24,'approval',NOW()) ON CONFLICT (id) DO NOTHING)",
        R"(INSERT INTO oa_workflow_node (id,workflow_id,node_order,node_name,reviewer_id,reviewer_name,timeout_hours,node_type,create_time)
           VALUES (2,1,2,'财务审批',1,'admin',24,'approval',NOW()) ON CONFLICT (id) DO NOTHING)",
        R"(INSERT INTO oa_meeting_room (id,room_name,capacity,location,manager_id,manager_name,equipment,status,create_by,create_time)
           VALUES (1,'一号会议室',12,'A栋3楼',1,'admin','["投影仪","白板"]','enabled','admin',NOW()) ON CONFLICT (id) DO NOTHING)",
        R"(INSERT INTO oa_meeting_room (id,room_name,capacity,location,manager_id,manager_name,equipment,status,create_by,create_time)
           VALUES (2,'二号会议室',8,'A栋5楼',1,'admin','["电视","电话会议"]','enabled','admin',NOW()) ON CONFLICT (id) DO NOTHING)",
        R"(INSERT INTO oa_vehicle (id,plate_number,model,driver_name,driver_phone,status,remark,create_by,create_time)
           VALUES (1,'粤A-10001','别克GL8','张师傅','13800000001','available','商务接待车','admin',NOW()) ON CONFLICT (id) DO NOTHING)",
        R"(INSERT INTO oa_vehicle (id,plate_number,model,driver_name,driver_phone,status,remark,create_by,create_time)
           VALUES (2,'粤A-10002','比亚迪汉','李师傅','13800000002','available','行政通勤车','admin',NOW()) ON CONFLICT (id) DO NOTHING)",

        // =====================================================================
        // 15. 重置所有序列，避免手动插入 ID 后自增冲突
        // =====================================================================
        "SELECT setval('sys_dept_dept_id_seq', GREATEST((SELECT COALESCE(MAX(dept_id),1) FROM sys_dept), 1))",
        "SELECT setval('sys_user_user_id_seq', GREATEST((SELECT COALESCE(MAX(user_id),1) FROM sys_user), 1))",
        "SELECT setval('sys_role_role_id_seq', GREATEST((SELECT COALESCE(MAX(role_id),1) FROM sys_role), 1))",
        "SELECT setval('sys_menu_menu_id_seq', GREATEST((SELECT COALESCE(MAX(menu_id),1) FROM sys_menu), 1))",
        "SELECT setval('sys_post_post_id_seq', GREATEST((SELECT COALESCE(MAX(post_id),1) FROM sys_post), 1))",
        "SELECT setval('sys_config_config_id_seq', GREATEST((SELECT COALESCE(MAX(config_id),1) FROM sys_config), 1))",
        "SELECT setval('sys_dict_type_dict_id_seq', GREATEST((SELECT COALESCE(MAX(dict_id),1) FROM sys_dict_type), 1))",
        "SELECT setval('sys_dict_data_dict_code_seq', GREATEST((SELECT COALESCE(MAX(dict_code),1) FROM sys_dict_data), 1))",
        "SELECT setval('sys_notice_notice_id_seq', GREATEST((SELECT COALESCE(MAX(notice_id),1) FROM sys_notice), 1))",
        "SELECT setval('sys_job_job_id_seq', GREATEST((SELECT COALESCE(MAX(job_id),1) FROM sys_job), 1))",
        "SELECT setval('oa_approval_template_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_approval_template), 1))",
        "SELECT setval('oa_workflow_node_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_workflow_node), 1))",
        "SELECT setval('oa_meeting_room_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_meeting_room), 1))",
        "SELECT setval('oa_vehicle_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_vehicle), 1))",
        "SELECT setval('oa_vehicle_usage_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_vehicle_usage), 1))",
        "SELECT setval('oa_asset_borrow_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_asset_borrow), 1))",
        "SELECT setval('oa_knowledge_comment_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_knowledge_comment), 1))",
        "SELECT setval('oa_knowledge_like_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_knowledge_like), 1))",
        "SELECT setval('oa_knowledge_favorite_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM oa_knowledge_favorite), 1))",
        "SELECT setval('sys_mobile_device_id_seq', GREATEST((SELECT COALESCE(MAX(id),1) FROM sys_mobile_device), 1))",
        "SELECT setval('sys_oper_log_oper_id_seq', GREATEST((SELECT COALESCE(MAX(oper_id),1) FROM sys_oper_log), 1))",
        "SELECT setval('sys_logininfor_info_id_seq', GREATEST((SELECT COALESCE(MAX(info_id),1) FROM sys_logininfor), 1))",
        "SELECT setval('sys_job_log_job_log_id_seq', GREATEST((SELECT COALESCE(MAX(job_log_id),1) FROM sys_job_log), 1))",
        // schema patch: 已有数据库补加 config_key 唯一约束
        "DO $$ BEGIN IF NOT EXISTS (SELECT 1 FROM pg_constraint WHERE conname='sys_config_config_key_uq') THEN ALTER TABLE sys_config ADD CONSTRAINT sys_config_config_key_uq UNIQUE (config_key); END IF; END $$",
        // data patch: 重命名子进程参数显示名称
        "UPDATE sys_config SET config_name='子进程-DDNS动态域名' WHERE config_key='sys.subprocess.ddns' AND config_name LIKE '%DDNS-go%'",
        "UPDATE sys_config SET config_name='子进程-AI引擎' WHERE config_key='sys.subprocess.koboldcpp' AND config_name LIKE '%KoboldCpp%'",
        // data patch: 区分外部子进程 nginx 与嵌入式 nginx_embedded，避免前端混淆
        "UPDATE sys_config SET config_name='子进程-外部Nginx反代', "
        "remark='外部nginx.exe/sbin子进程版（区别于嵌入式nginx_embedded.enabled）。true=启动，false=关闭（路径在config.json的nginx节）' "
        "WHERE config_key='sys.subprocess.nginx'",

        // =====================================================================
        // v1.1 新增：系统日志查看器（InnerLink，顶级菜单）
        // =====================================================================
        // 走前端开发代理 /dev-api（VUE_APP_BASE_API），保证 iframe 与父窗口同源
        // 同源后 iframe 可读 parent.sessionStorage 中的 Admin-Token
        // 生产部署时管理员可在线编辑菜单 path 为对应环境的 API 前缀（如 /prod-api 或 /api）
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (120,'日志查看',0,9,'http://localhost:3000/dev-api/monitor/logfile/page','InnerLink','','0','0','C','0','0','monitor:logfile:view','log','admin',NOW(),'系统日志文件查看器') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_name='日志查看',parent_id=0,order_num=9,path='http://localhost:3000/dev-api/monitor/logfile/page',component='InnerLink',is_frame='0',menu_type='C',visible='0',status='0',perms='monitor:logfile:view',icon='log' WHERE menu_id=120)",

        // =====================================================================
        // v1.2.1 新增：3 个内嵌管理页（重启服务 / API Key / 通知渠道）
        // 全部走 /dev-api → 后端 HTML，与父窗口同源以读取 sessionStorage.Admin-Token
        // =====================================================================
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (130,'重启服务',0,10,'http://localhost:3000/dev-api/monitor/restart/page','InnerLink','','0','0','C','0','0','monitor:restart:view','refresh','admin',NOW(),'优雅停机管理页（依赖外部 watchdog 自动拉起）') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_name='重启服务',parent_id=0,order_num=10,path='http://localhost:3000/dev-api/monitor/restart/page',component='InnerLink',is_frame='0',menu_type='C',visible='0',status='0',perms='monitor:restart:view',icon='refresh' WHERE menu_id=130)",

        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (131,'API密钥',0,11,'http://localhost:3000/dev-api/system/apikey/page','InnerLink','','0','0','C','0','0','system:apikey:list','key','admin',NOW(),'API Key 管理（脚本/CI 鉴权）') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_name='API密钥',parent_id=0,order_num=11,path='http://localhost:3000/dev-api/system/apikey/page',component='InnerLink',is_frame='0',menu_type='C',visible='0',status='0',perms='system:apikey:list',icon='key' WHERE menu_id=131)",

        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (132,'通知渠道',0,12,'http://localhost:3000/dev-api/system/notify/channel/page','InnerLink','','0','0','C','0','0','system:notify:list','message','admin',NOW(),'钉钉/飞书/企业微信 webhook 渠道配置') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_name='通知渠道',parent_id=0,order_num=12,path='http://localhost:3000/dev-api/system/notify/channel/page',component='InnerLink',is_frame='0',menu_type='C',visible='0',status='0',perms='system:notify:list',icon='message' WHERE menu_id=132)",

        // data patch: menu_id=119 曾被旧版"重启服务"InnerLink 占用（与运维面板冲突），
        // 仅当仍是旧形态（重启服务+InnerLink）时恢复为运维面板，不覆盖用户自定义
        R"(UPDATE sys_menu SET menu_name='运维面板',parent_id=2,order_num=7,path='ops',
           component='monitor/ops/index',query='',is_frame='1',is_cache='0',menu_type='C',
           visible='0',status='0',perms='monitor:ops:overview',icon='monitor'
           WHERE menu_id=119 AND menu_name='重启服务' AND component='InnerLink')",

        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (133,'License授权',0,13,'http://localhost:3000/dev-api/api/license/page','InnerLink','','0','0','C','0','0','system:license:list','validCode','admin',NOW(),'License 授权 HTTP 服务（签发 + 心跳 + 列表）') ON CONFLICT (menu_id) DO NOTHING)",
        R"(UPDATE sys_menu SET menu_name='License授权',parent_id=0,order_num=13,path='http://localhost:3000/dev-api/api/license/page',component='InnerLink',is_frame='0',menu_type='C',visible='0',status='0',perms='system:license:list',icon='validCode' WHERE menu_id=133)",

        // 给 admin 角色（role_id=1）授权这 4 个新菜单（幂等，避免重复）
        R"(INSERT INTO sys_role_menu(role_id,menu_id) VALUES (1,130) ON CONFLICT DO NOTHING)",
        R"(INSERT INTO sys_role_menu(role_id,menu_id) VALUES (1,131) ON CONFLICT DO NOTHING)",
        R"(INSERT INTO sys_role_menu(role_id,menu_id) VALUES (1,132) ON CONFLICT DO NOTHING)",
        R"(INSERT INTO sys_role_menu(role_id,menu_id) VALUES (1,133) ON CONFLICT DO NOTHING)",

        // =====================================================================
        // v1.2 新增：TOTP 两步验证按钮（挂在个人中心下）
        // =====================================================================
        R"(INSERT INTO sys_menu (menu_id,menu_name,parent_id,order_num,path,component,query,is_frame,is_cache,menu_type,visible,status,perms,icon,create_by,create_time,remark) VALUES
           (121,'两步验证',1,10,'totp','','','1','0','F','1','0','system:totp:bind','lock','admin',NOW(),'TOTP两步验证绑定') ON CONFLICT (menu_id) DO NOTHING)",
    };

    // sys.cfg.* 覆盖层：动态读 config.json，备注带当前文件值
    for (auto& s : cfgOverrideSqls()) sqls.push_back(std::move(s));
    return sqls;
}

// ============================================================
// SQLite DDL & Init-data 翻译
// ============================================================

// --- 工具函数 ------------------------------------------------
static std::string sqNormWS(const std::string& s) {
    std::string r; r.reserve(s.size());
    bool sp = false;
    for (unsigned char c : s) {
        if (std::isspace(c)) { if (!sp) { r += ' '; sp = true; } }
        else { r += (char)c; sp = false; }
    }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r;
}

static std::string sqReplAll(std::string s, const std::string& f, const std::string& t) {
    size_t pos = 0;
    while ((pos = s.find(f, pos)) != std::string::npos) { s.replace(pos, f.size(), t); pos += t.size(); }
    return s;
}

// PG DDL → SQLite DDL
static std::string pgDdlToSqlite(const std::string& in) {
    // Skip PG anonymous DO $$ ... $$ blocks
    size_t i = 0;
    while (i < in.size() && std::isspace((unsigned char)in[i])) ++i;
    if (i + 2 <= in.size() &&
        std::toupper((unsigned char)in[i])   == 'D' &&
        std::toupper((unsigned char)in[i+1]) == 'O')
        return "";

    std::string s = sqNormWS(in);

    // Primary key types
    s = sqReplAll(s, "BIGSERIAL PRIMARY KEY", "INTEGER PRIMARY KEY AUTOINCREMENT");
    s = sqReplAll(s, "SERIAL PRIMARY KEY",    "INTEGER PRIMARY KEY AUTOINCREMENT");
    // Boolean defaults (specific before generic)
    s = sqReplAll(s, "BOOLEAN NOT NULL DEFAULT TRUE",  "INTEGER NOT NULL DEFAULT 1");
    s = sqReplAll(s, "BOOLEAN NOT NULL DEFAULT FALSE", "INTEGER NOT NULL DEFAULT 0");
    s = sqReplAll(s, "BOOLEAN", "INTEGER");

    // VARCHAR(n) / CHAR(n) → TEXT  (word-boundary safe)
    {
        std::string r; r.reserve(s.size());
        for (size_t j = 0; j < s.size(); ) {
            auto tryKw = [&](const char* kw) -> bool {
                size_t klen = std::strlen(kw);
                if (j + klen > s.size()) return false;
                if (j > 0 && std::isalnum((unsigned char)s[j-1])) return false;
                for (size_t k = 0; k < klen; ++k)
                    if (std::toupper((unsigned char)s[j+k]) != (unsigned char)kw[k]) return false;
                size_t p = j + klen;
                if (p >= s.size() || s[p] != '(') return false;
                while (p < s.size() && s[p] != ')') ++p;
                if (p < s.size()) ++p;
                r += "TEXT"; j = p; return true;
            };
            if (!tryKw("VARCHAR(") && !tryKw("CHAR("))
                r += s[j++];
        }
        s = r;
    }

    s = sqReplAll(s, "TIMESTAMP", "TEXT");
    s = sqReplAll(s, "BIGINT",    "INTEGER");
    s = sqReplAll(s, "DEFAULT NOW()", "DEFAULT (datetime('now'))");
    s = sqReplAll(s, "DEFAULT now()", "DEFAULT (datetime('now'))");

    // Standalone INT → INTEGER  (not part of INTEGER / CONSTRAINT / etc.)
    {
        std::string r; r.reserve(s.size());
        for (size_t j = 0; j < s.size(); ) {
            if (j + 3 <= s.size() &&
                std::toupper((unsigned char)s[j])   == 'I' &&
                std::toupper((unsigned char)s[j+1]) == 'N' &&
                std::toupper((unsigned char)s[j+2]) == 'T' &&
                (j == 0 || !std::isalpha((unsigned char)s[j-1])) &&
                (j+3 >= s.size() || !std::isalpha((unsigned char)s[j+3]))) {
                r += "INTEGER"; j += 3;
            } else r += s[j++];
        }
        s = r;
    }
    return s;
}

// PG init INSERT → SQLite init INSERT
static std::string pgInitToSqlite(const std::string& in) {
    std::string s = in;

    // INSERT INTO → INSERT OR IGNORE INTO
    {
        const std::string kw = "INSERT INTO ";
        size_t pos = s.find(kw);
        if (pos != std::string::npos)
            s = s.substr(0, pos) + "INSERT OR IGNORE INTO " + s.substr(pos + kw.size());
    }

    // Remove ON CONFLICT ... DO NOTHING (strip to end or ';')
    {
        std::string upper = s;
        for (auto& c : upper) c = (char)std::toupper((unsigned char)c);
        size_t pos = upper.rfind(" ON CONFLICT");
        if (pos != std::string::npos) {
            size_t semi = s.find(';', pos);
            s = s.substr(0, pos) + (semi != std::string::npos ? s.substr(semi) : "");
        }
    }

    // NOW() → datetime('now')  (case-insensitive)
    {
        std::string r; r.reserve(s.size());
        const char* kw = "NOW()"; const size_t klen = 5;
        for (size_t i = 0; i < s.size(); ) {
            bool match = (i + klen <= s.size());
            if (match) for (size_t j = 0; j < klen; ++j)
                if (std::toupper((unsigned char)s[i+j]) != (unsigned char)kw[j]) { match = false; break; }
            if (match) { r += "datetime('now')"; i += klen; }
            else r += s[i++];
        }
        s = r;
    }

    // TRUE → 1, FALSE → 0  (word boundary)
    for (auto [from, to] : std::initializer_list<std::pair<const char*, const char*>>{{"TRUE","1"},{"FALSE","0"}}) {
        std::string r; r.reserve(s.size());
        size_t flen = std::strlen(from);
        for (size_t i = 0; i < s.size(); ) {
            bool match = (i + flen <= s.size());
            if (match) {
                for (size_t j = 0; j < flen; ++j)
                    if (std::toupper((unsigned char)s[i+j]) != (unsigned char)from[j]) { match = false; break; }
                if (match) match = (i == 0 || !std::isalnum((unsigned char)s[i-1])) &&
                                   (i+flen >= s.size() || !std::isalnum((unsigned char)s[i+flen]));
            }
            if (match) { r += to; i += flen; }
            else r += s[i++];
        }
        s = r;
    }
    return s;
}

// --- 公开实现 ------------------------------------------------
std::vector<std::string> DatabaseInit::getSqliteCreateTableSqls() {
    std::vector<std::string> result;
    for (auto& sql : getCreateTableSqls()) {
        auto t = pgDdlToSqlite(sql);
        if (!t.empty()) result.push_back(std::move(t));
    }
    return result;
}

std::vector<std::string> DatabaseInit::getSqliteInitDataSqls() {
    std::vector<std::string> result;
    for (auto& sql : getInitDataSqls()) {
        if (sql.find("setval") != std::string::npos) continue; // PG-only 序列重置
        // 跳过 PG-only DO $$ 匿名块
        size_t i = 0;
        while (i < sql.size() && std::isspace((unsigned char)sql[i])) ++i;
        if (sql.size() >= i + 2 &&
            std::toupper((unsigned char)sql[i])   == 'D' &&
            std::toupper((unsigned char)sql[i+1]) == 'O') continue;
        result.push_back(pgInitToSqlite(sql));
    }
    return result;
}
