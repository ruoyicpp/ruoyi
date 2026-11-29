# IM 系统配置指南（dujiao 设计模式）

## 📋 配置说明

参考 dujiao 的设计模式，IM 系统的配置已添加到 `config.json` 中。

## 🔧 配置项详解

```json
{
  "im": {
    "_comment": "即时通讯系统配置（参考 dujiao 设计模式）",
    "enabled": true,                    // 是否启用 IM 系统
    "dll_path": "./tangsengdaodao.dll", // DLL 文件路径
    "config_dir": "./im_config",        // IM 配置目录
    "prefix": "/api/im",                // 认证 API 前缀
    "public_prefix": "/im",             // 公开 API 前缀
    "internal_port": 8082,              // 内部通信端口
    "ffi": true,                        // 是否使用 FFI（外部函数接口）
    "autostart": true,                  // 是否自动启动
    "log_level": "info",                // 日志级别
    "max_connections": 10000,           // 最大连接数
    "connection_timeout": 30000,        // 连接超时（毫秒）
    "request_timeout": 5000,            // 请求超时（毫秒）
    "enable_websocket": true,           // 是否启用 WebSocket
    "websocket_path": "/ws/im"          // WebSocket 路径
  }
}
```

## 📊 配置项说明

| 配置项 | 类型 | 说明 | 示例 |
|--------|------|------|------|
| `enabled` | bool | 是否启用 IM 系统 | true |
| `dll_path` | string | DLL 文件路径（相对或绝对） | `./tangsengdaodao.dll` |
| `config_dir` | string | IM 配置目录 | `./im_config` |
| `prefix` | string | 认证 API 前缀 | `/api/im` |
| `public_prefix` | string | 公开 API 前缀（无需认证） | `/im` |
| `internal_port` | number | 内部通信端口 | 8082 |
| `ffi` | bool | 是否使用 FFI | true |
| `autostart` | bool | 是否自动启动 | true |
| `log_level` | string | 日志级别 | debug/info/warn/error |
| `max_connections` | number | 最大连接数 | 10000 |
| `connection_timeout` | number | 连接超时（毫秒） | 30000 |
| `request_timeout` | number | 请求超时（毫秒） | 5000 |
| `enable_websocket` | bool | 是否启用 WebSocket | true |
| `websocket_path` | string | WebSocket 路径 | `/ws/im` |

## 🌐 API 前缀说明

### 认证 API（需要 JWT）
```
前缀: /api/im
示例: /api/im/user/register
     /api/im/message/send
     /api/im/group/create
```

### 公开 API（无需认证）
```
前缀: /im
示例: /im/health
     /im/version
     /im/test/register
     /im/test/message
```

## 🚀 使用方式

### 1. 启用 IM 系统
确保 `config.json` 中的 `im.enabled` 为 `true`：
```json
{
  "im": {
    "enabled": true,
    ...
  }
}
```

### 2. 配置 DLL 路径
根据实际情况修改 `dll_path`：
```json
{
  "im": {
    "dll_path": "./tangsengdaodao.dll"  // Windows
    // 或
    "dll_path": "./libtangsengdaodao.so" // Linux
  }
}
```

### 3. 配置日志级别
根据需要调整日志级别：
```json
{
  "im": {
    "log_level": "debug"  // 开发环境
    // 或
    "log_level": "info"   // 生产环境
  }
}
```

### 4. 配置 WebSocket
如果需要实时通信，启用 WebSocket：
```json
{
  "im": {
    "enable_websocket": true,
    "websocket_path": "/ws/im"
  }
}
```

## 📝 配置示例

### 开发环境
```json
{
  "im": {
    "enabled": true,
    "dll_path": "./tangsengdaodao.dll",
    "config_dir": "./im_config",
    "prefix": "/api/im",
    "public_prefix": "/im",
    "log_level": "debug",
    "enable_websocket": true
  }
}
```

### 生产环境
```json
{
  "im": {
    "enabled": true,
    "dll_path": "/opt/app/tangsengdaodao.dll",
    "config_dir": "/opt/app/im_config",
    "prefix": "/api/im",
    "public_prefix": "/im",
    "log_level": "info",
    "max_connections": 50000,
    "connection_timeout": 60000,
    "request_timeout": 10000,
    "enable_websocket": true
  }
}
```

## 🔄 与 dujiao 的对比

| 配置项 | dujiao | IM 系统 |
|--------|--------|--------|
| `enabled` | ✅ | ✅ |
| `lib_path` | ✅ | `dll_path` |
| `config_dir` | ✅ | ✅ |
| `prefix` | ✅ | ✅ |
| `internal_port` | ✅ | ✅ |
| `ffi` | ✅ | ✅ |
| `autostart` | ✅ | ✅ |
| `public_prefix` | ❌ | ✅ |
| `enable_websocket` | ❌ | ✅ |

## 💡 最佳实践

### 1. 路径配置
- 使用相对路径便于跨平台部署
- 或使用环境变量：`${APP_HOME}/tangsengdaodao.dll`

### 2. 超时配置
- 开发环境：较长的超时时间便于调试
- 生产环境：较短的超时时间防止资源泄漏

### 3. 日志配置
- 开发环境：`debug` 级别获取详细信息
- 生产环境：`info` 级别平衡日志量和信息量

### 4. 连接配置
- 根据实际业务量调整 `max_connections`
- 监控连接使用情况，及时调整

## 🔗 相关文件

- `config.json` - 应用配置文件
- `src/im/ImProxy.h` - IM 代理类（读取配置）
- `src/im/ImPublicCtrl.h` - 公开控制器
- `src/im/ImCtrl.h` - 认证控制器

## 📚 参考资源

- [INDEPENDENT_API_GUIDE.md](INDEPENDENT_API_GUIDE.md) - 独立接口指南
- [PUBLIC_API.md](PUBLIC_API.md) - 公开 API 文档
- [QUICK_REFERENCE.md](QUICK_REFERENCE.md) - 快速参考

## 🎯 下一步

1. ✅ 配置 `config.json` 中的 IM 参数
2. ✅ 启动应用
3. ✅ 测试 API 端点
4. ✅ 根据需要调整配置

---

**创建时间**: 2026-06-06 16:17
**版本**: 1.0.0
**参考**: dujiao 设计模式
