// ruoyi-watchdog — RuoYi-Cpp 守护进程（Rust 重写版，替代 watchdog.cc）
//
// 用法：
//   watchdog-rs [选项]
//   watchdog-rs --config watchdog.ini
//   watchdog-rs --exe ./ruoyi-cpp --workdir . --args "--config config.json"
//
// 配置文件 watchdog.ini（key=value，# 注释）：
//   exe / workdir / args / restart_delay / max_restarts / log_file /
//   check_interval / count / heartbeat_timeout / heartbeat_file /
//   grace_seconds / max_log_size / max_log_files

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitStatus, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

static QUIT: AtomicBool = AtomicBool::new(false);

extern "C" fn on_signal(_: libc::c_int) {
    QUIT.store(true, Ordering::SeqCst);
}

// ── sd_notify（systemd Type=notify / WatchdogSec 支持）───────────────────────
// NOTIFY_SOCKET 为 unix datagram 套接字路径；@前缀为 abstract namespace。
fn sd_notify(state: &str) {
    let Ok(sock) = std::env::var("NOTIFY_SOCKET") else { return };
    if sock.is_empty() { return; }
    let msg = state.as_bytes();
    unsafe {
        let fd = libc::socket(libc::AF_UNIX, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0);
        if fd < 0 { return; }
        let mut addr: libc::sockaddr_un = std::mem::zeroed();
        addr.sun_family = libc::AF_UNIX as libc::sa_family_t;
        let bytes = sock.as_bytes();
        let ok = if let Some(abs) = sock.strip_prefix('@') {
            // abstract namespace：sun_path[0]=0 + 名字
            if abs.len() + 1 > addr.sun_path.len() { libc::close(fd); return; }
            addr.sun_path[0] = 0;
            std::ptr::copy_nonoverlapping(abs.as_ptr(), addr.sun_path[1..].as_mut_ptr() as *mut u8,
                                          abs.len());
            true
        } else if bytes.len() < addr.sun_path.len() {
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), addr.sun_path.as_mut_ptr() as *mut u8,
                                          bytes.len());
            true
        } else { false };
        if ok {
            let len = std::mem::size_of::<libc::sa_family_t>() +
                      std::mem::size_of_val(&addr.sun_path);
            libc::sendto(fd, msg.as_ptr() as *const libc::c_void, msg.len(), 0,
                         &addr as *const libc::sockaddr_un as *const libc::sockaddr,
                         len as libc::socklen_t);
        }
        libc::close(fd);
    }
}

// WATCHDOG_USEC 存在时每半周期发 WATCHDOG=1，否则 systemd 会判死重启
fn watchdog_keepalive() {
    let Ok(usec) = std::env::var("WATCHDOG_USEC") else { return };
    let Ok(us) = usec.parse::<u64>() else { return };
    if us == 0 { return; }
    thread::spawn(move || {
        let period = Duration::from_micros(us / 2).max(Duration::from_millis(50));
        while !QUIT.load(Ordering::SeqCst) {
            sd_notify("WATCHDOG=1");
            let deadline = Instant::now() + period;
            while Instant::now() < deadline && !QUIT.load(Ordering::SeqCst) {
                thread::sleep(Duration::from_millis(50));
            }
        }
    });
}

// ── 配置 ────────────────────────────────────────────────────────────────────
#[derive(Clone)]
struct Config {
    exe: String,
    workdir: String,
    args: String,
    restart_delay: u64,      // 秒
    max_restarts: u32,       // 0=无限
    log_file: String,
    check_interval: u64,     // ms
    count: usize,
    heartbeat_timeout: u64,  // 秒，0=不检查
    heartbeat_file: String,
    grace_seconds: u64,
    max_log_size: u64,
    max_log_files: u32,
    // HTTP 探活：自定义方法/状态码白名单/响应体关键字；默认任何 HTTP 响应=存活
    probe_url: String,           // 空=禁用
    probe_interval: u64,         // 秒
    probe_timeout_ms: u64,
    probe_failures: u32,         // 连续失败次数阈值
    probe_method: String,        // GET/HEAD/POST…，默认 GET
    probe_status: String,        // 逗号分隔状态码白名单，空=任意 HTTP 响应
    probe_expect: String,        // 响应体必须包含的关键字，空=不校验
    proc_name: String,           // /proc/<pid>/comm 期望值，空=不校验
}

