// ============================================================================
// json.h — 最小 JSON 解析/序列化（自包含，无第三方依赖）
// 用途：宿主配置文件、JWT payload、日志构造。
// ============================================================================
#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace ryjson {

class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;  // 保序

    static Value makeObject() { Value v; v.type = Type::Object; return v; }
    static Value makeArray()  { Value v; v.type = Type::Array;  return v; }
    static Value makeString(std::string s) {
        Value v; v.type = Type::String; v.str = std::move(s); return v;
    }
    static Value makeNumber(double n) { Value v; v.type = Type::Number; v.num = n; return v; }
    static Value makeBool(bool x) { Value v; v.type = Type::Bool; v.b = x; return v; }

    bool isObject() const { return type == Type::Object; }
    bool isArray()  const { return type == Type::Array; }
    bool isString() const { return type == Type::String; }
    bool isNumber() const { return type == Type::Number; }

    Value* find(const std::string& k) {
        if (type != Type::Object) return nullptr;
        for (auto& kv : obj) if (kv.first == k) return &kv.second;
        return nullptr;
    }
    const Value* find(const std::string& k) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : obj) if (kv.first == k) return &kv.second;
        return nullptr;
    }

    Value& set(const std::string& k, Value v) {
        if (type != Type::Object) { type = Type::Object; obj.clear(); }
        for (auto& kv : obj) {
            if (kv.first == k) { kv.second = std::move(v); return kv.second; }
        }
        obj.emplace_back(k, std::move(v));
        return obj.back().second;
    }

    std::string getString(const std::string& def = "") const {
        return type == Type::String ? str : def;
    }
    long getInt(long def = 0) const {
        return type == Type::Number ? static_cast<long>(num) : def;
    }
    bool getBool(bool def = false) const {
        return type == Type::Bool ? b : def;
    }
};

// ---------------------------------------------------------------------------
// 解析
// ---------------------------------------------------------------------------
namespace detail {

inline void encodeUtf8(unsigned cp, std::string& out) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

class Parser {
public:
    Parser(const char* p, const char* end) : p_(p), end_(end) {}

    bool parse(Value& out) {
        skipWs();
        if (!parseValue(out)) return false;
        skipWs();
        return p_ == end_;  // 尾部不允许有多余内容
    }

private:
    const char* p_;
    const char* end_;

    void skipWs() {
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\n' || *p_ == '\r')) ++p_;
    }
    bool eat(char c) {
        if (p_ < end_ && *p_ == c) { ++p_; return true; }
        return false;
    }
    bool literal(const char* s) {
        size_t n = std::strlen(s);
        if (static_cast<size_t>(end_ - p_) >= n && std::memcmp(p_, s, n) == 0) {
            p_ += n;
            return true;
        }
        return false;
    }

    bool parseValue(Value& v) {
        if (p_ >= end_) return false;
        char c = *p_;
        if (c == '{') return parseObject(v);
        if (c == '[') return parseArray(v);
        if (c == '"') { v.type = Value::Type::String; return parseString(v.str); }
        if (c == 't') { if (literal("true"))  { v = Value::makeBool(true);  return true; } return false; }
        if (c == 'f') { if (literal("false")) { v = Value::makeBool(false); return true; } return false; }
        if (c == 'n') { if (literal("null"))  { v.type = Value::Type::Null; return true; } return false; }
        return parseNumber(v);
    }

    bool parseNumber(Value& v) {
        const char* start = p_;
        if (p_ < end_ && *p_ == '-') ++p_;
        while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        if (p_ < end_ && *p_ == '.') {
            ++p_;
            while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        }
        if (p_ < end_ && (*p_ == 'e' || *p_ == 'E')) {
            ++p_;
            if (p_ < end_ && (*p_ == '+' || *p_ == '-')) ++p_;
            while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        }
        if (p_ == start) return false;
        std::string tmp(start, p_);
        char* endptr = nullptr;
        v = Value::makeNumber(std::strtod(tmp.c_str(), &endptr));
        return endptr != nullptr && *endptr == '\0';
    }

    bool parseHex4(unsigned& out) {
        if (end_ - p_ < 4) return false;
        unsigned v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = *p_++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        out = v;
        return true;
    }

    bool parseString(std::string& out) {
        if (!eat('"')) return false;
        out.clear();
        while (p_ < end_) {
            char c = *p_++;
            if (c == '"') return true;
            if (c == '\\') {
                if (p_ >= end_) return false;
                char e = *p_++;
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        unsigned cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF && end_ - p_ >= 2 &&
                            p_[0] == '\\' && p_[1] == 'u') {
                            p_ += 2;
                            unsigned lo = 0;
                            if (!parseHex4(lo)) return false;
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            } else {
                                return false;
                            }
                        }
                        encodeUtf8(cp, out);
                        break;
                    }
                    default: return false;
                }
            } else if (static_cast<unsigned char>(c) < 0x20) {
                return false;  // 控制字符必须转义
            } else {
                out += c;
            }
        }
        return false;
    }

    bool parseArray(Value& v) {
        if (!eat('[')) return false;
        v = Value::makeArray();
        skipWs();
        if (eat(']')) return true;
        while (true) {
            Value item;
            skipWs();
            if (!parseValue(item)) return false;
            v.arr.push_back(std::move(item));
            skipWs();
            if (eat(',')) continue;
            return eat(']');
        }
    }

    bool parseObject(Value& v) {
        if (!eat('{')) return false;
        v = Value::makeObject();
        skipWs();
        if (eat('}')) return true;
        while (true) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (!eat(':')) return false;
            Value item;
            skipWs();
            if (!parseValue(item)) return false;
            v.obj.emplace_back(std::move(key), std::move(item));
            skipWs();
            if (eat(',')) continue;
            return eat('}');
        }
    }
};

inline void dumpString(const std::string& s, std::string& out) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

inline void dumpImpl(const Value& v, std::string& out) {
    char buf[64];
    switch (v.type) {
        case Value::Type::Null: out += "null"; break;
        case Value::Type::Bool: out += v.b ? "true" : "false"; break;
        case Value::Type::Number:
            if (std::isfinite(v.num) && v.num == std::floor(v.num) &&
                std::fabs(v.num) < 9.0e15) {
                std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v.num));
            } else {
                std::snprintf(buf, sizeof(buf), "%.17g", v.num);
            }
            out += buf;
            break;
        case Value::Type::String: dumpString(v.str, out); break;
        case Value::Type::Array:
            out += '[';
            for (size_t i = 0; i < v.arr.size(); ++i) {
                if (i) out += ',';
                dumpImpl(v.arr[i], out);
            }
            out += ']';
            break;
        case Value::Type::Object:
            out += '{';
            for (size_t i = 0; i < v.obj.size(); ++i) {
                if (i) out += ',';
                dumpString(v.obj[i].first, out);
                out += ':';
                dumpImpl(v.obj[i].second, out);
            }
            out += '}';
            break;
    }
}

}  // namespace detail

inline bool parse(const std::string& text, Value& out) {
    detail::Parser p(text.data(), text.data() + text.size());
    return p.parse(out);
}

inline std::string dump(const Value& v) {
    std::string out;
    detail::dumpImpl(v, out);
    return out;
}

}  // namespace ryjson
