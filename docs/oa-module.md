# OA 模块说明

## 定位

当前 OA 模块按“强但轻”的原则建设，承载在现有单体中，不引入重型 BPM。

## 已实现范围

### 基础能力
- 公告通知：复用现有 `SysNoticeCtrl`
- 轻量审批：审批单创建、查询、审核
- 会议室预约：预约创建、查询、修改
- 知识库：文档创建、查询、阅读、修改
- OA 看板：审批、会议、知识库概览

### 增强能力（第一阶段）
- **用车申请**：公务车辆台账 + 用车预约申请（含车辆冲突检测）
- **资产借用**：设备/资产借用申请与归还
- **审批模板**：支持审批类型模板 + 抄送人（`ccUsers`）
- **会议室冲突检测**：同一会议室同时段只能有一个有效预约
- **知识库增强**：标签（`tags`）、附件（`attachments`）、阅读量（`view_count`）、权限范围（`scope`）
- **待办 + 提醒**：站内消息 + WebSocket 实时推送，审批通过/驳回自动通知申请人

### 增强能力（第二阶段）
- **多级审批**：支持 `workflowId` + `oa_workflow_node` 多节点审批流转
- **会议室台账**：支持会议室基础信息、容量、位置、管理员、设备清单维护
- **资产归还与逾期提醒**：支持归还接口与定时逾期提醒任务
- **知识库互动**：支持评论、点赞、收藏
- **审批超时自动转交**：支持超时后按 `transferTargetId` 自动转交给下一处理人
- **移动端审批通知推送**：复用 `sys_mobile_device` 记录终端，当前已打通服务端推送入口与消息分发日志

## 后端接口

### 审批中心
- `GET /oa/approval/list`
- `GET /oa/approval/{id}`
- `POST /oa/approval`
- `PUT /oa/approval`
- `POST /oa/approval/{id}/review`
- `GET /oa/approval/template/list`
- `GET /oa/workflow/{workflowId}/nodes`

### 会议室预约
- `GET /oa/meeting/list`
- `POST /oa/meeting`
- `PUT /oa/meeting`

### 会议室台账
- `GET /oa/meeting/room/list`
- `POST /oa/meeting/room`
- `PUT /oa/meeting/room`

### 知识库
- `GET /oa/knowledge/list`
- `GET /oa/knowledge/{id}`
- `POST /oa/knowledge`
- `PUT /oa/knowledge`
- `GET /oa/knowledge/{id}/comment/list`
- `POST /oa/knowledge/{id}/comment`
- `POST /oa/knowledge/{id}/like`
- `POST /oa/knowledge/{id}/favorite`

### 用车申请
- `GET /oa/vehicle/list`
- `POST /oa/vehicle/usage`

### 资产借用
- `GET /oa/asset/borrow/list`
- `POST /oa/asset/borrow`
- `POST /oa/asset/borrow/{id}/return`

### 待办与看板
- `GET /oa/todo/my`
- `GET /oa/dashboard`

## 数据表

| 表名 | 说明 |
|------|------|
| `oa_approval` | 审批单 |
| `oa_approval_template` | 审批模板 |
| `oa_workflow_node` | 多级审批节点 |
| `oa_meeting_room` | 会议室台账 |
| `oa_meeting_room_booking` | 会议室预约 |
| `oa_knowledge_article` | 知识库文章 |
| `oa_knowledge_comment` | 知识库评论 |
| `oa_knowledge_like` | 知识库点赞 |
| `oa_knowledge_favorite` | 知识库收藏 |
| `oa_vehicle` | 公务车辆台账 |
| `oa_vehicle_usage` | 用车申请 |
| `oa_asset_borrow` | 资产借用 |
| `sys_mobile_device` | 移动端推送终端 |
| `sys_message` | 站内消息（已复用） |

## 菜单初始化

数据库初始化会自动注入以下菜单：
- `OA协同`
- `审批中心`
- `会议室预约`
- `知识库`
- `OA看板`
- `车辆管理`
- `用车申请`
- `资产借用`

## 通知机制

- 审批提交后自动给审批人推送 WS 消息（`type: inbox` / OA 待办消息）
- 审批通过/驳回后自动给申请人推送站内消息 + WS 通知
- 审批超时后定时任务自动转交并通知新旧审批人
- 资产逾期后定时任务自动给借用人推送提醒
- 站内消息复用现有 `sys_message` 表，WS 推送走 `WsBus`
- 移动端推送终端写入 `sys_mobile_device` 后，服务端可按用户维度分发推送
- 前端 WebSocket 客户端连接 `/ws/notify?token=<JWT>` 即可接收

## 定时任务

内置并初始化以下 OA 巡检任务：
- `oaTask.approvalTimeoutTransfer`：审批超时转交巡检
- `oaTask.assetOverdueReminder`：资产逾期提醒巡检

## 当前边界

- 多级审批当前为串行顺序审批，暂未实现并行会签
- 移动端推送当前为统一推送入口与日志分发，第三方厂商网关可继续按 `channel_type` 扩展
- 知识库权限当前为 `public / internal / private(author only)`
