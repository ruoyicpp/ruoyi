# IM 系统公开 API 接口

## 📌 说明

这些是 **不需要认证** 的公开接口，可以直接访问进行测试。

## 🌐 基础 URL

```
http://localhost:18080
```

## 📚 API 端点

### 1. 健康检查
**端点**: `GET /im/health`

**说明**: 检查 IM 系统是否正常运行

**请求示例**:
```bash
curl http://localhost:18080/im/health
```

**响应示例**:
```json
{
  "code": 0,
  "message": "IM system is healthy",
  "data": {
    "status": "ok",
    "timestamp": "1717667122",
    "version": "1.0.0",
    "dll_loaded": true
  }
}
```

---

### 2. 获取版本
**端点**: `GET /im/version`

**说明**: 获取 IM 系统版本号

**请求示例**:
```bash
curl http://localhost:18080/im/version
```

**响应示例**:
```json
{
  "code": 0,
  "message": "success",
  "data": "1.0.0"
}
```

---

### 3. 测试用户注册
**端点**: `POST /im/test/register`

**说明**: 测试用户注册功能（公开接口）

**请求体**:
```json
{
  "uid": "user123",
  "username": "张三",
  "phone": "13800138000",
  "email": "user@example.com"
}
```

**请求示例**:
```bash
curl -X POST http://localhost:18080/im/test/register \
  -H "Content-Type: application/json" \
  -d '{
    "uid": "user123",
    "username": "张三",
    "phone": "13800138000",
    "email": "user@example.com"
  }'
```

**响应示例**:
```json
{
  "code": 0,
  "message": "success",
  "data": {
    "uid": "user123",
    "username": "张三",
    "phone": "13800138000",
    "email": "user@example.com"
  }
}
```

---

### 4. 测试发送消息
**端点**: `POST /im/test/message`

**说明**: 测试消息发送功能（公开接口）

**请求体**:
```json
{
  "senderUid": "user123",
  "content": "Hello World",
  "msgType": 1
}
```

**请求示例**:
```bash
curl -X POST http://localhost:18080/im/test/message \
  -H "Content-Type: application/json" \
  -d '{
    "senderUid": "user123",
    "content": "Hello World",
    "msgType": 1
  }'
```

**响应示例**:
```json
{
  "code": 0,
  "message": "success",
  "data": {
    "msgId": "msg_123456",
    "senderUid": "user123",
    "content": "Hello World",
    "msgType": 1,
    "timestamp": 1717667122
  }
}
```

---

## 🧪 快速测试

### 方法 1: 使用 Python 脚本
```bash
python test_public_api.py
```

### 方法 2: 使用 curl
```bash
# 健康检查
curl http://localhost:18080/im/health

# 获取版本
curl http://localhost:18080/im/version

# 注册用户
curl -X POST http://localhost:18080/im/test/register \
  -H "Content-Type: application/json" \
  -d '{"uid":"test001","username":"测试","phone":"123","email":"test@test.com"}'

# 发送消息
curl -X POST http://localhost:18080/im/test/message \
  -H "Content-Type: application/json" \
  -d '{"senderUid":"test001","content":"Hello","msgType":1}'
```

### 方法 3: 在浏览器中访问
直接在浏览器地址栏输入:
```
http://localhost:18080/im/health
http://localhost:18080/im/version
```

---

## 📊 响应格式

所有响应都遵循统一的 JSON 格式:

```json
{
  "code": 0,              // 0 表示成功，其他表示错误
  "message": "success",   // 响应消息
  "data": {}              // 响应数据（可选）
}
```

---

## ✅ 成功响应
- **HTTP 状态码**: 200
- **code**: 0
- **message**: "success"

---

## ❌ 错误响应

### 400 Bad Request
```json
{
  "code": 400,
  "message": "Invalid JSON"
}
```

### 500 Internal Server Error
```json
{
  "code": -1,
  "message": "Error: ..."
}
```

---

## 🔗 相关文件

- `src/im/ImPublicCtrl.h` - 公开控制器头文件
- `src/im/ImPublicCtrl.cc` - 公开控制器实现
- `test_public_api.py` - Python 测试脚本

---

## 💡 注意事项

1. **无需认证** - 这些接口不需要 JWT token
2. **仅用于测试** - 生产环境应该添加认证和授权
3. **公开数据** - 不要在这些接口中处理敏感数据
4. **速率限制** - 可能受到全局速率限制的影响

---

## 🚀 下一步

1. 测试这些公开接口
2. 验证 IM 系统是否正常工作
3. 根据需要添加更多功能
4. 集成到业务代码中

---

**最后更新**: 2026-06-06
**版本**: 1.0.0
