//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   Json.cpp
//  模块:   examples/support（支撑层） / json（最小 JSON）
//  职责:   JSON 解析与序列化
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **解析用显式栈而非递归**：JSON 深度上限 64，递归不会爆栈，但显式栈
//      能让"深度超限"成为**可报告**的错误而不是崩溃。
//------------------------------------------------------------------------------
#include "Json.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace xgsupport {
namespace {

const JsonValue& NullValue() {
    static const JsonValue v;
    return v;
}

/// JSON 字符串转义（序列化侧）。
void EscapeTo(const std::string& s, std::string& out) {
    out.push_back('"');
    for (const char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                                  static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += buf;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    out.push_back('"');
}

/// 数字格式化：整数用 %.0f，其余用 %.17g（保证往返一致）。
void NumberTo(double d, std::string& out) {
    if (std::isfinite(d) && d == static_cast<double>(static_cast<int64_t>(d)) &&
        std::fabs(d) < 1e15) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.0f", d);
        out += buf;
        return;
    }
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.17g", d);
    out += buf;
}

/// 解析器（递归下降，深度受 kMaxDepth 限制）。
class Parser {
public:
    Parser(const std::string& text) : t_(text) {}

    bool parse(JsonValue& out, size_t& errPos, std::string& errMsg) {
        skipWs();
        if (!parseValue(out, 0)) {
            errPos = pos_;
            errMsg = msg_;
            return false;
        }
        skipWs();
        if (pos_ != t_.size()) {
            errPos = pos_;
            errMsg = "trailing characters after value";
            return false;
        }
        return true;
    }

private:
    void fail(const char* m) {
        if (msg_.empty()) {
            msg_ = m;
        }
    }

    void skipWs() {
        while (pos_ < t_.size()) {
            const char c = t_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > JsonValue::kMaxDepth) {
            fail("depth limit exceeded");
            return false;
        }
        if (++nodes_ > JsonValue::kMaxNodes) {
            fail("node limit exceeded");
            return false;
        }
        skipWs();
        if (pos_ >= t_.size()) {
            fail("unexpected end of input");
            return false;
        }
        const char c = t_[pos_];
        switch (c) {
            case '{': return parseObject(out, depth);
            case '[': return parseArray(out, depth);
            case '"': {
                std::string s;
                if (!parseString(s)) {
                    return false;
                }
                out = JsonValue(std::move(s));
                return true;
            }
            case 't':
                if (t_.compare(pos_, 4, "true") == 0) {
                    pos_ += 4;
                    out = JsonValue(true);
                    return true;
                }
                fail("invalid literal");
                return false;
            case 'f':
                if (t_.compare(pos_, 5, "false") == 0) {
                    pos_ += 5;
                    out = JsonValue(false);
                    return true;
                }
                fail("invalid literal");
                return false;
            case 'n':
                if (t_.compare(pos_, 4, "null") == 0) {
                    pos_ += 4;
                    out = JsonValue();
                    return true;
                }
                fail("invalid literal");
                return false;
            default:
                return parseNumber(out);
        }
    }

    bool parseObject(JsonValue& out, int depth) {
        ++pos_;  // '{'
        out = JsonValue::Object();
        skipWs();
        if (pos_ < t_.size() && t_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skipWs();
            if (pos_ >= t_.size() || t_[pos_] != '"') {
                fail("expected object key");
                return false;
            }
            std::string key;
            if (!parseString(key)) {
                return false;
            }
            skipWs();
            if (pos_ >= t_.size() || t_[pos_] != ':') {
                fail("expected ':'");
                return false;
            }
            ++pos_;
            JsonValue v;
            if (!parseValue(v, depth + 1)) {
                return false;
            }
            out.Set(key, std::move(v));
            skipWs();
            if (pos_ >= t_.size()) {
                fail("unterminated object");
                return false;
            }
            if (t_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (t_[pos_] == '}') {
                ++pos_;
                return true;
            }
            fail("expected ',' or '}'");
            return false;
        }
    }

    bool parseArray(JsonValue& out, int depth) {
        ++pos_;  // '['
        out = JsonValue::Array();
        skipWs();
        if (pos_ < t_.size() && t_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            JsonValue v;
            if (!parseValue(v, depth + 1)) {
                return false;
            }
            out.Push(std::move(v));
            skipWs();
            if (pos_ >= t_.size()) {
                fail("unterminated array");
                return false;
            }
            if (t_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (t_[pos_] == ']') {
                ++pos_;
                return true;
            }
            fail("expected ',' or ']'");
            return false;
        }
    }

    bool parseString(std::string& out) {
        ++pos_;  // opening quote
        out.clear();
        while (pos_ < t_.size()) {
            const char c = t_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= t_.size()) {
                break;
            }
            const char e = t_[pos_++];
            switch (e) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > t_.size()) {
                        fail("bad \\u escape");
                        return false;
                    }
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = t_[pos_ + static_cast<size_t>(i)];
                        cp <<= 4;
                        if (h >= '0' && h <= '9')      cp |= static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                        else { fail("bad \\u escape"); return false; }
                    }
                    pos_ += 4;
                    // 代理对 → UTF-8
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 6 <= t_.size() &&
                        t_[pos_] == '\\' && t_[pos_ + 1] == 'u') {
                        uint32_t lo = 0;
                        bool ok = true;
                        for (int i = 0; i < 4; ++i) {
                            const char h = t_[pos_ + 2u + static_cast<size_t>(i)];
                            lo <<= 4;
                            if (h >= '0' && h <= '9')      lo |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') lo |= static_cast<uint32_t>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') lo |= static_cast<uint32_t>(h - 'A' + 10);
                            else { ok = false; break; }
                        }
                        if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                            pos_ += 6;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                    }
                    if (cp < 0x80) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default:
                    fail("bad escape");
                    return false;
            }
        }
        fail("unterminated string");
        return false;
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (pos_ < t_.size() && (t_[pos_] == '-' || t_[pos_] == '+')) {
            ++pos_;
        }
        while (pos_ < t_.size() &&
               ((t_[pos_] >= '0' && t_[pos_] <= '9') || t_[pos_] == '.' ||
                t_[pos_] == 'e' || t_[pos_] == 'E' || t_[pos_] == '-' ||
                t_[pos_] == '+')) {
            ++pos_;
        }
        if (pos_ == start) {
            fail("invalid value");
            return false;
        }
        const std::string numText = t_.substr(start, pos_ - start);
        char* end = nullptr;
        const double d = std::strtod(numText.c_str(), &end);
        if (end == nullptr || *end != '\0') {
            fail("invalid number");
            return false;
        }
        out = JsonValue(d);
        return true;
    }

    const std::string& t_;
    size_t pos_ = 0;
    int nodes_ = 0;
    std::string msg_;
};

} // namespace

