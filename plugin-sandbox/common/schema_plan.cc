#include "schema_plan.h"
#include "json.h"

#include <cmath>
#include <iomanip>
#include <initializer_list>
#include <locale>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace supervisor {
namespace {
using V = ryjson::Value;
using T = V::Type;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// Reject invalid UTF-8, lone surrogates and NUL (PostgreSQL text cannot store it).
bool validText(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        unsigned c = static_cast<unsigned char>(s[i++]);
        if (!c) return false;
        if (c < 128) continue;
        unsigned cp = 0, n = 0, min = 0;
        if (c >= 0xc2 && c <= 0xdf) { cp = c & 31; n = 1; min = 128; }
        else if (c >= 0xe0 && c <= 0xef) { cp = c & 15; n = 2; min = 2048; }
        else if (c >= 0xf0 && c <= 0xf4) { cp = c & 7; n = 3; min = 65536; }
        else return false;
        if (s.size() - i < n) return false;
        while (n--) {
            unsigned b = static_cast<unsigned char>(s[i++]);
            if ((b & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (b & 63);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    }
    return true;
}

// Bounded strict grammar before calling the deliberately permissive ryjson
// scalar parser. Containers retain ryjson Values, but duplicates never survive.
class Reader {
public:
    explicit Reader(const std::string& raw) : s(raw) {}
    V parse() {
        require(s.size() <= 256 * 1024, "JSON exceeds 256 KiB");
        V v = value(0, "");
        ws();
        require(p == s.size(), "trailing JSON data");
        return v;
    }
private:
    const std::string& s;
    size_t p = 0;
    void ws() { while (p < s.size() && (s[p]==' ' || s[p]=='\n' || s[p]=='\r' || s[p]=='\t')) ++p; }
    bool eat(char c) { ws(); if (p < s.size() && s[p] == c) { ++p; return true; } return false; }
    std::string string() {
        ws();
        size_t start = p;
        require(p < s.size() && s[p++] == '"', "expected JSON string");
        bool ended = false;
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') { ended = true; break; }
            if (c == '\\') { require(p < s.size(), "truncated string escape"); ++p; }
        }
        V v;
        require(ended && ryjson::parse(s.substr(start, p-start), v) && v.isString()
                && validText(v.str), "invalid JSON string/Unicode/NUL");
        return v.str;
    }
    V value(unsigned depth, const std::string& key) {
        ws();
        require(p < s.size(), "missing JSON value");
        char c = s[p];
        if (c == '{' || c == '[') {
            require(depth < 32, "JSON nesting exceeds 32");
            ++p;
            const bool object = c == '{';
            const char close = object ? '}' : ']';
            V v = object ? V::makeObject() : V::makeArray();
            std::set<std::string> keys;
            if (eat(close)) return v;
            do {
                std::string k;
                if (object) {
                    k = string();
                    require(keys.insert(k).second, "duplicate JSON key: " + k);
                    require(eat(':'), "missing JSON colon");
                }
                V child = value(depth + 1, k);
                if (object) v.obj.emplace_back(k, std::move(child));
                else v.arr.push_back(std::move(child));
                if (eat(close)) return v;
                require(eat(','), "missing JSON comma");
            } while (true);
        }
        if (c == '"') return V::makeString(string());
        const size_t start = p;
        while (p < s.size() && s[p]!=',' && s[p]!=']' && s[p]!='}' &&
               s[p]!=' ' && s[p]!='\t' && s[p]!='\r' && s[p]!='\n') ++p;
        const std::string token = s.substr(start, p-start);
        V v;
        if (token == "true" || token == "false" || token == "null") {
            require(ryjson::parse(token, v), "invalid JSON literal");
            return v;
        }
        static const std::regex number("-?(0|[1-9][0-9]*)(\\.[0-9]+)?([eE][+-]?[0-9]+)?");
        require(std::regex_match(token, number) && ryjson::parse(token, v) &&
                v.isNumber() && std::isfinite(v.num), "invalid/nonfinite JSON number");
        if (key == "table_count") {
            static const std::regex integer("0|[1-9][0-9]*");
            require(std::regex_match(token, integer), "table_count must be a strict nonnegative integer");
        }
        return v;
    }
};

void fields(const V& v, std::initializer_list<const char*> allowed) {
    require(v.isObject(), "expected object");
    for (const auto& kv : v.obj) {
        bool found = false;
        for (auto k : allowed) if (kv.first == k) found = true;
        require(found, "unknown field: " + kv.first);
    }
    if (const V* c = v.find("comment")) require(c->isString(), "comment must be string");
}
const V& field(const V& v, const char* k, T type) {
    const V* x = v.find(k);
    require(x && x->type == type, std::string("missing/invalid field: ") + k);
    return *x;
}
bool flag(const V& v, const char* k) {
    const V* x = v.find(k);
    require(!x || x->type == T::Bool, std::string(k) + " must be boolean");
    return x && x->b;
}
bool ident(const std::string& s, bool dash = false) {
    if (s.empty() || s.size() > 63 || s[0] < 'a' || s[0] > 'z') return false;
    for (char c : s) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || (dash && c == '-'))) return false;
    return true;
}
std::string qi(const std::string& s) { return "\"" + s + "\""; } // validated ASCII identifiers only
std::string literal(const std::string& s) {
    std::string out = "E'";
    for (char c : s) {
        if (c == '\\' || c == '\'') out += c;
        out += c;
    }
    return out + "'";
}
bool safeType(const std::string& t) {
    static const std::set<std::string> exact = {"bigserial", "serial", "smallserial", "bigint", "integer", "smallint", "real", "text", "bytea", "boolean", "date", "timestamptz", "jsonb", "double precision"};
    if (exact.count(t)) return true;
    std::smatch m;
    static const std::regex varchar("varchar\\(([1-9][0-9]{0,3})\\)");
    static const std::regex numeric("numeric\\(([1-9][0-9]?),((?:0|[1-9][0-9]?))\\)");
    if (std::regex_match(t, m, varchar)) return std::stoi(m[1].str()) <= 4096;
    if (std::regex_match(t, m, numeric)) {
        int p = std::stoi(m[1].str()), s = std::stoi(m[2].str());
        return p <= 38 && s <= p;
    }
    return false;
}
std::string defaultSql(const V& v, const std::string& type) {
    if (v.isString()) return literal(v.str);
    if (v.type == T::Null) return "NULL";
    if (v.type == T::Bool) return v.b ? "TRUE" : "FALSE";
    if (v.isNumber()) {
        require(std::isfinite(v.num), "default number must be finite");
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::setprecision(17) << v.num;
        return os.str();
    }
    fields(v, {"function"});
    require(field(v, "function", T::String).str == "now" && type == "timestamptz",
            "only {function:now} on timestamptz is supported");
    return "\"pg_catalog\".\"now\"()";
}

} // namespace