impl Default for Config {
    fn default() -> Self {
        Config {
            exe: if cfg!(windows) { "ruoyi-cpp.exe".into() } else { "./ruoyi-cpp".into() },
            workdir: ".".into(),
            args: String::new(),
            restart_delay: 3,
            max_restarts: 0,
            log_file: "watchdoglogs/watchdog.hjson".into(),
            check_interval: 1000,
            count: 1,
            heartbeat_timeout: 10,
            heartbeat_file: ".watchdog_heartbeat".into(),
            grace_seconds: 30,
            max_log_size: 10 * 1024 * 1024,
            max_log_files: 5,
            probe_url: String::new(),
            probe_interval: 5,
            probe_timeout_ms: 3000,
            probe_failures: 3,
            probe_method: "GET".into(),
            probe_status: String::new(),
            probe_expect: String::new(),
            proc_name: String::new(),
        }
    }
}

fn trim(s: &str) -> &str {
    s.trim_matches(|c| c == ' ' || c == '\t' || c == '\r' || c == '\n')
}

fn load_ini(path: &str) -> Config {
    let mut c = Config::default();
    let Ok(content) = fs::read_to_string(path) else { return c };
    for line in content.lines() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') || line.starts_with(';') {
            continue;
        }
        let Some(eq) = line.find('=') else { continue };
        let k = trim(&line[..eq]);
        let v = trim(&line[eq + 1..]);
        match k {
            "exe" => c.exe = v.to_string(),
            "workdir" => c.workdir = v.to_string(),
            "args" => c.args = v.to_string(),
            "restart_delay" => c.restart_delay = v.parse().unwrap_or(c.restart_delay),
            "max_restarts" => c.max_restarts = v.parse().unwrap_or(c.max_restarts),
            "log_file" => c.log_file = v.to_string(),
            "check_interval" => c.check_interval = v.parse().unwrap_or(c.check_interval),
            "count" => c.count = v.parse().unwrap_or(c.count),
            "heartbeat_timeout" => c.heartbeat_timeout = v.parse().unwrap_or(c.heartbeat_timeout),
            "heartbeat_file" => c.heartbeat_file = v.to_string(),
            "grace_seconds" => c.grace_seconds = v.parse().unwrap_or(c.grace_seconds),
            "max_log_size" => c.max_log_size = v.parse().unwrap_or(c.max_log_size),
            "max_log_files" => c.max_log_files = v.parse().unwrap_or(c.max_log_files),
            "probe_url" => c.probe_url = v.to_string(),
            "probe_interval" => c.probe_interval = v.parse().unwrap_or(c.probe_interval),
            "probe_timeout_ms" => c.probe_timeout_ms = v.parse().unwrap_or(c.probe_timeout_ms),
            "probe_failures" => c.probe_failures = v.parse().unwrap_or(c.probe_failures),
            "probe_method" => c.probe_method = v.to_string(),
            "probe_status" => c.probe_status = v.to_string(),
            "probe_expect" => c.probe_expect = v.to_string(),
            "proc_name" => c.proc_name = v.to_string(),
            _ => {}
        }
    }
    c
}

