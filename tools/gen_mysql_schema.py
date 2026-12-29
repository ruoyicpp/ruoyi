#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
gen_mysql_schema.py — 从 src/common/DatabaseInit.cc 提取 PostgreSQL 方言的
CREATE TABLE / INSERT 种子数据，转换为 MySQL 语法，输出 sql/mysql_schema.sql。

用法：python3 tools/gen_mysql_schema.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src/common/DatabaseInit.cc"
OUT = ROOT / "sql/mysql_schema.sql"


def extract_literals(text: str):
    """提取 C++ 字符串字面量：R"(...)" 原始串 + 普通 "..." 串（含转义）。"""
    lits = []
    i = 0
    n = len(text)
    while i < n:
        # 原始字符串 R"(...)"
        m = re.match(r'R"\((.*?)\)"', text[i:], re.DOTALL)
        if m:
            lits.append(m.group(1))
            i += m.end()
            continue
        # 普通字符串 "..."（处理 \\ 和 \" 转义）
        if text[i] == '"':
            j = i + 1
            buf = []
            while j < n:
                c = text[j]
                if c == '\\' and j + 1 < n:
                    buf.append(text[j:j+2])
                    j += 2
                    continue
                if c == '"':
                    break
                buf.append(c)
                j += 1
            s = ''.join(buf)
            # 反转义常见序列
            s = s.replace('\\"', '"').replace("\\'", "'").replace('\\n', '\n')
            lits.append(s)
            i = j + 1
            continue
        i += 1
    return lits


def func_body(src: str, signature: str) -> str:
    """截取形如 `... DatabaseInit::funcName(...) {` 到下一个顶层 `}` 的函数体。"""
    start = src.find(signature)
    if start < 0:
        raise RuntimeError(f"function not found: {signature}")
    # 找函数体第一个 {
    brace = src.find('{', start)
    depth = 0
    for i in range(brace, len(src)):
        if src[i] == '{':
            depth += 1
        elif src[i] == '}':
            depth -= 1
            if depth == 0:
                return src[brace:i]
    raise RuntimeError("unbalanced braces")


# ---------------------------------------------------------------------------
# PG → MySQL 转换
# ---------------------------------------------------------------------------

def convert_ddl(sql: str) -> str:
    s = sql.strip()
    if not s:
        return s
    # 跳过迁移用 DO $$ ... $$ 块与纯 ALTER（全新导入不需要）
    up = s.upper()
    if up.startswith('DO ') or up.startswith('ALTER '):
        return ''

    s = re.sub(r'\bBIGSERIAL\b', 'BIGINT AUTO_INCREMENT', s)
    s = re.sub(r'\bSERIAL\b', 'INT AUTO_INCREMENT', s)
    s = re.sub(r'\bBOOLEAN\b', 'TINYINT(1)', s)
    s = re.sub(r'\bDOUBLE\s+PRECISION\b', 'DOUBLE', s, flags=re.I)
    # TIMESTAMP → DATETIME（避免 2038 上限；DEFAULT NOW() 仍合法）
    s = re.sub(r'\bTIMESTAMP\b(?!\s*\()', 'DATETIME', s)
    # 布尔默认值
    s = re.sub(r'\bDEFAULT\s+TRUE\b', 'DEFAULT 1', s, flags=re.I)
    s = re.sub(r'\bDEFAULT\s+FALSE\b', 'DEFAULT 0', s, flags=re.I)
    s = re.sub(r'\bTRUE\b', '1', s)
    s = re.sub(r'\bFALSE\b', '0', s)
    # PG 的 "public"."schema" 不需要；类型转换 :: 不会出现在 DDL
    # MySQL 不支持 CREATE INDEX IF NOT EXISTS → 去掉（全新导入无冲突）
    s = re.sub(r'^(CREATE\s+(?:UNIQUE\s+)?INDEX)\s+IF\s+NOT\s+EXISTS\s+',
               r'\1 ', s, flags=re.I)
    return s


