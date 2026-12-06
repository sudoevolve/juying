#pragma once
#define JY_VERSION "0.2.5"
#define JY_VERSION_RESOURCE 0,2,5,0
#define JY_REPO "sudoevolve/juying"
#define JY_RELEASES_URL "https://github.com/" JY_REPO "/releases/latest"
#define JY_RELEASES_API "https://api.github.com/repos/" JY_REPO "/releases/latest"
#ifndef RC_INVOKED
#include <array>
#include <charconv>
#include <string>
namespace jy {
inline bool is_newer_release(const std::string& candidate, const std::string& current) {
    auto parse = [](const std::string& text, std::array<unsigned, 3>& parts) {
        const char* pos = text.data(), *end = pos + text.size();
        if (pos != end && (*pos == 'v' || *pos == 'V')) ++pos;
        for (size_t part = 0; part < parts.size(); ++part) {
            const auto value = std::from_chars(pos, end, parts[part]);
            if (value.ec != std::errc()) return false;
            pos = value.ptr;
            if (part + 1 < parts.size() && (pos == end || *pos++ != '.')) return false;
        }
        return pos == end;
    };
    std::array<unsigned, 3> next{}, installed{};
    return parse(candidate, next) && parse(current, installed) && next > installed;
}
} // namespace jy
#endif
