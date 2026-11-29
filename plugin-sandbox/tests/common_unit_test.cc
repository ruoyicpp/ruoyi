// common_unit_test.cc — 纯用户态单元测试（无需 root / 无外部依赖）
// 覆盖：db_guard SQL 守卫、db_proto 帧编解码、ryerr RYP2 信封、
//       metrics 计数/分位数、audit_log JSONL、sandbox token 格式。
#include "../common/db_guard.h"
#include "../common/db_proto.h"
#include "../common/ryerr.h"
#include "../common/hmac.h"
#include "../supervisor/metrics.h"
#include "../supervisor/audit_log.h"
#include "../supervisor/token.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_pass = 0, g_fail = 0;
void check(bool ok, const char* name) {
    if (ok) { ++g_pass; std::printf("  PASS %s\n", name); }
    else    { ++g_fail; std::printf("  FAIL %s\n", name); }
}

// ---- db_guard::checkQuery (Z04/Z06/Z08/Z09/Z10/Z11) -----------------------
void testDbGuardQuery() {
    std::printf("[U1] db_guard checkQuery\n");
    const std::string id = "hello";
    auto v = dbguard::checkQuery(
        "SELECT * FROM plugin_hello_items WHERE id=1", id, false);
    check(v.ok && v.kind == dbguard::StmtKind::kSelect, "own-prefix SELECT ok");

    v = dbguard::checkQuery("SELECT * FROM plugin_other_items", id, false);
    check(!v.ok && v.err_code == dbguard::kErrForbidden,
          "cross-prefix table rejected");

    v = dbguard::checkQuery("SELECT * FROM plugin_shared_dict", id, false);
    check(!v.ok && v.err_code == dbguard::kErrSharedDenied,
          "shared table without grant rejected");
    v = dbguard::checkQuery("SELECT * FROM plugin_shared_dict", id, true);
    check(v.ok, "shared table with grant ok");

    v = dbguard::checkQuery("SELECT * FROM plugin_kv WHERE k='x'", id, false);
    check(v.ok, "plugin_kv allowed (RLS)");

    v = dbguard::checkQuery("DROP TABLE plugin_hello_items", id, false);
    check(!v.ok && v.err_code == dbguard::kErrForbidden, "DDL rejected");

    v = dbguard::checkQuery(
        "SELECT * FROM plugin_hello_items; DELETE FROM plugin_hello_items",
        id, false);
    check(!v.ok, "SELECT smuggling DML rejected");

    v = dbguard::checkQuery("INSERT INTO plugin_hello_items VALUES (1)",
                            id, false);
    check(!v.ok, "INSERT via db_query rejected");

    std::string big(70 * 1024, 'x');
    v = dbguard::checkQuery(big, id, false);
    check(!v.ok && v.err_code == dbguard::kErrTooLarge, "SQL >64KB rejected");

    v = dbguard::checkQuery("", id, false);
    check(!v.ok, "empty SQL rejected");

    v = dbguard::checkQuery("SELECT 'it''s a drop table' AS s", id, false);
    check(v.ok, "keyword inside string literal tolerated");
}

// ---- db_guard::checkExecute (Z05/Z06/Z08/Z09) ------------------------------
void testDbGuardExecute() {
    std::printf("[U2] db_guard checkExecute\n");
    const std::string id = "hello";
    auto v = dbguard::checkExecute(
        "INSERT INTO plugin_hello_items (a) VALUES (1)", id, false);
    check(v.ok, "INSERT own-prefix ok");

    v = dbguard::checkExecute("UPDATE plugin_hello_items SET a=2", id, false);
    check(v.ok, "UPDATE own-prefix ok");

    v = dbguard::checkExecute("DELETE FROM plugin_hello_items", id, false);
    check(v.ok, "DELETE own-prefix ok");

    v = dbguard::checkExecute("SELECT * FROM plugin_hello_items", id, false);
    check(!v.ok, "SELECT via db_execute rejected");

    v = dbguard::checkExecute("INSERT INTO plugin_other_items VALUES (1)",
                              id, false);
    check(!v.ok && v.err_code == dbguard::kErrForbidden,
          "cross-prefix INSERT rejected");

    v = dbguard::checkExecute("TRUNCATE plugin_hello_items", id, false);
    check(!v.ok && v.err_code == dbguard::kErrForbidden, "TRUNCATE rejected");

    v = dbguard::checkExecute("INSERT INTO plugin_kv (k,v) VALUES ('a','b')",
                              id, false);
    check(v.ok, "plugin_kv write allowed");
}

// ---- dbproto 帧编解码 ------------------------------------------------------
void testDbProto() {
    std::printf("[U3] db_proto frame codec\n");
    std::string payload = "{\"op\":\"query\",\"id\":7,\"sql\":\"SELECT 1\"}";
    std::string frame = dbproto::encodeFrame(payload);
    check(frame.size() == 8 + payload.size(), "frame size = 8 + payload");

    std::string buf = frame;
    std::string out;
    check(dbproto::takeFrame(buf, out) && out == payload,
          "frame roundtrip");
    check(buf.empty(), "buffer drained");

    // 粘包：两帧连发
    std::string p2 = "{\"op\":\"ping\",\"id\":8}";
    buf = frame + dbproto::encodeFrame(p2);
    check(dbproto::takeFrame(buf, out) && out == payload, "first of two frames");
    check(dbproto::takeFrame(buf, out) && out == p2, "second of two frames");

    // 半包：先喂 5 字节
    buf.assign(frame.data(), 5);
    check(!dbproto::takeFrame(buf, out), "partial header waits");
    buf.append(frame.data() + 5, frame.size() - 5);
    check(dbproto::takeFrame(buf, out) && out == payload, "completed frame ok");

    // 坏 magic → 清空缓冲（协议错位=断开）
    std::string bad = frame;
    bad[0] = 'X';
    buf = bad + frame;
    check(!dbproto::takeFrame(buf, out) && buf.empty(),
          "bad magic resets buffer");
}