bool compileSchema(const std::string& schema_raw, const std::string& manifest_raw,
                   const std::string& plugin_id, const std::string& target_schema,
                   SchemaPlan& out, std::string& err) {
    try {
        require(ident(plugin_id, true) && ident("plugin_" + plugin_id, true), "invalid plugin identifier/role length");
        require(ident(target_schema), "invalid target schema identifier");
        const V schema = Reader(schema_raw).parse(), manifest = Reader(manifest_raw).parse();
        fields(schema, {"version", "backend", "tables", "migrations", "comment"});
        if (const V* backend = schema.find("backend"))
            require(backend->isString() && backend->str == "postgresql",
                    "this compiler only supports postgresql; no cross-database SQL conversion");
        require(manifest.isObject(), "manifest must be object");
        require(field(manifest, "id", T::String).str == plugin_id, "manifest plugin id mismatch");
        SchemaPlan plan;
        plan.version = field(schema, "version", T::String).str;
        require((plan.version == "0" || plan.version == "1") &&
                field(manifest, "schema_version", T::String).str == plan.version, "schema_version mismatch/unsupported version");
        if (const V* m = schema.find("migrations")) {
            require(m->isArray(), "migrations must be array");
            require(m->arr.empty(), "nonempty migrations require manual approval; no automatic migration SQL");
        }
        const auto& tables = field(schema, "tables", T::Array).arr;
        const auto& declared = field(manifest, "tables", T::Array).arr;
        const V& resources = field(manifest, "resources", T::Object);
        const double count = field(resources, "table_count", T::Number).num;
        require(count >= 0 && count <= 8 && std::floor(count) == count && count == tables.size(), "table_count must be integer 0..8 and match tables");
        require((plan.version == "0") == tables.empty(), "schema_version 0 requires no tables; version 1 requires tables");
        for (const char* k : {"shared_tables", "shared_tables_provide"}) {
            if (const V* shared = manifest.find(k)) {
                require(shared->isArray(), std::string(k) + " must be array");
                require(shared->arr.empty(), "shared scope requires DBA approval; unsupported");
            }
        }
        std::set<std::string> expected, actual, relations;
        for (const V& name : declared) require(name.isString() && expected.insert(name.str).second, "invalid/duplicate manifest table");
        require(declared.size() == tables.size(), "manifest table set mismatch");
        const std::string prefix = "plugin_" + plugin_id + "_";
        const std::string role = qi("plugin_" + plugin_id);
        const std::string setting = "\"pg_catalog\".\"current_setting\"('app.plugin_id', true)";
        for (const V& table : tables) {
            fields(table, {"name", "columns", "indexes", "comment", "rls"});
            const std::string name = field(table, "name", T::String).str;
            require(name.size() <= 63 && name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0, "invalid table prefix/length");
            for (size_t i = prefix.size(); i < name.size(); ++i) {
                const char c = name[i];
                require((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_', "invalid table suffix");
            }
            require(actual.insert(name).second && expected.count(name), "duplicate table/manifest table set mismatch");
            require(relations.insert(name).second, "relation name collision");
        }
        size_t table_number = 0;
        for (const V& table : tables) {
            const std::string name = field(table, "name", T::String).str;
            const std::string qualified = qi(target_schema) + "." + qi(name);
            if (const V* rls = table.find("rls")) {
                fields(*rls, {"enabled", "scope"});
                if (rls->find("enabled")) require(flag(*rls, "enabled"), "RLS cannot be disabled");
                if (const V* scope = rls->find("scope")) {
                    require(scope->isString(), "rls.scope must be string");
                    require(scope->str != "shared", "shared scope requires DBA approval; unsupported");
                    require(scope->str == "own", "unsupported rls.scope");
                }
            }
            const auto& columns = field(table, "columns", T::Array).arr;
            require(!columns.empty() && columns.size() <= 128, "columns must contain 1..128 entries");
            std::set<std::string> column_names = {"plugin_id"};
            std::vector<std::string> sequences;
            unsigned pk = 0, serial_number = 0;
            std::string sql = "CREATE TABLE " + qualified + " (\"plugin_id\" \"pg_catalog\".\"text\" NOT NULL DEFAULT " + setting;
            for (const V& column : columns) {
                fields(column, {"name", "type", "primary_key", "not_null", "unique", "default", "comment"});
                const std::string cn = field(column, "name", T::String).str;
                const std::string ct = field(column, "type", T::String).str;
                require(ident(cn) && column_names.insert(cn).second, "invalid/duplicate/reserved column name");
                require(safeType(ct), "unsafe/unsupported column type");
                const bool primary = flag(column, "primary_key"), not_null = flag(column, "not_null"), unique = flag(column, "unique");
                require(!primary || ++pk <= 1, "at most one primary key per table");
                const bool serial = ct == "serial" || ct == "bigserial" || ct == "smallserial";
                sql += ", " + qi(cn) + " ";
                if (serial) {
                    require(!column.find("default"), "serial cannot have explicit default");
                    // Explicit short names avoid PostgreSQL's implicit truncation/collision.
                    std::string sn = prefix + "s" + std::to_string(table_number) + "_" + std::to_string(serial_number++);
                    require(sn.size() <= 63 && relations.insert(sn).second, "sequence name length/collision");
                    const std::string sq = qi(target_schema) + "." + qi(sn);
                    plan.statements.push_back("CREATE SEQUENCE " + sq + " AS " + (ct == "bigserial" ? "bigint" : ct == "smallserial" ? "smallint" : "integer") + ";");
                    sql += (ct == "bigserial" ? "bigint" : ct == "smallserial" ? "smallint" : "integer");
                    sql += " NOT NULL DEFAULT \"pg_catalog\".\"nextval\"(" + literal(sq) + "::\"pg_catalog\".\"regclass\")";
                    sequences.push_back(sq);
                } else {
                    sql += ct;
                    if (not_null) sql += " NOT NULL";
                    if (const V* def = column.find("default")) sql += " DEFAULT " + defaultSql(*def, ct);
                }
                if (primary) sql += " PRIMARY KEY";
                if (unique) sql += " UNIQUE";
            }
            plan.statements.push_back(sql + ");");
            size_t seq_index = 0;
            for (const V& column : columns) {
                const std::string ct = field(column, "type", T::String).str;
                if (ct == "serial" || ct == "bigserial" || ct == "smallserial") {
                    plan.statements.push_back("ALTER SEQUENCE " + sequences[seq_index++] + " OWNED BY " + qualified + "." + qi(field(column, "name", T::String).str) + ";");
                }
            }
            if (const V* indexes = table.find("indexes")) {
                require(indexes->isArray() && indexes->arr.size() <= 16, "indexes must be array of at most 16");
                size_t index_number = 0;
                for (const V& index : indexes->arr) {
                    fields(index, {"columns", "unique", "comment"});
                    const auto& ic = field(index, "columns", T::Array).arr;
                    require(!ic.empty() && ic.size() <= 32, "index requires 1..32 columns");
                    const bool unique = flag(index, "unique");
                    std::set<std::string> seen;
                    std::string names;
                    for (const V& col : ic) {
                        require(col.isString() && column_names.count(col.str) && seen.insert(col.str).second, "index column missing/duplicate");
                        if (!names.empty()) names += ", ";
                        names += qi(col.str);
                    }
                    const std::string in = prefix + "i" + std::to_string(table_number) + "_" + std::to_string(index_number++);
                    require(in.size() <= 63 && relations.insert(in).second, "index name length/collision");
                    // PostgreSQL forbids schema-qualified index names here; ON is fully
                    // qualified and PostgreSQL places the index in that table's schema.
                    plan.statements.push_back(std::string("CREATE ") + (unique ? "UNIQUE " : "") + "INDEX " + qi(in) + " ON " + qualified + " (" + names + ");");
                }
            }
            plan.statements.push_back("ALTER TABLE " + qualified + " ENABLE ROW LEVEL SECURITY;");
            plan.statements.push_back("ALTER TABLE " + qualified + " FORCE ROW LEVEL SECURITY;");
            const std::string predicate = "\"plugin_id\" = " + setting;
            plan.statements.push_back("CREATE POLICY \"plugin_isolation\" ON " + qualified + " TO " + role + " USING (" + predicate + ") WITH CHECK (" + predicate + ");");
            plan.statements.push_back("GRANT SELECT, INSERT, UPDATE, DELETE ON TABLE " + qualified + " TO " + role + ";");
            for (const std::string& sq : sequences) plan.statements.push_back("GRANT USAGE, SELECT ON SEQUENCE " + sq + " TO " + role + ";");
            plan.tables.push_back(name);
            ++table_number;
        }
        out = std::move(plan);
        err.clear();
        return true;
    } catch (const std::exception& e) {
        err = std::string("schema plan: ") + e.what();
        return false;
    }
}
} // namespace supervisor
