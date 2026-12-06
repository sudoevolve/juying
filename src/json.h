// RFC8259 values, bounded allocations; upstream parsing tolerates a suffix/BOM.
#pragma once
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include "text.h"

namespace jy {
struct JVal {
    enum class T { Null, Boolean, Num, Str, Arr, Obj };
    T t = T::Null;
    bool b = false;
    double num = 0.0;
    std::string str; // Also stores the exact number lexeme, without a second allocation.
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;
    bool is_obj() const { return t == T::Obj; }
    bool is_arr() const { return t == T::Arr; }
    bool valid() const { return t != T::Null; }
    const JVal* find(const char* key) const {
        if (!is_obj()) return nullptr;
        const size_t len = std::strlen(key);
        for (const auto& kv : obj)
            if (kv.first.size() == len && !std::memcmp(kv.first.data(), key, len)) return &kv.second;
        return nullptr;
    }
    static std::string num_to_str(double v) {
        char buf[64];
#if !defined(_LIBCPP_VERSION)
        const auto result = std::to_chars(buf, buf + sizeof buf, std::isfinite(v) ? v : 0.0);
        return std::string(buf, result.ptr);
#else
        return std::string(buf, size_t(std::snprintf(buf, sizeof buf, "%.15g", std::isfinite(v) ? v : 0.0)));
#endif
    }
    std::string s(const char* key, const std::string& def = std::string()) const {
        const JVal* v = find(key);
        if (!v) return def;
        if (v->t == T::Str || (v->t == T::Num && !v->str.empty())) return v->str;
        if (v->t == T::Num) return num_to_str(v->num);
        return v->t == T::Boolean ? (v->b ? "1" : "0") : def;
    }
    double n(const char* key, double def = 0.0) const {
        const JVal* v = find(key);
        if (!v) return def;
        if (v->t == T::Num) return v->num;
        double d = def;
        if (v->t == T::Str) {
            const char* p = v->str.data(), *end = p + v->str.size();
            while (p < end && ascii_space(*p)) ++p;
            if (p < end && *p == '+') ++p;
            if (!parse_double(p, end, d, false)) return def;
        }
        return d;
    }
    int i(const char* key, int def = 0) const {
        const double d = n(key, def);
        return std::isfinite(d) && d >= (std::numeric_limits<int>::min)() && d <= (std::numeric_limits<int>::max)() ? static_cast<int>(d) : def;
    }
    const std::vector<JVal>& list() const {
        static const std::vector<JVal> empty;
        return is_arr() ? arr : empty;
    }
};
namespace detail {
struct Parser {
    const char* p;
    const char* e;
    bool relaxed = false, bad = false;
    size_t nodes = 0, bytes = 0;
    std::array<size_t, 65> object_hint{};
    // Shared across the entire tree, including keys and number lexemes.
    static constexpr size_t max_nodes = 200000, max_bytes = 16 * 1024 * 1024;
    void skip_ws() {
        for (;;) {
            while (p < e && ascii_space(*p)) ++p;
            if (!relaxed || e - p < 2 || *p != '/') return;
            if (p[1] == '/') {
                while (p < e && *p != '\n') ++p;
            } else if (p[1] == '*') {
                p += 2;
                while (e - p >= 2 && (p[0] != '*' || p[1] != '/')) ++p;
                if (e - p < 2) { bad = true; return; }
                p += 2;
            } else return;
        }
    }
    bool take(char c) {
        if (p == e || *p != c) return false;
        ++p;
        return true;
    }
    bool budget(size_t n) { return (bytes += n) <= max_bytes; }
    bool hex4(unsigned& cp) {
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            if (p == e) return false;
            const unsigned c = ascii_lower(static_cast<unsigned char>(*p++));
            if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return false;
            cp = cp * 16 + (c <= '9' ? c - '0' : c - 'a' + 10);
        }
        return true;
    }
    bool string(std::string& out) {
        if (!take('"')) return false;
        while (p < e) {
            const char* begin = p;
            for (;;) {
                p = text_span<false>(p, e);
                if (p == e || *p == '"' || *p == '\\') break;
                unsigned cp;
                do {
                    if (static_cast<unsigned char>(*p) < 32 || !utf8_next(p, e, cp)) return false;
                } while (p < e && static_cast<unsigned char>(*p) >= 128);
            }
            if (!budget(size_t(p - begin))) return false;
            out.append(begin, size_t(p - begin));
            if (take('"')) return true;
            if (!take('\\') || p == e || !budget(4)) return false;
            const char c = *p++;
            if (c == 'u') {
                unsigned cp, lo;
                if (!hex4(cp)) return false;
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (!take('\\') || !take('u') || !hex4(lo) || lo < 0xdc00 || lo > 0xdfff) return false;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + lo - 0xdc00;
                } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
                append_utf8(out, cp);
            } else {
                constexpr char escapes[] = "\"\\/bfnrt";
                const char* esc = c ? std::strchr(escapes, c) : nullptr;
                if (!esc) return false;
                out.push_back("\"\\/\b\f\n\r\t"[esc - escapes]);
            }
        }
        return false;
    }
    bool number(JVal& v) {
        const char* begin = p;
        take('-');
        const char* digits = p;
        if (!take('0')) while (p < e && *p >= '0' && *p <= '9') ++p;
        if (p == digits) return false;
        if (take('.')) {
            const char* fraction = p;
            while (p < e && *p >= '0' && *p <= '9') ++p;
            if (p == fraction) return false;
        }
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            const char* exponent = p;
            while (p < e && *p >= '0' && *p <= '9') ++p;
            if (p == exponent) return false;
        }
        // A suffix on a number token is not upstream trailing document garbage.
        if (p < e && !ascii_space(*p) && *p != ',' && *p != '}' && *p != ']' && !(relaxed && *p == '/')) return false;
        if (!budget(size_t(p - begin))) return false;
        if (!parse_double(begin, p, v.num, true)) return false;
        v.t = JVal::T::Num;
        v.str.assign(begin, size_t(p - begin));
        return true;
    }
    bool value(JVal& v, int depth) {
        if (depth > 64 || ++nodes > max_nodes) return false;
        skip_ws();
        if (p == e) return false;
        if (*p == '"') {
            v.t = JVal::T::Str;
            return string(v.str);
        }
        if (*p == '[' || *p == '{') {
            if (depth == 64) return false;
            const bool object = *p++ == '{';
            const char close = object ? '}' : ']';
            v.t = object ? JVal::T::Obj : JVal::T::Arr;
            skip_ws();
            if (take(close)) return true;
            if (object) v.obj.reserve(object_hint[size_t(depth)] ? object_hint[size_t(depth)] : 8);
            else v.arr.reserve(4);
            do {
                skip_ws();
                if (relaxed && p < e && *p == close) break;
                JVal* item;
                if (object) {
                    v.obj.emplace_back();
                    if (!string(v.obj.back().first)) return false;
                    skip_ws();
                    if (!take(':')) return false;
                    item = &v.obj.back().second;
                } else item = &v.arr.emplace_back();
                if (!value(*item, depth + 1)) return false;
                skip_ws();
                if (p < e && *p == close) break;
            } while (take(','));
            if (!take(close)) return false;
            if (object) object_hint[size_t(depth)] = v.obj.size();
            return true;
        }
        for (const char* literal : {"true", "false", "null"}) {
            const size_t n = std::strlen(literal);
            if (size_t(e - p) < n || std::memcmp(p, literal, n)) continue;
            p += n;
            v.t = literal[0] == 'n' ? JVal::T::Null : JVal::T::Boolean;
            v.b = literal[0] == 't';
            return true;
        }
        return number(v);
    }
};
inline bool parse_json(const std::string& text, JVal& out, std::string* err, bool strict, bool relaxed = false) {
    const char* begin = text.data() + (text.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0);
    Parser ps{begin, text.data() + text.size(), relaxed};
    out = JVal();
    bool ok = ps.value(out, 0);
    ps.skip_ws();
    ok = ok && !ps.bad && (!strict || ps.p == ps.e);
    if (err) *err = ok ? "" : "JSON 解析失败（偏移 " + std::to_string(ps.p - begin) + "）";
    if (!ok) out = JVal();
    return ok;
}
} // namespace detail
inline bool json_parse(const std::string& text, JVal& out, std::string* err = nullptr) { return detail::parse_json(text, out, err, false); }
inline bool json_parse_strict(const std::string& text, JVal& out, std::string* err = nullptr) { return detail::parse_json(text, out, err, true); }
} // namespace jy