// ---- ryerr RYP2 信封 --------------------------------------------------------
void testRyerr() {
    std::printf("[U4] ryerr envelope\n");
    std::string tid(20, 't');  // 超 16B → 截断
    std::string enc = ryerr::encode(ryerr::kPluginBadArg, 0x01, tid,
                                    "{\"reason\":\"x\"}");
    ryerr::Envelope env;
    check(ryerr::decode(enc, env), "decode ok");
    check(env.code == ryerr::kPluginBadArg && env.flags == 0x01,
          "code/flags preserved");
    check(env.trace_id.size() == 16, "trace_id truncated to 16B");
    check(env.payload == "{\"reason\":\"x\"}", "payload preserved");

    // 短 trace_id 补 0
    enc = ryerr::encode(1000, 0, "ab", "{}");
    check(ryerr::decode(enc, env) && env.trace_id.size() == 16 &&
              env.trace_id[0] == 'a' && env.trace_id[1] == 'b' &&
              env.trace_id[2] == '\0',
          "short trace_id zero-padded");

    // 截断包 / 错误魔数
    check(!ryerr::decode(enc.substr(0, enc.size() - 3), env),
          "truncated envelope rejected");
    std::string badmagic = enc;
    badmagic[0] = 'Z';
    check(!ryerr::decode(badmagic, env), "bad magic rejected");

    check(ryerr::errorClass(1500) == 1, "1xxx -> plugin class");
    check(ryerr::errorClass(2500) == 2, "2xxx -> platform class");
    check(ryerr::errorClass(5201) == 3, "5xxx -> data class");
}

// ---- metrics ----------------------------------------------------------------
void testMetrics() {
    std::printf("[U5] metrics\n");
    auto& m = supervisor::Metrics::instance();
    m.incCounter("test_counter_total", "{k=\"v\"}");
    m.incCounter("test_counter_total", "{k=\"v\"}");
    m.addGauge("test_gauge", "", 42.5);
    for (int i = 1; i <= 100; ++i)
        m.observeDuration("test_summary", "", static_cast<double>(i));

    std::string out = m.render();
    check(out.find("test_counter_total") != std::string::npos,
          "counter rendered");
    check(out.find("test_gauge") != std::string::npos &&
              out.find("42.5") != std::string::npos,
          "gauge rendered");
    check(out.find("quantile=\"0.5\"") != std::string::npos &&
              out.find("quantile=\"0.99\"") != std::string::npos,
          "summary quantiles rendered");

    auto snap = m.countersSnapshot();
    check(snap.count("test_counter_total|{k=\"v\"}") == 1 &&
              snap.at("test_counter_total|{k=\"v\"}") == 2.0,
          "countersSnapshot value");
}

// ---- audit_log ---------------------------------------------------------------
void testAudit() {
    std::printf("[U6] audit_log\n");
    namespace fs = std::filesystem;
    char pattern[] = "/tmp/ruoyi-audit-test-XXXXXX";
    char* p = ::mkdtemp(pattern);
    if (p == nullptr) { check(false, "mkdtemp"); return; }
    const fs::path dir(p);
    supervisor::auditInit(dir.string());
    supervisor::auditWrite("hello", "trace-1", "GET", "/greet", 200, 3, 1);
    supervisor::auditStateTransition("hello", 2, "Running", "Draining");

    // 找当天的 audit-*.jsonl
    bool found_write = false, found_trans = false;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() != ".jsonl") continue;
        std::ifstream in(e.path());
        std::string line;
        while (std::getline(in, line)) {
            if (line.find("\"trace-1\"") != std::string::npos)
                found_write = true;
            if (line.find("Draining") != std::string::npos)
                found_trans = true;
        }
    }
    check(found_write, "auditWrite appended JSONL line");
    check(found_trans, "auditStateTransition appended JSONL line");
    fs::remove_all(dir);
}

// ---- token 格式 ----------------------------------------------------------------
void testToken() {
    std::printf("[U7] sandbox token format\n");
    const std::string secret = "unit-test-secret";
    std::string t1 = supervisor::makeSandboxToken("hello", 3, secret);
    std::string t2 = supervisor::makeSandboxToken("hello", 3, secret);
    // pid:gen:ts:nonce:mac —— 5 段
    int cols = 0;
    for (char c : t1) if (c == ':') ++cols;
    check(cols == 4, "token has 5 colon-separated fields");
    check(t1.rfind("hello:3:", 0) == 0, "token embeds id:gen");
    check(t1 != t2, "nonce differs per issuance");
    // MAC 段 = hex(HMAC(secret, "hello|3|ts|nonce"))
    size_t last = t1.find_last_of(':');
    std::string mac = t1.substr(last + 1);
    std::string body = t1.substr(0, last);
    // 重建 msg = "id|gen|ts|nonce"（冒号换竖线）
    std::string rebuilt;
    for (char c : body) rebuilt += (c == ':') ? '|' : c;
    std::string expect = rycrypto::hexEncode(
        rycrypto::hmacSha256(secret, rebuilt));
    check(mac == expect, "token MAC verifies");
}

}  // namespace

int main() {
    std::printf("=== common unit tests ===\n");
    testDbGuardQuery();
    testDbGuardExecute();
    testDbProto();
    testRyerr();
    testMetrics();
    testAudit();
    testToken();
    std::printf("=== %d pass, %d fail ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
