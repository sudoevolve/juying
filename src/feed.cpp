#include "feed.h"
#include <algorithm>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include "json.h"

namespace jy {
namespace {
bool starts_http(const std::string& s) { return starts_with(s, "http://") || starts_with(s, "https://"); }
std::string_view host_view(std::string_view url) {
    const size_t scheme = url.find("://");
    url.remove_prefix(scheme == url.npos ? 0 : scheme + 3);
    return url.substr(0, url.find_first_of(":/?#"));
}
std::string html_attribute(const std::string& tag, const std::string& key) {
    const std::string low = lower_ascii(tag);
    size_t p = 0;
    while ((p = low.find(key, p)) != low.npos) {
        const bool boundary = p == 0 || ascii_space(low[p - 1]);
        p += key.size();
        if (!boundary) continue;
        while (p < tag.size() && ascii_space(tag[p])) ++p;
        if (p == tag.size() || tag[p++] != '=') continue;
        while (p < tag.size() && ascii_space(tag[p])) ++p;
        if (p == tag.size() || (tag[p] != '\'' && tag[p] != '"')) continue;
        const size_t end = tag.find(tag[p], p + 1);
        if (end != tag.npos) return trim(html_unescape(tag.substr(p + 1, end - p - 1)));
    }
    return {};
}
int percent_of(const std::string& s) {
    const std::string text = trim(s);
    double value = -1;
    const char* end = text.data() + text.size() - (!text.empty() && text.back() == '%');
    return parse_double(text.data(), end, value, true) && value >= 0 ? int((std::min)(100.0, value)) : -1;
}
bool field_is(std::string_view field, std::initializer_list<std::string_view> names) {
    return std::find(names.begin(), names.end(), field) != names.end();
}
void walk(const JVal& v, int depth, std::vector<FeedSite>& out) {
    if (depth > 6 || out.size() >= 600) return;
    if (v.is_arr()) {
        for (const auto& item : v.arr) walk(item, depth + 1, out);
        return;
    }
    FeedSite site;
    for (const auto& kv : v.obj) {
        if (kv.second.t != JVal::T::Str) continue;
        const std::string key = lower_ascii(kv.first);
        if (site.api.empty() && field_is(key, {"api", "url", "apiurl", "api_url", "接口", "接口地址", "apiurl_vod"})) {
            const std::string api = trim(kv.second.str);
            if (looks_like_cms_api(api)) site.api = api;
        }
        if (site.name.empty() && field_is(key, {"name", "name2", "title", "label", "site", "名称", "源名"})) site.name = trim(kv.second.str);
    }
    if (site.api.empty()) {
        for (const auto& kv : v.obj) walk(kv.second, depth + 1, out);
        return;
    }
    site.uptime = percent_of(v.s("uptime"));
    if (site.uptime < 0) site.uptime = percent_of(v.s("uptime_percent"));
    site.rating = v.n("rating");
    site.response_ms = v.i("responseTime", v.i("response_ms", v.i("latency", -1)));
    site.marked_down = field_is(lower_ascii(v.s("status")), {"down", "offline", "fail", "false"});
    if (site.name.empty()) site.name = host_of(site.api);
    out.push_back(std::move(site));
}
struct HostHash {
    size_t operator()(std::string_view s) const {
        size_t h = 14695981039346656037ull;
        for (unsigned char c : s) h = (h ^ ascii_lower(c)) * 1099511628211ull;
        return h;
    }
};
struct HostEqual {
    bool operator()(std::string_view a, std::string_view b) const {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return ascii_lower(x) == ascii_lower(y); });
    }
};
double finite_rating(double value) { return std::isfinite(value) ? value : -1e9; }
auto health(const FeedSite& s) {
    return std::make_tuple(!s.marked_down, s.uptime >= 0, s.uptime, finite_rating(s.rating), s.response_ms > 0, s.response_ms > 0 ? -s.response_ms : 0);
}
} // namespace

