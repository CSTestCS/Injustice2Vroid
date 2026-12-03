#include "Json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace i2v {

namespace {

struct Parser {
    const std::string& s;
    size_t p = 0;

    [[noreturn]] void fail(const char* msg) {
        throw std::runtime_error(std::string("JSON parse error at offset ") + std::to_string(p) + ": " + msg);
    }
    void ws() {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) ++p;
    }
    bool lit(const char* word) {
        size_t n = std::char_traits<char>::length(word);
        if (s.compare(p, n, word) == 0) { p += n; return true; }
        return false;
    }
    static void utf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) out += char(cp);
        else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
        else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
    }
    uint32_t hex4() {
        if (p + 4 > s.size()) fail("truncated \\u escape");
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[p++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else fail("bad hex digit");
        }
        return v;
    }
    std::string str() {
        if (s[p] != '"') fail("expected string");
        ++p;
        std::string out;
        while (true) {
            if (p >= s.size()) fail("unterminated string");
            char c = s[p++];
            if (c == '"') break;
            if (c != '\\') { out += c; continue; }
            if (p >= s.size()) fail("bad escape");
            char e = s[p++];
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
                    uint32_t cp = hex4();
                    if (cp >= 0xD800 && cp < 0xDC00 && p + 1 < s.size() && s[p] == '\\' && s[p + 1] == 'u') {
                        p += 2;
                        uint32_t lo = hex4();
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8(out, cp);
                    break;
                }
                default: fail("unknown escape");
            }
        }
        return out;
    }
    Json value(int depth) {
        if (depth > 256) fail("nesting too deep");
        ws();
        if (p >= s.size()) fail("unexpected end");
        char c = s[p];
        if (c == '{') {
            ++p;
            Json o = Json::object();
            ws();
            if (p < s.size() && s[p] == '}') { ++p; return o; }
            while (true) {
                ws();
                std::string k = str();
                ws();
                if (p >= s.size() || s[p] != ':') fail("expected ':'");
                ++p;
                o.set(k, value(depth + 1));
                ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == '}') { ++p; return o; }
                fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++p;
            Json a = Json::array();
            ws();
            if (p < s.size() && s[p] == ']') { ++p; return a; }
            while (true) {
                a.push(value(depth + 1));
                ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == ']') { ++p; return a; }
                fail("expected ',' or ']'");
            }
        }
        if (c == '"') return Json(str());
        if (lit("true")) return Json(true);
        if (lit("false")) return Json(false);
        if (lit("null")) return Json();
        if (c == '-' || (c >= '0' && c <= '9')) {
            const char* begin = s.c_str() + p;
            char* end = nullptr;
            double d = std::strtod(begin, &end);
            if (end == begin) fail("bad number");
            p += size_t(end - begin);
            return Json(d);
        }
        fail("unexpected character");
    }
};

void escapeTo(std::string& out, const std::string& v) {
    out += '"';
    for (unsigned char c : v) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out += char(c);
                }
        }
    }
    out += '"';
}

}  // namespace

Json Json::parse(const std::string& text) {
    Parser ps{text};
    // Skip UTF-8 BOM if present.
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) ps.p = 3;
    Json v = ps.value(0);
    ps.ws();
    if (ps.p != text.size()) ps.fail("trailing characters");
    return v;
}

bool Json::has(const std::string& key) const {
    if (type_ != Type::Object) return false;
    for (auto& kv : obj_) if (kv.first == key) return true;
    return false;
}

const Json& Json::operator[](const std::string& key) const {
    if (type_ == Type::Object)
        for (auto& kv : obj_) if (kv.first == key) return kv.second;
    return null();
}

Json& Json::set(const std::string& key, Json v) {
    if (type_ != Type::Object) *this = object();
    for (auto& kv : obj_) if (kv.first == key) { kv.second = std::move(v); return kv.second; }
    obj_.emplace_back(key, std::move(v));
    return obj_.back().second;
}

Json& Json::at(const std::string& key) {
    if (type_ != Type::Object) *this = object();
    for (auto& kv : obj_) if (kv.first == key) return kv.second;
    obj_.emplace_back(key, Json());
    return obj_.back().second;
}

void Json::erase(const std::string& key) {
    for (auto it = obj_.begin(); it != obj_.end(); ++it)
        if (it->first == key) { obj_.erase(it); return; }
}

std::string Json::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

void Json::dumpTo(std::string& out, int indent, int depth) const {
    auto nl = [&](int d) {
        if (indent <= 0) return;
        out += '\n';
        out.append(size_t(d * indent), ' ');
    };
    switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += bool_ ? "true" : "false"; break;
        case Type::Number: {
            if (std::isfinite(num_) && num_ == std::floor(num_) && std::fabs(num_) < 1e15) {
                out += std::to_string((long long)num_);
            } else if (!std::isfinite(num_)) {
                out += "0";
            } else {
                char buf[32];
                std::snprintf(buf, sizeof buf, "%.6g", num_);
                out += buf;
            }
            break;
        }
        case Type::String: escapeTo(out, str_); break;
        case Type::Array: {
            if (arr_.empty()) { out += "[]"; break; }
            // Short numeric arrays (colours, vectors) stay on one line.
            bool inlineArr = arr_.size() <= 4;
            for (auto& v : arr_) if (!v.isNumber()) inlineArr = false;
            out += '[';
            for (size_t k = 0; k < arr_.size(); ++k) {
                if (k) out += inlineArr ? ", " : ",";
                if (!inlineArr) nl(depth + 1);
                arr_[k].dumpTo(out, indent, depth + 1);
            }
            if (!inlineArr) nl(depth);
            out += ']';
            break;
        }
        case Type::Object: {
            if (obj_.empty()) { out += "{}"; break; }
            out += '{';
            for (size_t k = 0; k < obj_.size(); ++k) {
                if (k) out += ',';
                nl(depth + 1);
                escapeTo(out, obj_[k].first);
                out += indent > 0 ? ": " : ":";
                obj_[k].second.dumpTo(out, indent, depth + 1);
            }
            nl(depth);
            out += '}';
            break;
        }
    }
}

bool jsonFloats(const Json& j, float* out, size_t n) {
    if (!j.isArray() || j.size() < n) return false;
    for (size_t k = 0; k < n; ++k) out[k] = j[k].f(out[k]);
    return true;
}

Json jsonFromFloats(const float* v, size_t n) {
    Json a = Json::array();
    for (size_t k = 0; k < n; ++k) a.push(Json(double(std::round(v[k] * 10000.0f) / 10000.0f)));
    return a;
}

}  // namespace i2v
