// Shared UTF-8, display-text and URL primitives.
#pragma once
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#endif

namespace jy {
inline bool ascii_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
inline unsigned char ascii_lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
inline bool ascii_letter(unsigned char c) { return ascii_lower(c) >= 'a' && ascii_lower(c) <= 'z'; }

// Skip ordinary bytes in blocks; the scalar tail also serves non-SSE2 targets.
template<bool Html> inline const char* text_span(const char* p, const char* end) {
#if defined(__SSE2__) || defined(_M_X64)
    while (end - p >= 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
        auto eq = [&](char c) { return _mm_cmpeq_epi8(bytes, _mm_set1_epi8(c)); };
        const __m128i stop = Html ? _mm_or_si128(_mm_or_si128(eq('<'), eq('>')), _mm_or_si128(eq('&'),
            _mm_or_si128(eq(' '), _mm_or_si128(eq('\t'), _mm_or_si128(eq('\r'), eq('\n')))))) :
            _mm_or_si128(_mm_cmplt_epi8(bytes, _mm_set1_epi8(32)), _mm_or_si128(eq('"'), eq('\\')));
        unsigned mask = unsigned(_mm_movemask_epi8(stop));
        if (mask) {
#ifdef _MSC_VER
            unsigned long bit;
            _BitScanForward(&bit, mask);
            return p + bit;
#else
            return p + __builtin_ctz(mask);
#endif
        }
        p += 16;
    }
#endif
    while (p < end) {
        const auto c = static_cast<unsigned char>(*p);
        if (Html ? c == '<' || c == '>' || c == '&' || ascii_space(char(c)) : c < 32 || c >= 128 || c == '"' || c == '\\') break;
        ++p;
    }
    return p;
}

// Failure consumes one byte, allowing callers to omit malformed bytes safely.
inline bool utf8_next(const char*& p, const char* end, unsigned& cp) {
    if (p == end) return false;
    const unsigned c = static_cast<unsigned char>(*p++);
    cp = c;
    if (c < 128) return true;
    const int n = c >= 0xc2 && c <= 0xdf ? 1 : c >= 0xe0 && c <= 0xef ? 2 : c >= 0xf0 && c <= 0xf4 ? 3 : 0;
    if (!n || end - p < n) return false;
    cp = c & (0x7f >> n);
    for (int i = 0; i < n; ++i) {
        const unsigned b = static_cast<unsigned char>(p[i]);
        if ((b & 0xc0) != 0x80) return false;
        cp = (cp << 6) | (b & 63);
    }
    if (cp < (n == 1 ? 0x80u : n == 2 ? 0x800u : 0x10000u) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    p += n;
    return true;
}
inline bool valid_utf8(const std::string& s) {
    const char* p = s.data();
    unsigned cp;
    while (p != s.data() + s.size())
        if (!utf8_next(p, s.data() + s.size(), cp)) return false;
    return true;
}
inline void append_utf8(std::string& out, unsigned cp) {
    if (cp >= 0x10000) out.push_back(char(0xf0 | (cp >> 18)));
    if (cp >= 0x800) out.push_back(char((cp < 0x10000 ? 0xe0 : 0x80) | ((cp >> 12) & 63)));
    if (cp >= 0x80) out.push_back(char((cp < 0x800 ? 0xc0 : 0x80) | ((cp >> 6) & 63)));
    out.push_back(char(cp < 0x80 ? cp : 0x80 | (cp & 63)));
}
inline std::string trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    return b == std::string::npos ? std::string() : s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}
inline std::string lower_ascii(std::string s) {
    for (char& c : s) c = char(ascii_lower(static_cast<unsigned char>(c)));
    return s;
}
inline bool starts_with(const std::string& s, const char* prefix) { return s.compare(0, std::strlen(prefix), prefix) == 0; }
inline bool ends_with(const std::string& s, const char* suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}
inline std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    if (!from.empty())
        for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
    return s;
}
inline std::vector<std::string> split(const std::string& s, const std::string& sep) {
    std::vector<std::string> out;
    size_t p = 0, next;
    while (!sep.empty() && (next = s.find(sep, p)) != std::string::npos) {
        out.push_back(s.substr(p, next - p));
        p = next + sep.size();
    }
    out.push_back(s.substr(p));
    return out;
}

