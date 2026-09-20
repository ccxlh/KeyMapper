// 极简 JSON 解析/序列化（UTF-8，仅覆盖本程序所需能力，Header-only）
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <utility>

namespace json {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;  // 保序

    Value() {}
    static Value make_null() { return Value(); }
    static Value make_bool(bool v) { Value x; x.type = Bool; x.b = v; return x; }
    static Value make_number(double v) { Value x; x.type = Number; x.num = v; return x; }
    static Value make_string(const std::string& s) { Value x; x.type = String; x.str = s; return x; }
    static Value make_array() { Value x; x.type = Array; return x; }
    static Value make_object() { Value x; x.type = Object; return x; }

    const Value* get(const char* key) const {
        if (type != Object) return nullptr;
        for (const auto& kv : obj)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    bool is_int() const { return type == Number && num == (double)(int64_t)num; }
    int as_int() const { return (int)num; }
    void set(const char* key, Value v) {
        for (auto& kv : obj) {
            if (kv.first == key) { kv.second = std::move(v); return; }
        }
        obj.emplace_back(key, std::move(v));
    }
};

namespace detail {

const char* skip_ws(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// \uXXXX -> UTF-8（含代理对）
void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

// 解析字符串；返回指向结束引号后的位置；失败返回 nullptr
const char* parse_string(const char* p, const char* end, std::string& out) {
    if (p >= end || *p != '"') return nullptr;
    p++;
    while (p < end) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') return p + 1;
        if (c == '\\') {
            p++;
            if (p >= end) return nullptr;
            switch (*p) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    if (p + 5 > end) return nullptr;
                    int h1 = hex_val(p[1]), h2 = hex_val(p[2]), h3 = hex_val(p[3]), h4 = hex_val(p[4]);
                    if (h1 < 0 || h2 < 0 || h3 < 0 || h4 < 0) return nullptr;
                    uint32_t cp = (uint32_t)((h1 << 12) | (h2 << 8) | (h3 << 4) | h4);
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {  // 高位代理
                        if (p + 6 <= end && p[1] == '\\' && p[2] == 'u') {
                            int l1 = hex_val(p[3]), l2 = hex_val(p[4]), l3 = hex_val(p[5]), l4 = hex_val(p[6]);
                            if (l1 >= 0 && l2 >= 0 && l3 >= 0 && l4 >= 0) {
                                uint32_t lo = (uint32_t)((l1 << 12) | (l2 << 8) | (l3 << 4) | l4);
                                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                    p += 6;
                                }
                            }
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return nullptr;
            }
            p++;
        } else if (c < 0x20) {
            return nullptr;  // 控制字符必须转义
        } else {
            out += (char)c;
            p++;
        }
    }
    return nullptr;
}

const char* parse_value(const char* p, const char* end, Value& out);

const char* parse_number(const char* p, const char* end, Value& out) {
    const char* s = p;
    if (p < end && (*p == '-' || *p == '+')) p++;
    bool any = false;
    while (p < end && *p >= '0' && *p <= '9') { p++; any = true; }
    if (!any) return nullptr;
    if (p < end && *p == '.') {
        p++;
        while (p < end && *p >= '0' && *p <= '9') p++;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < end && (*p == '+' || *p == '-')) p++;
        while (p < end && *p >= '0' && *p <= '9') p++;
    }
    std::string tmp(s, p - s);
    out = Value::make_number(std::strtod(tmp.c_str(), nullptr));
    return p;
}

const char* parse_value(const char* p, const char* end, Value& out) {
    p = skip_ws(p, end);
    if (p >= end) return nullptr;
    char c = *p;
    if (c == '{') {
        out = Value::make_object();
        p = skip_ws(p + 1, end);
        if (p < end && *p == '}') return p + 1;
        while (p < end) {
            p = skip_ws(p, end);
            std::string key;
            p = parse_string(p, end, key);
            if (!p) return nullptr;
            p = skip_ws(p, end);
            if (p >= end || *p != ':') return nullptr;
            p = skip_ws(p + 1, end);
            Value v;
            p = parse_value(p, end, v);
            if (!p) return nullptr;
            out.obj.emplace_back(std::move(key), std::move(v));
            p = skip_ws(p, end);
            if (p >= end) return nullptr;
            if (*p == ',') { p++; continue; }
            if (*p == '}') return p + 1;
            return nullptr;
        }
        return nullptr;
    } else if (c == '[') {
        out = Value::make_array();
        p = skip_ws(p + 1, end);
        if (p < end && *p == ']') return p + 1;
        while (p < end) {
            Value v;
            p = parse_value(p, end, v);
            if (!p) return nullptr;
            out.arr.push_back(std::move(v));
            p = skip_ws(p, end);
            if (p >= end) return nullptr;
            if (*p == ',') { p++; continue; }
            if (*p == ']') return p + 1;
            return nullptr;
        }
        return nullptr;
    } else if (c == '"') {
        std::string s;
        p = parse_string(p, end, s);
        if (!p) return nullptr;
        out = Value::make_string(s);
        return p;
    } else if (c == 't') {
        if (end - p >= 4 && std::memcmp(p, "true", 4) == 0) { out = Value::make_bool(true); return p + 4; }
        return nullptr;
    } else if (c == 'f') {
        if (end - p >= 5 && std::memcmp(p, "false", 5) == 0) { out = Value::make_bool(false); return p + 5; }
        return nullptr;
    } else if (c == 'n') {
        if (end - p >= 4 && std::memcmp(p, "null", 4) == 0) { out = Value::make_null(); return p + 4; }
        return nullptr;
    } else {
        return parse_number(p, end, out);
    }
}

void escape_string(std::string& out, const std::string& s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    out += '"';
}

void stringify(const Value& v, std::string& out, int indent, int depth) {
    switch (v.type) {
        case Value::Null: out += "null"; break;
        case Value::Bool: out += v.b ? "true" : "false"; break;
        case Value::Number: {
            if (v.is_int()) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%lld", (long long)(int64_t)v.num);
                out += buf;
            } else {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%.17g", v.num);
                out += buf;
            }
            break;
        }
        case Value::String: escape_string(out, v.str); break;
        case Value::Array: {
            if (v.arr.empty()) { out += "[]"; break; }
            out += '[';
            for (size_t i = 0; i < v.arr.size(); i++) {
                if (i) out += ',';
                if (indent >= 0) { out += '\n'; out.append((depth + 1) * (size_t)indent, ' '); }
                stringify(v.arr[i], out, indent, depth + 1);
            }
            if (indent >= 0) { out += '\n'; out.append(depth * (size_t)indent, ' '); }
            out += ']';
            break;
        }
        case Value::Object: {
            if (v.obj.empty()) { out += "{}"; break; }
            out += '{';
            for (size_t i = 0; i < v.obj.size(); i++) {
                if (i) out += ',';
                if (indent >= 0) { out += '\n'; out.append((depth + 1) * (size_t)indent, ' '); }
                escape_string(out, v.obj[i].first);
                out += indent >= 0 ? ": " : ":";
                stringify(v.obj[i].second, out, indent, depth + 1);
            }
            if (indent >= 0) { out += '\n'; out.append(depth * (size_t)indent, ' '); }
            out += '}';
            break;
        }
    }
}

}  // namespace detail

// 解析完整 JSON 文档，成功返回 true
inline bool parse(const std::string& text, Value& out) {
    const char* p = detail::parse_value(text.data(), text.data() + text.size(), out);
    if (!p) return false;
    p = detail::skip_ws(p, text.data() + text.size());
    return p == text.data() + text.size();
}

inline std::string stringify(const Value& v, int indent = 2) {
    std::string out;
    detail::stringify(v, out, indent, 0);
    return out;
}

}  // namespace json