fn parse_cli(argc: usize, argv: &[String]) -> Config {
    let mut c = Config::default();
    // 先尝试 watchdog.ini，再让命令行覆盖
    let mut i = 1;
    while i < argc {
        let a = argv[i].as_str();
        let next = |i: &mut usize| -> String {
            *i += 1;
            if *i < argc { argv[*i].clone() } else { String::new() }
        };
        match a {
            "--config" => { let p = next(&mut i); c = load_ini(&p); }
            "--exe" => c.exe = next(&mut i),
            "--workdir" => c.workdir = next(&mut i),
            "--args" => c.args = next(&mut i),
            "--restart-delay" => c.restart_delay = next(&mut i).parse().unwrap_or(c.restart_delay),
            "--max-restarts" => c.max_restarts = next(&mut i).parse().unwrap_or(c.max_restarts),
            "--log-file" => c.log_file = next(&mut i),
            "--check-interval" => c.check_interval = next(&mut i).parse().unwrap_or(c.check_interval),
            "--count" => c.count = next(&mut i).parse().unwrap_or(c.count),
            "--heartbeat-timeout" => c.heartbeat_timeout = next(&mut i).parse().unwrap_or(c.heartbeat_timeout),
            "--heartbeat-file" => c.heartbeat_file = next(&mut i),
            "--grace-seconds" => c.grace_seconds = next(&mut i).parse().unwrap_or(c.grace_seconds),
            "--max-log-size" => c.max_log_size = next(&mut i).parse().unwrap_or(c.max_log_size),
            "--max-log-files" => c.max_log_files = next(&mut i).parse().unwrap_or(c.max_log_files),
            "--probe-url" => c.probe_url = next(&mut i),
            "--probe-interval" => c.probe_interval = next(&mut i).parse().unwrap_or(c.probe_interval),
            "--probe-timeout-ms" => c.probe_timeout_ms = next(&mut i).parse().unwrap_or(c.probe_timeout_ms),
            "--probe-failures" => c.probe_failures = next(&mut i).parse().unwrap_or(c.probe_failures),
            "--probe-method" => c.probe_method = next(&mut i),
            "--probe-status" => c.probe_status = next(&mut i),
            "--probe-expect" => c.probe_expect = next(&mut i),
            "--proc-name" => c.proc_name = next(&mut i),
            _ => {}
        }
        i += 1;
    }
    c
}

// ── 日志（含轮转）────────────────────────────────────────────────────────────
struct Logger {
    path: String,
    max_size: u64,
    max_files: u32,
    file: Option<fs::File>,
}

impl Logger {
    fn new(cfg: &Config) -> Logger {
        let mut log = Logger { path: cfg.log_file.clone(), max_size: cfg.max_log_size,
                               max_files: cfg.max_log_files, file: None };
        if !cfg.log_file.is_empty() {
            if let Some(parent) = PathBuf::from(&cfg.log_file).parent() {
                if !parent.as_os_str().is_empty() {
                    let _ = fs::create_dir_all(parent);
                }
            }
            log.file = fs::OpenOptions::new().create(true).append(true).open(&cfg.log_file).ok();
        }
        log
    }

    fn rotate(&mut self) {
        if self.path.is_empty() || self.max_size == 0 { return; }
        let size = fs::metadata(&self.path).map(|m| m.len()).unwrap_or(0);
        if size < self.max_size { return; }
        if let Some(f) = self.file.take() { drop(f); }
        for i in (1..self.max_files).rev() {
            let from = format!("{}.{}", self.path, i);
            let to = format!("{}.{}", self.path, i + 1);
            let _ = fs::rename(&from, &to);
        }
        let _ = fs::rename(&self.path, format!("{}.1", self.path));
        self.file = fs::OpenOptions::new().create(true).append(true).open(&self.path).ok();
    }