// Ordered legacy entities: amp may expose later entities, but never amp/nbsp again.
inline std::string_view html_entity(std::string_view in, size_t& used, bool after_amp = false) {
    static constexpr std::pair<std::string_view, std::string_view> entities[] = {
        {"nbsp;", " "}, {"amp;", "&"}, {"quot;", "\""}, {"#39;", "'"}, {"apos;", "'"},
        {"lt;", "<"}, {"gt;", ">"}, {"ldquo;", "“"}, {"rdquo;", "”"}};
    if (in.empty()) return {};
    const size_t i = in[0] == 'n' ? 0 : in[0] == 'a' ? (in.size() > 1 && in[1] == 'm' ? 1 : 4) :
        in[0] == 'q' ? 2 : in[0] == '#' ? 3 : in[0] == 'g' ? 6 : in[0] == 'r' ? 8 :
        in[0] == 'l' ? (in.size() > 1 && in[1] == 't' ? 5 : 7) : 9;
    if (i == 9 || (after_amp && i < 2)) return {};
    const auto& e = entities[i];
    if (in.substr(0, e.first.size()) != e.first) return {};
    used += e.first.size();
    if (i == 1) {
        const auto next = html_entity(in.substr(e.first.size()), used, true);
        if (!next.empty()) return next;
    }
    return e.second;
}
inline size_t html_numeric_entity(std::string_view in, char buf[4], size_t& used) {
    if (in.size() < 3 || in[0] != '#') return 0;
    const bool hex = in[1] == 'x' || in[1] == 'X';
    size_t pos = hex ? 2 : 1;
    unsigned cp = 0;
    size_t digits = 0;
    while (pos < in.size() && in[pos] != ';' && digits < 8) {
        const unsigned char c = static_cast<unsigned char>(in[pos]);
        unsigned d = 16;
        if (c >= '0' && c <= '9') d = unsigned(c - '0');
        else if (hex && c >= 'a' && c <= 'f') d = unsigned(c - 'a' + 10);
        else if (hex && c >= 'A' && c <= 'F') d = unsigned(c - 'A' + 10);
        else return 0;
        cp = cp * (hex ? 16u : 10u) + d;
        ++pos; ++digits;
    }
    if (!digits || pos >= in.size() || in[pos] != ';' || cp == 0 || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
    used += pos + 1;
    if (cp < 0x80u) { buf[0] = char(cp); return 1; }
    if (cp < 0x800u) { buf[0] = char(0xC0u | (cp >> 6)); buf[1] = char(0x80u | (cp & 0x3Fu)); return 2; }
    if (cp < 0x10000u) { buf[0] = char(0xE0u | (cp >> 12)); buf[1] = char(0x80u | ((cp >> 6) & 0x3Fu)); buf[2] = char(0x80u | (cp & 0x3Fu)); return 3; }
    buf[0] = char(0xF0u | (cp >> 18)); buf[1] = char(0x80u | ((cp >> 12) & 0x3Fu)); buf[2] = char(0x80u | ((cp >> 6) & 0x3Fu)); buf[3] = char(0x80u | (cp & 0x3Fu)); return 4;
}
inline std::string clean_html(const std::string& in, bool tags) {
    std::string out(in.size(), '\0');
    char* dst = out.data();
    bool space = false;
    for (size_t i = 0; i < in.size();) {
        const size_t stop = tags ? size_t(text_span<true>(in.data() + i, in.data() + in.size()) - in.data()) : in.find('&', i);
        const size_t run = (stop == in.npos ? in.size() : stop) - i;
        if (run) {
            if (space) *dst++ = ' ';
            space = false;
            std::memcpy(dst, in.data() + i, run);
            dst += run;
            i += run;
            continue;
        }
        const char c = in[i++];
        if (tags && c == '<') {
            const size_t close = in.find('>', i);
            if (close == in.npos) break;
            i = close + 1;
            space = dst != out.data();
            continue;
        }
        if (tags && c == '>') { space = dst != out.data(); continue; }
        std::string_view part(&in[i - 1], 1);
        char num_buf[4];
        if (c == '&') {
            size_t used = 0;
            const auto decoded = html_entity(std::string_view(in).substr(i), used);
            if (!decoded.empty()) { part = decoded; i += used; }
            else if (const size_t n = html_numeric_entity(std::string_view(in).substr(i), num_buf, used)) {
                part = std::string_view(num_buf, n); i += used;
            }
        }
        if (tags && part.size() == 1 && ascii_space(part[0])) { space = dst != out.data(); continue; }
        if (space) *dst++ = ' ';
        space = false;
        std::memcpy(dst, part.data(), part.size());
        dst += part.size();
    }
    out.resize(size_t(dst - out.data()));
    return out;
}
inline std::string strip_html(const std::string& in) { return clean_html(in, true); }
inline std::string html_unescape(const std::string& in) { return clean_html(in, false); }

inline std::string normalized_name(const std::string& s, bool key) {
    std::string out;
    out.reserve(s.size());
    std::vector<std::pair<unsigned, size_t>> brackets;
    const char* p = s.data();
    while (p < s.data() + s.size()) {
        const char* begin = p;
        unsigned cp;
        if (!utf8_next(p, s.data() + s.size(), cp)) continue;
        const unsigned close = cp == '(' ? ')' : cp == '[' ? ']' : cp == 0x3010 ? 0x3011 : cp == 0xff08 ? 0xff09 : 0;
        if (key && close) {
            brackets.emplace_back(close, out.size());
            if (cp >= 128) out.append(begin, size_t(p - begin));
        } else if (key && !brackets.empty() && cp == brackets.back().first) {
            out.resize(brackets.back().second);
            brackets.pop_back();
        } else if (cp >= 128) out.append(begin, size_t(p - begin));
        else if (ascii_letter(static_cast<unsigned char>(cp)) || (!key && cp >= '0' && cp <= '9')) out.push_back(char(ascii_lower(static_cast<unsigned char>(cp))));
    }
    return out;
}
inline std::string normalize_name(const std::string& s) { return normalized_name(s, false); }
inline std::string name_key(const std::string& s) {
    std::string out = normalized_name(s, true);
    return out.empty() ? normalize_name(s) : out;
}
inline std::string url_percent_encode(const std::string& s, bool query_component) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out; out.reserve(s.size());
    for (unsigned char c : s) {
        if (ascii_letter(c) || (c >= '0' && c <= '9') || (c && std::strchr("-._~", c)) ||
            (!query_component && c && std::strchr(":/?#[]@!$&'()*+,;=%", c))) out.push_back(char(c));
        else { out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
    }
    return out;
}
inline bool parse_double(const char* begin, const char* end, double& out, bool full = true) {
    if (begin >= end) return false;
#if !defined(_LIBCPP_VERSION)
    const auto r = std::from_chars(begin, end, out);
    return r.ec == std::errc() && (!full || r.ptr == end) && std::isfinite(out);
#else
    std::string tmp(begin, size_t(end - begin)); errno = 0; char* stop = nullptr;
    out = std::strtod(tmp.c_str(), &stop);
    return errno == 0 && stop > tmp.c_str() && (!full || stop == tmp.c_str() + tmp.size()) && std::isfinite(out);
#endif
}
} // namespace jy
