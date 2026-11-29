# ruoyi-watchdog

Rust 编写的进程守护看门狗，systemd 原生托管（`Type=notify` + `WatchdogSec`），
可看护**任意后端进程**：C++ / Go / Java / C# / 其他 ELF 或脚本。

## 存活判定（三层）

| 层 | 机制 | 说明 |
|---|---|---|
| 进程退出 | `waitpid` 轮询 | 子进程退出即时发现，按 `restart_delay` 拉起 |
| 进程名校验 | `/proc/<pid>/comm` | 防 PID 复用/被替换，默认取 EXE 文件名 |
| HTTP 探活 | `probe_url` | 可自定义方法/状态码/响应体关键字，见下 |

另有可选的 `.watchdog_heartbeat` 文件心跳（仅 ruoyi-cpp 等会写心跳的程序启用）。

### 探活接口自定义

```bash
--probe-url http://127.0.0.1:8080/actuator/health   # 探测地址（空=禁用探活）
--probe-method POST                                  # 请求方法，默认 GET
--probe-status "200,403"                             # 状态码白名单，逗号分隔；空=任何 HTTP 响应都算活
--probe-expect '"status":"UP"'                       # 响应体必须包含的关键字；空=不校验
--probe-interval 5 --probe-timeout-ms 3000 --probe-failures 3
```

判定语义：**连接失败/超时/无 HTTP 响应 = 死亡**；连上了但状态码不在白名单或 body 不含关键字 = 也算失败。连续 `probe_failures` 次失败 → 强杀重启。

典型用法：

```bash
# Spring Boot：只认真正 UP（503 也返回 JSON 但 status=DOWN）
PROBE_URL=http://127.0.0.1:8080/actuator/health \
PROBE_STATUS=200 PROBE_EXPECT='"status":"UP"'

# 只要端口活着就行（任何 HTTP 响应都算活，默认行为）
PROBE_URL=http://127.0.0.1:8080/

# 自定义健康接口
PROBE_URL=http://127.0.0.1:9090/readyz PROBE_METHOD=GET
```

崩溃退避：进程存活 <10s 即退出视为快崩，重启延迟按 `restart_delay × 2^n` 指数退避（封顶 60s），防崩溃风暴。

## 各后端接入示例

### Go（静态二进制，最简单）

```bash
sudo SERVICE=order-service WORKDIR=/opt/order \
     EXE=/opt/order/order-service \
     ARGS="-config /opt/order/config.yaml" \
     PROBE_URL=http://127.0.0.1:8080/healthz \
     GRACE_SECONDS=15 \
     ./install-service.sh
```

### Java（-jar 启动，启动慢 → 加大宽限）

```bash
sudo SERVICE=ruoyi-java WORKDIR=/opt/ruoyi-java \
     EXE=/usr/bin/java \
     ARGS="-Xms512m -Xmx2g -jar /opt/ruoyi-java/app.jar --spring.profiles.active=prod" \
     PROBE_URL=http://127.0.0.1:8080/actuator/health \
     PROC_NAME=java \
     GRACE_SECONDS=120 \
     ./install-service.sh
```

- `PROC_NAME=java`：JVM 的 comm 是 `java`，不配的话会拿 EXE 文件名 `java` 推导，结果一样
- Spring Boot 建议探 `/actuator/health`（返回 200/503 都算"活着"，看门狗只看有没有 HTTP 响应）
- 启动慢就把 `GRACE_SECONDS` 调大，宽限期内不做探活/心跳检查

### C# / .NET

```bash
# apphost 自包含单文件
sudo SERVICE=mydotnet WORKDIR=/opt/mydotnet \
     EXE=/opt/mydotnet/MyApp \
     PROBE_URL=http://127.0.0.1:5000/health \
     GRACE_SECONDS=30 \
     ./install-service.sh

# 或 framework-dependent: EXE=/usr/bin/dotnet ARGS="/opt/mydotnet/MyApp.dll"
```

### C++ / 通用 ELF（含 ruoyi-cpp）

```bash
sudo SERVICE=ruoyi-cpp WORKDIR=/www/wwwroot/ruoyi \
     EXE=/www/wwwroot/ruoyi/ruoyi-cpp \
     ARGS="--config config.json" \
     PROBE_URL=http://127.0.0.1:20443/ \
     HEARTBEAT_TIMEOUT=15 GRACE_SECONDS=30 \
     ./install-service.sh
```

`HEARTBEAT_TIMEOUT` 仅对写 `.watchdog_heartbeat` 的程序启用；其他后端保持默认 0。

## 生成的 unit 结构

```
/etc/systemd/system/<SERVICE>.service   # Type=notify + WatchdogSec=30s + Restart=on-failure
/etc/<SERVICE>-watchdog.env             # 环境变量（0600，已存在则不覆盖）
/var/log/<SERVICE>-watchdog/watchdog.hjson   # 看门狗日志（自动轮转）
journalctl -u <SERVICE>                 # stdout/stderr 进 journal
```

## 手工运行（不用 systemd）

```bash
./ruoyi-watchdog --exe /path/to/app --workdir /path/to/app \
    --args "--flag value" \
    --probe-url http://127.0.0.1:8080/health \
    --restart-delay 3 --grace-seconds 30
```

也支持 `watchdog.ini`（key=value）做持久配置，命令行参数优先。

## 注意

- `probe_url` 留空则禁用 HTTP 探活，只靠进程退出/进程名/心跳判活
- systemd 的 `WatchdogSec=30s` 由看门狗自动应答（`WATCHDOG=1`），无需手工配置
- `NOTIFY_SOCKET`/`WATCHDOG_USEC` 由 systemd 注入，看门狗自动识别；非 systemd 环境下这些调用是 no-op