    fn write(&mut self, tag: &str, msg: &str, level: &str, pid: i64) {
        let lvl = format!("{:<5}", level);
        let secs = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs();
        // 本地时间：用 libc localtime
        let t = secs as libc::time_t;
        let tm = unsafe { libc::localtime(&t) };
        let tbuf = if tm.is_null() {
            String::new()
        } else {
            unsafe {
                let mut buf = [0u8; 32];
                libc::strftime(buf.as_mut_ptr() as *mut libc::c_char, buf.len(),
                               b"%Y-%m-%d %H:%M:%S\0".as_ptr() as *const libc::c_char, tm);
                String::from_utf8_lossy(&buf).trim_end_matches('\0').to_string()
            }
        };
        let mut kv = String::new();
        if !tag.is_empty() { kv += &format!(" tag={}", tag); }
        if pid >= 0 { kv += &format!(" pid={}", pid); }
        let line = format!("{} [{}] {}{}\n", tbuf, lvl, msg, kv);
        // systemd journal 套接字可能 EPIPE——绝不 panic（watchdog 不能因日志死）
        {
            use std::io::Write as _;
            let mut out = std::io::stdout().lock();
            let _ = out.write_all(line.as_bytes());
            let _ = out.flush();
        }
        if self.file.is_some() {
            self.rotate();
            if let Some(f) = &mut self.file { let _ = f.write_all(line.as_bytes()); }
        }
    }
}

// ── 进程封装 ────────────────────────────────────────────────────────────────
struct Proc {
    child: Option<Child>,
    last_exit: i32,
}

impl Proc {
    fn new() -> Proc { Proc { child: None, last_exit: 0 } }

    fn spawn(&mut self, cfg: &Config) -> bool {
        // 与 C++ 版一致：自动追加 --launched-by-watchdog 标记
        let mut args: Vec<String> = cfg.args.split_whitespace().map(|s| s.to_string()).collect();
        if !args.iter().any(|a| a == "--launched-by-watchdog") {
            args.push("--launched-by-watchdog".to_string());
        }
        let mut cmd = Command::new(&cfg.exe);
        cmd.args(&args)
           .current_dir(&cfg.workdir)
           .stdin(Stdio::null())
           .stdout(Stdio::inherit())
           .stderr(Stdio::inherit());
        match cmd.spawn() {
            Ok(c) => {
                self.child = Some(c);
                true
            }
            Err(e) => {
                eprintln!("[watchdog] spawn failed: {}", e);
                false
            }
        }
    }

    // Some(code)=已退出，None=仍在运行
    fn poll(&mut self) -> Option<i32> {
        let Some(c) = &mut self.child else { return Some(self.last_exit) };
        match c.try_wait() {
            Ok(Some(status)) => {
                self.last_exit = exit_code(&status);
                self.child = None;
                Some(self.last_exit)
            }
            Ok(None) => None,
            Err(_) => {
                self.child = None;
                Some(-1)
            }
        }
    }

    fn running(&mut self) -> bool { self.poll().is_none() }

    fn pid(&self) -> u32 {
        self.child.as_ref().map(|c| c.id()).unwrap_or(0)
    }

    fn kill(&mut self) {
        if let Some(mut c) = self.child.take() {
            let _ = c.kill();
            let _ = c.wait();
        }
    }
}

fn exit_code(s: &ExitStatus) -> i32 {
    #[cfg(unix)]
    {
        use std::os::unix::process::ExitStatusExt;
        if let Some(c) = s.code() { return c; }
        if let Some(sig) = s.signal() { return 128 + sig; }
    }
    s.code().unwrap_or(-1)
}

fn heartbeat_age_secs(path: &str) -> Option<u64> {
    let md = fs::metadata(path).ok()?;
    let mtime = md.modified().ok()?;
    let age = SystemTime::now().duration_since(mtime).ok()?;
    Some(age.as_secs())
}

// ── HTTP 探活 ────────────────────────────────────────────────────────────────
// 判定规则（全部满足才算存活）：
//   1. TCP 连接 + 收到合法 "HTTP/x.y NNN" 状态行
//   2. probe_status 非空时，状态码必须在白名单内（逗号分隔，如 "200,403,503"）
//   3. probe_expect 非空时，响应体必须包含该关键字
// 默认（status/expect 均空）：任何 HTTP 响应 = 存活。
// 只支持 http://host[:port]/path。
#[cfg(unix)]
struct ProbeOpts<'a> {
    url: &'a str,
    method: &'a str,
    status: &'a str,    // 逗号分隔状态码，空=任意
    expect: &'a str,    // 响应体关键字，空=不校验
    timeout_ms: u64,
}