std::vector<FeedLink> parse_feed_catalog(const std::string& body) {
    const std::string low = lower_ascii(body);
    std::vector<FeedLink> out;
    std::unordered_set<std::string> seen;
    size_t p = 0;
    while (out.size() < 128 && (p = low.find("<tr", p)) != low.npos) {
        const size_t begin = low.find('>', p), end = low.find("</tr>", p);
        if (begin == low.npos) break;
        const std::string url = html_attribute(body.substr(p, begin - p + 1), "data-url");
        p = begin + 1;
        if (!starts_http(url) || host_view(url).empty() || url.find_first_of("\r\n\t ") != url.npos || !seen.insert(url).second) continue;
        std::string name;
        for (size_t cell = begin; end != low.npos && (cell = low.find("<td", cell)) < end;) {
            const size_t close = low.find('>', cell);
            if (close >= end) break;
            const std::string cls = html_attribute(body.substr(cell, close - cell + 1), "class");
            cell = close + 1;
            if (cls.find("td-name") == cls.npos) continue;
            const size_t stop = low.find("</td>", close);
            if (stop < end) name = strip_html(body.substr(close + 1, stop - close - 1));
            break;
        }
        out.push_back({name.empty() ? host_of(url) : name, url});
    }
    return out;
}
bool looks_like_cms_api(const std::string& url) {
    if (!starts_http(url) || host_view(url).empty()) return false;
    const std::string path = lower_ascii(url.substr(0, url.find_first_of("?#")));
    for (const char* suffix : {".js", ".py", ".jar", ".json", ".m3u8", ".txt"})
        if (ends_with(path, suffix)) return false;
    for (const char* word : {"csp_", "/lib/", ".m3u"})
        if (path.find(word) != path.npos) return false;
    return path.find("provide/vod") != path.npos || path.find("/api.php") != path.npos || path.find("/api/vod") != path.npos || ends_with(path, "/api");
}
std::string host_of(const std::string& url) { return lower_ascii(std::string(host_view(url))); }
std::vector<FeedSite> parse_feed(const std::string& body, std::string& err) {
    err.clear();
    JVal root;
    // The parser skips comments/trailing commas in place: no cleaned copy or retry.
    if (!detail::parse_json(body, root, nullptr, false, true)) { err = "不是合法 JSON"; return {}; }
    std::vector<FeedSite> out;
    out.reserve((std::min)(size_t(600), body.size() / 120));
    walk(root, 0, out);
    if (out.empty()) err = "清单里没有采集接口";
    return out;
}
std::vector<FeedSite> merge_sites(std::vector<FeedSite> sites, size_t limit, int* dup_dropped) {
    std::unordered_map<std::string_view, size_t, HostHash, HostEqual> hosts;
    hosts.reserve(sites.size());
    std::vector<size_t> order;
    order.reserve(sites.size());
    int dropped = 0;
    for (size_t i = 0; i < sites.size(); ++i) {
        FeedSite& s = sites[i];
        const auto host = host_view(s.api);
        if (host.empty()) continue;
        const auto inserted = hosts.emplace(host, i);
        if (inserted.second) { order.push_back(i); continue; }
        ++dropped;
        FeedSite& keep = sites[inserted.first->second];
        if (keep.name.empty() || HostEqual{}(keep.name, host)) keep.name = s.name;
        keep.uptime = (std::max)(keep.uptime, s.uptime);
        if (finite_rating(s.rating) > finite_rating(keep.rating)) keep.rating = s.rating;
        if (s.response_ms > 0 && (keep.response_ms <= 0 || s.response_ms < keep.response_ms)) keep.response_ms = s.response_ms;
        keep.marked_down = keep.marked_down && s.marked_down;
    }
    if (dup_dropped) *dup_dropped = dropped;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return health(sites[a]) > health(sites[b]); });
    std::vector<FeedSite> out;
    out.reserve((std::min)(limit, order.size()));
    for (size_t i = 0; i < order.size() && i < limit; ++i) out.push_back(std::move(sites[order[i]]));
    return out;
}
} // namespace jy