JsonValue JsonValue::Array() {
    JsonValue v;
    v.type_ = JsonType::Array;
    return v;
}

JsonValue JsonValue::Object() {
    JsonValue v;
    v.type_ = JsonType::Object;
    return v;
}

const JsonValue& JsonValue::At(size_t i) const {
    if (type_ != JsonType::Array || i >= arr_.size()) {
        return NullValue();
    }
    return arr_[i];
}

void JsonValue::Push(JsonValue v) {
    type_ = JsonType::Array;
    arr_.push_back(std::move(v));
}

const JsonValue& JsonValue::Get(const std::string& key) const {
    if (type_ != JsonType::Object) {
        return NullValue();
    }
    const auto it = obj_.find(key);
    return (it == obj_.end()) ? NullValue() : it->second;
}

bool JsonValue::Has(const std::string& key) const {
    return type_ == JsonType::Object && obj_.find(key) != obj_.end();
}

void JsonValue::Set(const std::string& key, JsonValue v) {
    type_ = JsonType::Object;
    obj_[key] = std::move(v);
}

void JsonValue::dumpTo(std::string& out, int indent, int depth) const {
    const bool pretty = indent > 0;
    const size_t width = indent > 0 ? static_cast<size_t>(indent) : 0u;
    const std::string pad = pretty ? std::string(width * (static_cast<size_t>(depth) + 1u), ' ')
                                    : std::string();
    const std::string padEnd = pretty ? std::string(width * static_cast<size_t>(depth), ' ')
                                      : std::string();
    switch (type_) {
        case JsonType::Null:   out += "null"; break;
        case JsonType::Bool:   out += bool_ ? "true" : "false"; break;
        case JsonType::Number: NumberTo(num_, out); break;
        case JsonType::String: EscapeTo(str_, out); break;
        case JsonType::Array:
            if (arr_.empty()) { out += "[]"; break; }
            out += '[';
            for (size_t i = 0; i < arr_.size(); ++i) {
                if (i > 0) { out += ','; }
                if (pretty) { out += '\n'; out += pad; }
                arr_[i].dumpTo(out, indent, depth + 1);
            }
            if (pretty) { out += '\n'; out += padEnd; }
            out += ']';
            break;
        case JsonType::Object:
            if (obj_.empty()) { out += "{}"; break; }
            out += '{';
            {
                bool first = true;
                for (const auto& kv : obj_) {
                    if (!first) { out += ','; }
                    first = false;
                    if (pretty) { out += '\n'; out += pad; }
                    EscapeTo(kv.first, out);
                    out += pretty ? ": " : ":";
                    kv.second.dumpTo(out, indent, depth + 1);
                }
            }
            if (pretty) { out += '\n'; out += padEnd; }
            out += '}';
            break;
    }
}

std::string JsonValue::Dump() const {
    std::string out;
    dumpTo(out, 0, 0);
    return out;
}

std::string JsonValue::DumpPretty(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

bool JsonValue::Parse(const std::string& text, JsonValue& out,
                      size_t& errorPos, std::string& errorMsg) {
    errorPos = static_cast<size_t>(-1);
    errorMsg.clear();
    Parser p(text);
    return p.parse(out, errorPos, errorMsg);
}

} // namespace xgsupport