def convert_dml(sql: str) -> str:
    s = sql.strip()
    if not s:
        return s
    up = s.upper()
    if not (up.startswith('INSERT') or up.startswith('DELETE') or up.startswith('UPDATE')):
        return ''

    # DELETE ... WHERE x NOT IN (SELECT ... 同表) — MySQL 限制，包一层派生表
    if up.startswith('DELETE') and re.search(r'NOT\s+IN\s*\(\s*SELECT', s, re.I):
        def wrap(m):
            inner = m.group(1)
            return f"NOT IN (SELECT * FROM ({inner}) _t)"
        s = re.sub(r'NOT\s+IN\s*\(\s*(SELECT[^()]*(?:\([^()]*\)[^()]*)*)\)', wrap, s, flags=re.I)

    # ON CONFLICT [(cols)] DO NOTHING → 移除 + INSERT→INSERT IGNORE
    # （列清单可选：PG 允许 ON CONFLICT DO NOTHING 不带列）
    if re.search(r'ON\s+CONFLICT\s*(\([^)]*\))?\s+DO\s+NOTHING', s, re.I):
        s = re.sub(r'\s+ON\s+CONFLICT\s*(\([^)]*\))?\s+DO\s+NOTHING', '', s, flags=re.I)
        m = re.match(r'\s*INSERT\s+INTO', s, re.I)
        if m:
            s = s[:m.start()] + 'INSERT IGNORE INTO' + s[m.end():]

    # ON CONFLICT (cols) DO UPDATE SET a = EXCLUDED.a → ON DUPLICATE KEY UPDATE
    s = re.sub(r'ON\s+CONFLICT\s*\([^)]*\)\s+DO\s+UPDATE\s+SET',
               'ON DUPLICATE KEY UPDATE', s, flags=re.I)
    s = re.sub(r'EXCLUDED\.(\w+)', r'VALUES(\1)', s, flags=re.I)

    # NOW() 保留（MySQL 原生支持）；布尔字面量 → 1/0
    s = re.sub(r'\bTRUE\b', '1', s)
    s = re.sub(r'\bFALSE\b', '0', s)
    # PG 的 't'/'f' 布尔文本在种子里一般不存在；保守不处理
    return s


def main():
    src = SRC.read_text(encoding='utf-8')

    ddl_body = func_body(src, 'DatabaseInit::getCreateTableSqls')
    dml_body = func_body(src, 'DatabaseInit::getInitDataSqls')

    ddl_stmts, dml_stmts = [], []
    for lit in extract_literals(ddl_body):
        c = convert_ddl(lit)
        if c:
            ddl_stmts.append(c)
    for lit in extract_literals(dml_body):
        c = convert_dml(lit)
        if c:
            dml_stmts.append(c)

    # 去重（保持顺序）
    def dedup(xs):
        seen, out = set(), []
        for x in xs:
            k = re.sub(r'\s+', ' ', x).strip()
            if k not in seen:
                seen.add(k)
                out.append(x.strip().rstrip(';') + ';')
        return out

    ddl_stmts, dml_stmts = dedup(ddl_stmts), dedup(dml_stmts)

    header = f"""-- ============================================================
-- ruoyi-cpp MySQL 全量初始化脚本
-- 由 tools/gen_mysql_schema.py 从 src/common/DatabaseInit.cc 生成
-- 生成时间：自动生成，请勿手改（改源码后重新运行脚本）
--
-- 使用方法：
--   mysql -u root -p <DATABASE> < sql/mysql_schema.sql
-- 或在 mysql 客户端内：  source /path/to/sql/mysql_schema.sql
--
-- 统计：DDL {len(ddl_stmts)} 条，DML {len(dml_stmts)} 条
-- 注意：cfgOverrideSqls() 的动态配置覆盖项为运行时生成，未包含在本文件。
-- ============================================================
SET NAMES utf8mb4;
SET FOREIGN_KEY_CHECKS = 0;

-- ------------------------- DDL -------------------------
"""
    footer = """
SET FOREIGN_KEY_CHECKS = 1;
"""

    body = []
    for s in ddl_stmts:
        body.append(s)
    body.append("-- ------------------------- 种子数据 -------------------------")
    for s in dml_stmts:
        body.append(s)

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(header + "\n".join(body) + "\n" + footer, encoding='utf-8')
    print(f"[OK] {OUT}  DDL={len(ddl_stmts)} DML={len(dml_stmts)}")


if __name__ == '__main__':
    sys.exit(main())