#[cfg(unix)]
fn http_probe(o: &ProbeOpts) -> bool {
    let rest = o.url.strip_prefix("http://").unwrap_or(o.url);
    let (hostport, path) = match rest.find('/') {
        Some(i) => (&rest[..i], &rest[i..]),
        None => (rest, "/"),
    };
    let (host, port) = match hostport.rsplit_once(':') {
        Some((h, p)) => (h, p.parse::<u16>().unwrap_or(80)),
        None => (hostport, 80u16),
    };
    if host.is_empty() { return false; }
    let method = if o.method.is_empty() { "GET" } else { o.method };

    unsafe {
        let mut hints: libc::addrinfo = std::mem::zeroed();
        hints.ai_family = libc::AF_UNSPEC;
        hints.ai_socktype = libc::SOCK_STREAM;
        let mut res: *mut libc::addrinfo = std::ptr::null_mut();
        let c_host = std::ffi::CString::new(host).unwrap_or_default();
        let c_port = std::ffi::CString::new(port.to_string()).unwrap_or_default();
        if libc::getaddrinfo(c_host.as_ptr(), c_port.as_ptr(), &hints, &mut res) != 0 {
            return false;
        }
        let mut ok = false;
        let mut ai = res;
        while !ai.is_null() && !ok {
            let fd = libc::socket((*ai).ai_family, (*ai).ai_socktype, (*ai).ai_protocol);
            if fd >= 0 {
                // 连接超时：非阻塞 + select
                let flags = libc::fcntl(fd, libc::F_GETFL, 0);
                libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK);
                let rc = libc::connect(fd, (*ai).ai_addr, (*ai).ai_addrlen);
                if rc == 0 || *libc::__errno_location() == libc::EINPROGRESS {
                    let mut wfds: libc::fd_set = std::mem::zeroed();
                    libc::FD_SET(fd, &mut wfds);
                    let mut tv = libc::timeval {
                        tv_sec: (o.timeout_ms / 1000) as libc::time_t,
                        tv_usec: ((o.timeout_ms % 1000) * 1000) as libc::suseconds_t,
                    };
                    let sel = libc::select(fd + 1, std::ptr::null_mut(), &mut wfds,
                                           std::ptr::null_mut(), &mut tv);
                    if sel > 0 {
                        let mut err: libc::c_int = 0;
                        let mut len = std::mem::size_of::<libc::c_int>() as libc::socklen_t;
                        libc::getsockopt(fd, libc::SOL_SOCKET, libc::SO_ERROR,
                                         &mut err as *mut _ as *mut libc::c_void, &mut len);
                        if err == 0 {
                            libc::fcntl(fd, libc::F_SETFL, flags); // 回阻塞读响应
                            // 接收超时，防止对端挂起导致看门狗卡死
                            let tv = libc::timeval {
                                tv_sec: (o.timeout_ms / 1000) as libc::time_t,
                                tv_usec: ((o.timeout_ms % 1000) * 1000) as libc::suseconds_t,
                            };
                            libc::setsockopt(fd, libc::SOL_SOCKET, libc::SO_RCVTIMEO,
                                             &tv as *const libc::timeval as *const libc::c_void,
                                             std::mem::size_of::<libc::timeval>() as libc::socklen_t);
                            let req = format!(
                                "{} {} HTTP/1.0\r\nHost: {}\r\nUser-Agent: ruoyi-watchdog\r\nConnection: close\r\n\r\n",
                                method, path, hostport);
                            if libc::send(fd, req.as_ptr() as *const libc::c_void,
                                          req.len(), 0) > 0 {
                                // 循环读至多 8KB（Connection: close → 对端发完即 EOF；
                                // SO_RCVTIMEO 兜底防挂起）
                                let mut buf = vec![0u8; 8192];
                                let mut total = 0usize;
                                loop {
                                    if total >= buf.len() { break; }
                                    let n = libc::recv(fd,
                                        buf[total..].as_mut_ptr() as *mut libc::c_void,
                                        buf.len() - total, 0);
                                    if n <= 0 { break; }
                                    total += n as usize;
                                }
                                if total > 0 {
                                    let s = String::from_utf8_lossy(&buf[..total]);
                                    if let Some(status_line) = s.lines().next() {
                                        // 解析 "HTTP/1.1 200 OK" → 200
                                        let code: u32 = status_line
                                            .split_whitespace().nth(1)
                                            .and_then(|c| c.parse().ok())
                                            .unwrap_or(0);
                                        if !status_line.starts_with("HTTP/") || code == 0 {
                                            ok = false;
                                        } else if !o.status.is_empty() {
                                            // 状态码白名单
                                            ok = o.status.split(',')
                                                .any(|w| w.trim().parse::<u32>().ok() == Some(code));
                                        } else {
                                            ok = true;
                                        }
                                        // 响应体关键字校验（只在 HTTP 判定通过后）
                                        if ok && !o.expect.is_empty() {
                                            ok = s.contains(o.expect);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                libc::close(fd);
            }
            ai = (*ai).ai_next;
        }
        libc::freeaddrinfo(res);
        ok
    }
}

// /proc/<pid>/comm 与期望进程名比对（防 PID 复用误判）
#[cfg(unix)]
fn proc_name_ok(pid: u32, expected: &str) -> bool {
    if expected.is_empty() { return true; }
    match fs::read_to_string(format!("/proc/{}/comm", pid)) {
        Ok(s) => s.trim() == expected,
        Err(_) => false,
    }
}

// ── 单实例锁 ────────────────────────────────────────────────────────────────
#[cfg(unix)]
fn acquire_singleton() -> Option<libc::c_int> {
    let fd = unsafe { libc::open(b".watchdog.lock\0".as_ptr() as *const libc::c_char,
                                 libc::O_CREAT | libc::O_RDWR, 0o644) };
    if fd < 0 { return None; }
    if unsafe { libc::flock(fd, libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        unsafe { libc::close(fd) };
        return None;
    }
    Some(fd) // 持有到进程退出
}

#[cfg(windows)]
fn acquire_singleton() -> Option<std::fs::File> {
    // Windows：create_new 锁文件；残留文件时按 pid 检查（尽力而为）
    match fs::OpenOptions::new().write(true).create_new(true).open(".watchdog.lock") {
        Ok(f) => Some(f),
        Err(_) => {
            if let Ok(content) = fs::read_to_string(".watchdog.lock") {
                if let Ok(pid) = content.trim().parse::<u32>() {
                    // pid 还活着则拒绝
                    let out = std::process::Command::new("tasklist")
                        .args(["/FI", &format!("PID eq {}", pid), "/NH"])
                        .output();
                    if let Ok(o) = out {
                        let s = String::from_utf8_lossy(&o.stdout);
                        if s.contains(&pid.to_string()) { return None; }
                    }
                }
            }
            let _ = fs::remove_file(".watchdog.lock");
            fs::OpenOptions::new().write(true).create_new(true).open(".watchdog.lock").ok()
        }
    }
}

// ── 主循环 ──────────────────────────────────────────────────────────────────
fn monitor(idx: usize, n: usize, cfg: Arc<Config>, logger: Arc<Mutex<Logger>>) {
    let tag = if n > 1 { format!("[#{}]", idx) } else { String::new() };
    let mut proc = Proc::new();
    let mut restarts: u32 = 0;
    let mut fast_streak: u32 = 0;   // 连续快崩（<10s）→ 退避加倍，防崩溃风暴
    let mut proc_start = Instant::now();
    let mut first = true;
    let mut last_probe = Instant::now() - Duration::from_secs(3600);
    let mut probe_fails: u32 = 0;

    while !QUIT.load(Ordering::SeqCst) {
        if !proc.running() {
            let code = proc.last_exit;
            let uptime = proc_start.elapsed().as_secs();
            if uptime < 10 { fast_streak = fast_streak.saturating_add(1); }
            else { fast_streak = 0; }
            // 生效重启延迟：基础 delay × 2^fast_streak，封顶 60s
            let delay = cfg.restart_delay
                .saturating_mul(1u64 << fast_streak.min(4)).min(60);
            sd_notify(&format!("STATUS=monitor{} exited={} uptime={}s restarts={} next={}s",
                               tag, code, uptime, restarts, delay));
            if !first || restarts > 0 {
                logger.lock().unwrap().write(&tag,
                    &format!("进程退出，退出码={}", code), "WARN", -1);
            }
            // 退出码 2 = 单实例冲突，拉起也只会立刻退出 → 停止监控
            if restarts > 0 && code == 2 {
                logger.lock().unwrap().write(&tag,
                    "子进程报告已有实例在运行（退出码=2），watchdog 停止监控", "ERROR", -1);
                break;
            }
            if cfg.max_restarts > 0 && restarts >= cfg.max_restarts {
                logger.lock().unwrap().write(&tag,
                    &format!("已达最大重启次数（{}），停止监控", cfg.max_restarts), "INFO", -1);
                break;
            }
            if restarts > 0 {
                logger.lock().unwrap().write(&tag,
                    &format!("{} 秒后重启...", delay), "INFO", -1);
                let mut waited = 0u64;
                while waited < delay * 10 && !QUIT.load(Ordering::SeqCst) {
                    thread::sleep(Duration::from_millis(100));
                    waited += 1;
                }
                if QUIT.load(Ordering::SeqCst) { break; }
            }
            // 删除旧心跳文件，防止残留触发立即超时
            let _ = fs::remove_file(&cfg.heartbeat_file);
            if !proc.spawn(&cfg) {
                logger.lock().unwrap().write(&tag,
                    &format!("启动失败，{} 秒后重试...", delay), "ERROR", -1);
                thread::sleep(Duration::from_secs(delay));
                restarts += 1;
                continue;
            }
            proc_start = Instant::now();
            sd_notify(&format!("STATUS=monitor{} running pid={} restarts={}",
                               tag, proc.pid(), restarts));
            logger.lock().unwrap().write(&tag, "已启动", "INFO", proc.pid() as i64);
            restarts += 1;
            first = false;
        }
        // 存活复核：进程名校验 + HTTP 探活（宽限期外、按 probe_interval 节流）
        if proc.running() {
            let uptime = proc_start.elapsed().as_secs();
            if uptime >= cfg.grace_seconds {
                #[cfg(unix)]
                {
                    let pid = proc.pid();
                    // 1) 进程名校验：PID 被复用/被替换 → 直接判死
                    if pid > 0 && !proc_name_ok(pid, &cfg.proc_name) {
                        logger.lock().unwrap().write(&tag,
                            &format!("进程名校验失败（pid={} comm≠{}），强制重启",
                                     pid, cfg.proc_name), "WARN", -1);
                        proc.kill();
                        let _ = proc.poll();
                    } else if !cfg.probe_url.is_empty()
                              && last_probe.elapsed().as_secs() >= cfg.probe_interval {
                        last_probe = Instant::now();
                        // 2) HTTP 探活：任何 HTTP 响应=存活（可按 method/status/expect 收紧），无响应累计计数
                        let opts = ProbeOpts {
                            url: &cfg.probe_url,
                            method: &cfg.probe_method,
                            status: &cfg.probe_status,
                            expect: &cfg.probe_expect,
                            timeout_ms: cfg.probe_timeout_ms,
                        };
                        if http_probe(&opts) {
                            probe_fails = 0;
                        } else {
                            probe_fails += 1;
                            logger.lock().unwrap().write(&tag,
                                &format!("HTTP 探活失败 {}/{}（{}）",
                                         probe_fails, cfg.probe_failures, cfg.probe_url),
                                "WARN", pid as i64);
                            if probe_fails >= cfg.probe_failures.max(1) {
                                logger.lock().unwrap().write(&tag,
                                    "探活连续失败，判定后端假死，强制重启", "ERROR", pid as i64);
                                proc.kill();
                                let _ = proc.poll();
                                probe_fails = 0;
                            }
                        }
                    }
                }
            }
        }
        // 心跳超时检查（宽限期内不检查）
        if cfg.heartbeat_timeout > 0 && proc.running() {
            let uptime = proc_start.elapsed().as_secs();
            if uptime >= cfg.grace_seconds {
                if let Some(age) = heartbeat_age_secs(&cfg.heartbeat_file) {
                    if age > cfg.heartbeat_timeout {
                        logger.lock().unwrap().write(&tag,
                            &format!("心跳超时（{}s），强制重启", age), "WARN", -1);
                        proc.kill();
                        let _ = proc.poll();
                    }
                }
            }
        }
        thread::sleep(Duration::from_millis(cfg.check_interval));
    }
    proc.kill();
    logger.lock().unwrap().write(&tag, "监控已停止", "INFO", -1);
}

fn main() {
    let argv: Vec<String> = std::env::args().collect();
    let argc = argv.len();

    // 信号处理
    unsafe {
        let handler = on_signal as *const () as libc::sighandler_t;
        libc::signal(libc::SIGINT, handler);
        libc::signal(libc::SIGTERM, handler);
        libc::signal(libc::SIGHUP, handler);
        // 不设 SIGCHLD=IGN：Rust Child 用 waitpid 回收，忽略会拿不到退出码
    }

    // 单实例锁
    let _singleton = acquire_singleton();
    if _singleton.is_none() {
        eprintln!("[watchdog] 已在运行（.watchdog.lock 被占用），本次启动退出。");
        eprintln!("           如属残留进程：pgrep -af watchdog  /  pkill -f watchdog");
        std::process::exit(0);
    }

    // 默认先读 watchdog.ini，命令行覆盖
    let mut cfg = load_ini("watchdog.ini");
    if argc > 1 { cfg = parse_cli(argc, &argv); }

    // proc_name 未显式配置时，从 exe 文件名推导（/proc/<pid>/comm 上限 15 字符）
    #[cfg(unix)]
    if cfg.proc_name.is_empty() {
        if let Some(name) = Path::new(&cfg.exe).file_name().and_then(|s| s.to_str()) {
            cfg.proc_name = name.chars().take(15).collect();
        }
    }

    let logger = Arc::new(Mutex::new(Logger::new(&cfg)));
    let n = cfg.count.max(1);
    logger.lock().unwrap().write("",
        &format!("守护进程启动，监控: {}  实例数={}  重启延迟={}s{}",
                 cfg.exe, n, cfg.restart_delay,
                 if cfg.max_restarts > 0 { format!("  最大重启={}", cfg.max_restarts) } else { String::new() }),
        "INFO", -1);

    let cfg = Arc::new(cfg);
    watchdog_keepalive();          // systemd WatchdogSec 保活（若启用）
    let mut handles = Vec::new();
    for idx in 0..n {
        let c = Arc::clone(&cfg);
        let l = Arc::clone(&logger);
        handles.push(thread::spawn(move || monitor(idx, n, c, l)));
    }
    // 所有监控线程已就位 → 对 systemd 报 READY
    sd_notify("READY=1");
    for h in handles { let _ = h.join(); }

    // 收到停止信号 → 通知 systemd 正在收尾（含子进程清理）
    if QUIT.load(Ordering::SeqCst) { sd_notify("STOPPING=1"); }
    logger.lock().unwrap().write("", "守护进程已退出。", "INFO", -1);
    // 立即退出：避免静态析构在 9p/drvfs 上阻塞（同 C++ _Exit 语义）
    use std::io::Write as _;
    let _ = std::io::stdout().flush();
    std::process::exit(0);
}
