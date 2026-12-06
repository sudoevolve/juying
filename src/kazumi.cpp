#include "kazumi.h"
#include "text.h"
#include <algorithm>
#include <set>
#include <stdexcept>

namespace jy {
namespace {
constexpr size_t node_cap = 20000, body_cap = 2 * 1024 * 1024;
void require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
const JVal& field(const JVal& j, const char* key) {
    static const JVal empty; auto p = j.find(key); return p ? *p : empty;
}
std::string scalar(const JVal& j) {
    if (j.t == JVal::T::Str) return j.str;
    if (j.t == JVal::T::Num) return JVal::num_to_str(j.num);
    return j.t == JVal::T::Boolean ? (j.b ? "true" : "false") : "";
}
size_t number(const std::string& s, int base = 10) {
    size_t n = 0; auto r = std::from_chars(s.data(), s.data() + s.size(), n, base);
    require(!s.empty() && r.ec == std::errc() && r.ptr == s.data() + s.size(), "Invalid selector number"); return n;
}
bool word(char c) { return ascii_letter(static_cast<unsigned char>(c)) || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == ':'; }
std::string entity(std::string s) {
    for (size_t p = 0; (p = s.find("&#", p)) != s.npos;) {
        auto e = s.find(';', p); if (e == s.npos || e - p > 10) { p += 2; continue; }
        try { bool hex = s[p + 2] == 'x' || s[p + 2] == 'X'; size_t cp = number(s.substr(p + 2 + hex, e - p - 2 - hex), hex ? 16 : 10);
            require(cp && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff), "Invalid entity");
            std::string v; append_utf8(v, unsigned(cp)); s.replace(p, e - p + 1, v); p += v.size();
        } catch (const std::exception&) { p = e + 1; }
    }
    return html_unescape(s);
}
struct Node { std::string tag, text; HeaderList attrs; std::vector<int> children; int end = 0; };
using Html = std::vector<Node>;
std::string attr(const Node& n, const std::string& key) { for (const auto& a : n.attrs) if (a.first == key) return a.second; return {}; }
// A bounded recovery parser, not a browser DOM. Text nodes preserve mixed-content ordering.
Html html(const std::string& s) {
    require(s.size() <= body_cap, "HTML too large"); Html h(1); std::vector<int> stack{0}; const auto low = lower_ascii(s); int body = -1;
    auto add = [&](Node n, bool push) { require(h.size() < node_cap && stack.size() <= 64, "HTML node/depth limit");
        int id = int(h.size()); h[stack.back()].children.push_back(id); h.push_back(std::move(n)); if (push) stack.push_back(id); };
    for (size_t p = 0; p < s.size();) {
        if (s[p] != '<') { auto e = s.find('<', p); if (e == s.npos) e = s.size(); add({{}, entity(s.substr(p, e - p)), {}, {}, 0}, false); p = e; continue; }
        if (s.compare(p, 4, "<!--") == 0) { auto e = s.find("-->", p + 4); p = e == s.npos ? s.size() : e + 3; continue; }
        size_t q = p + 1; bool closing = q < s.size() && s[q] == '/'; q += closing; size_t b = q;
        while (q < s.size() && word(s[q])) ++q;
        std::string tag = low.substr(b, q - b); size_t end = q; char quote = 0;
        for (; end < s.size(); ++end) { char c = s[end]; if (quote) { if (c == quote) quote = 0; } else if (c == '\'' || c == '"') quote = c; else if (c == '>') break; }
        if (end == s.size()) break;
        p = end + 1; if (tag.empty()) continue;
        if (closing) { for (size_t i = stack.size(); i > 1; --i) if (h[stack[i - 1]].tag == tag) { stack.resize(i - 1); break; } continue; }
        if (tag == "script" || tag == "style") { auto e = low.find("</" + tag, p); p = e == s.npos ? s.size() : e; continue; }
        // 7sefun puts a notification div inside head: HTML moves it into an implicit body.
        if (h[stack.back()].tag == "head" && std::string(" title base link meta noscript template ").find(" " + tag + " ") == std::string::npos) {
            stack.pop_back(); if (tag != "body") { add({"body", {}, {}, {}, 0}, true); body = stack.back(); }
        }
        if (tag == "body" && body >= 0) continue; // Ignore the later explicit opening body.
        if (tag == "li" || tag == "a" || tag == "p" || tag == "option")
            for (size_t i = stack.size(); i > 1; --i) if (h[stack[i - 1]].tag == tag) { stack.resize(i - 1); break; }
        Node n; n.tag = tag;
        while (q < end) {
            if (!word(s[q])) { ++q; continue; } b = q; while (q < end && word(s[q])) ++q; std::string key = low.substr(b, q - b), value;
            while (q < end && ascii_space(s[q])) ++q;
            if (q < end && s[q] == '=') { ++q; while (q < end && ascii_space(s[q])) ++q;
                char c = q < end && (s[q] == '\'' || s[q] == '"') ? s[q++] : 0; b = q;
                while (q < end && (c ? s[q] != c : !ascii_space(s[q]))) ++q;
                value = entity(s.substr(b, q - b)); if (c && q < end) ++q;
            } n.attrs.emplace_back(key, value);
        }
        bool leaf = s[end - 1] == '/' || std::string(" area base br col embed hr img input link meta param source track wbr ").find(" " + tag + " ") != std::string::npos;
        add(std::move(n), !leaf);
        if (tag == "body") body = int(h.size() - 1);
    }
    for (size_t i = h.size(); i-- > 0;) {
        h[i].end = int(i + 1); for (int c : h[i].children) h[i].end = std::max(h[i].end, h[c].end);
    }
    return h;
}
std::string text(const Html& h, int id) { std::string out; for (int i = id; i < h[id].end; ++i) out += h[i].text; return trim(out); }
bool predicate(const Node& n, std::string p, size_t index, size_t count) {
    p = trim(p);
    if (p == "last()") return index + 1 == count;
    if (!p.empty() && p[0] >= '0' && p[0] <= '9') return index + 1 == number(p);
    if (starts_with(p, "not(") && p.back() == ')') return !predicate(n, p.substr(4, p.size() - 5), index, count);
    bool contains = starts_with(p, "contains("), prefix = starts_with(p, "starts-with(");
    if (contains || prefix) { require(p.back() == ')', "Invalid XPath predicate"); p = trim(p.substr(contains ? 9 : 12, p.size() - (contains ? 10 : 13))); }
    require(!p.empty() && p[0] == '@', "Unsupported XPath predicate"); size_t e = 1; while (e < p.size() && word(p[e])) ++e;
    require(e > 1, "Missing XPath attribute"); auto key = lower_ascii(p.substr(1, e - 1)), tail = trim(p.substr(e)), value = attr(n, key);
    if (tail.empty() && !contains && !prefix) { for (const auto& a : n.attrs) if (a.first == key) return true; return false; }
    require(!tail.empty() && tail[0] == (contains || prefix ? ',' : '='), "Invalid XPath comparison"); tail = trim(tail.substr(1));
    require(tail.size() >= 2 && (tail[0] == '\'' || tail[0] == '"') && tail.back() == tail[0], "Unquoted XPath value"); tail = tail.substr(1, tail.size() - 2);
    return contains ? value.find(tail) != value.npos : prefix ? value.compare(0, tail.size(), tail) == 0 : value == tail;
}
std::vector<int> xpath(const Html& h, int root, std::string path) {
    require(!path.empty() && path.size() <= 1024, "Invalid XPath length");
    if (path == "string(.)") path = ".";
    std::vector<int> current{root}; size_t p = path[0] == '.' ? 1 : 0, steps = 0;
    while (p < path.size()) {
        require(++steps <= 64, "XPath step limit"); bool descendant = path.compare(p, 2, "//") == 0;
        if (path[p] == '/') p += descendant ? 2 : 1;
        size_t b = p; int brackets = 0; char quote = 0;
        for (; p < path.size(); ++p) { char c = path[p]; if (quote) { if (c == quote) quote = 0; } else if (c == '\'' || c == '"') quote = c;
            else if (c == '[') ++brackets; else if (c == ']') --brackets; else if (c == '/' && !brackets) break; }
        require(!quote && !brackets, "Unbalanced XPath"); auto step = path.substr(b, p - b); auto pred = step.find('['); std::string tag = step.substr(0, pred);
        if (!tag.empty() && tag[0] == '@') {
            require(p == path.size() && pred == step.npos && tag.size() > 1 && std::all_of(tag.begin() + 1, tag.end(), word), "Invalid attribute leaf");
            current.erase(std::remove_if(current.begin(), current.end(), [&](int id) {
                return std::none_of(h[id].attrs.begin(), h[id].attrs.end(), [&](const auto& a) { return a.first == tag.substr(1); }); }), current.end());
            return current;
        }
        require(tag == "*" || tag == "text()" || (!tag.empty() && std::all_of(tag.begin(), tag.end(), word)), "Unsupported XPath step");
        std::vector<std::string> predicates;
        while (pred != step.npos) { require(step[pred] == '[', "Invalid XPath suffix"); size_t e = pred + 1; quote = 0;
            for (; e < step.size(); ++e) { char c = step[e]; if (quote) { if (c == quote) quote = 0; } else if (c == '\'' || c == '"') quote = c; else if (c == ']') break; }
            require(e < step.size(), "Invalid XPath predicate"); predicates.push_back(step.substr(pred + 1, e - pred - 1)); predicate(h[0], predicates.back(), 0, 0); pred = e + 1 == step.size() ? step.npos : e + 1;
        }
        std::vector<int> next; int covered = -1;
        for (int id : current) { if (descendant && id < covered) continue; int end = descendant ? h[id].end : id + 1; covered = end;
            for (int parent = id; parent < end; ++parent) { std::vector<int> matches;
                for (int c : h[parent].children) if (tag == "text()" ? h[c].tag.empty() : !h[c].tag.empty() && (tag == "*" || h[c].tag == tag)) matches.push_back(c);
                for (const auto& pr : predicates) { std::vector<int> kept; for (size_t i = 0; i < matches.size(); ++i) if (predicate(h[matches[i]], pr, i, matches.size())) kept.push_back(matches[i]); matches = std::move(kept); }
                next.insert(next.end(), matches.begin(), matches.end());
            }
        } std::sort(next.begin(), next.end()); next.erase(std::unique(next.begin(), next.end()), next.end()); current = std::move(next);
    }
    return current;
}
std::string xvalue(const Html& h, int root, const std::string& path, const std::string& fallback = {}) {
    auto ids = xpath(h, root, path); if (ids.empty()) return {}; auto a = path.rfind('@');
    bool leaf = a != path.npos && (a == 0 || path[a - 1] == '/') && path.find(']', a) == path.npos;
    return leaf ? attr(h[ids[0]], path.substr(a + 1)) : fallback.empty() ? text(h, ids[0]) : attr(h[ids[0]], fallback);
}
std::vector<const JVal*> jpath(const JVal& j, const std::string& path) {
    require(!path.empty() && path.size() <= 1024 && path[0] == '$', "Invalid JSONPath"); std::vector<const JVal*> values{&j}; size_t p = 1, steps = 0;
    while (p < path.size()) { require(++steps <= 64, "JSONPath step limit"); std::string key; bool array = false; size_t index = 0;
        if (path[p] == '.') { size_t b = ++p; while (p < path.size() && (word(path[p]) || path[p] == '$')) ++p; require(p > b, "Unsupported JSONPath"); key = path.substr(b, p - b); }
        else { require(path[p] == '[', "Unsupported JSONPath"); size_t e = path.find(']', ++p); require(e != path.npos, "Unclosed JSONPath"); key = path.substr(p, e - p); array = true; if (key != "*") index = number(key); p = e + 1; }
        std::vector<const JVal*> next; for (auto v : values) { if (!array) { if (auto f = v->find(key.c_str())) next.push_back(f); }
            else if (v->is_arr()) { if (key == "*") for (const auto& a : v->arr) next.push_back(&a); else if (index < v->arr.size()) next.push_back(&v->arr[index]); }
            require(next.size() <= node_cap, "JSONPath result limit");
        } values = std::move(next);
    }
    return values;
}
std::string jvalue(const JVal& j, const std::string& path) { auto v = jpath(j, path); return v.empty() ? "" : scalar(*v[0]); }
std::string render(std::string s, const HeaderList& vars, bool encode = false) {
    for (const auto& v : vars) s = replace_all(s, "@" + v.first, encode ? url_encode(v.second) : v.second);
    return s;
}
std::string quoted(const std::string& s) { std::string out = "\""; const char* hex = "0123456789abcdef";
    for (unsigned char c : s) { if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; } else { if (c == '"' || c == '\\') out += '\\'; out += char(c); } } return out + '"'; }
std::string json_body(const JVal& j, const HeaderList& vars) {
    if (j.t == JVal::T::Str) return quoted(render(j.str, vars));
    if (!j.is_obj() && !j.is_arr()) return j.t == JVal::T::Null ? "null" : scalar(j);
    std::string out; if (j.is_obj()) for (const auto& kv : j.obj) out += (out.empty() ? "" : ",") + quoted(kv.first) + ":" + json_body(kv.second, vars);
    else for (const auto& v : j.arr) out += (out.empty() ? "" : ",") + json_body(v, vars);
    return (j.is_obj() ? "{" : "[") + out + (j.is_obj() ? "}" : "]");
}
std::string form(const JVal& j, const HeaderList& vars) { require(!j.valid() || j.is_obj(), "Expected request map"); std::string out;
    for (const auto& kv : j.obj) { require(!kv.second.is_arr() && !kv.second.is_obj(), "Expected scalar request value"); out += (out.empty() ? "" : "&") + url_encode(kv.first) + "=" + url_encode(render(scalar(kv.second), vars)); } return out; }
std::string endpoint(const JVal& req, const HeaderList& vars, const std::string& base) {
    require(req.is_obj() && field(req, "url").t == JVal::T::Str && !req.s("url").empty(), "Missing request URL");
    std::string url = join_http_url(base, render(req.s("url"), vars, true)), query = form(field(req, "query"), vars);
    if (!query.empty()) { auto hash = url.find('#'); auto tail = hash == url.npos ? "" : url.substr(hash); if (hash != url.npos) url.resize(hash); url += (url.find('?') == url.npos ? "?" : "&") + query + tail; }
    require(is_safe_http_url(url), "Unsafe request URL"); return url;
}
Resp fetch(const JVal& rule, const JVal& config, const HeaderList& vars, std::string url, int timeout, bool post = false) {
    HttpReq req; req.timeout_ms = std::max(1, timeout); req.max_bytes = body_cap; const auto& request = field(config, "request");
    req.headers = {{"Referer", rule.s("baseURL")}}; if (!rule.s("userAgent").empty()) req.headers.emplace_back("User-Agent", rule.s("userAgent"));
    if (request.is_obj()) { req.url = endpoint(request, vars, rule.s("baseURL")); req.method = request.s("method", "GET");
        for (const auto& h : field(request, "headers").obj) req.headers.emplace_back(h.first, render(scalar(h.second), vars));
        if (req.method == "POST") { auto kind = request.s("bodyType", "none"); const auto& body = field(request, "body");
            if (kind == "json") { req.body = json_body(body, vars); req.headers.emplace_back("Content-Type", "application/json"); }
            else if (kind == "form") { req.body = form(body, vars); req.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded"); }
            else if (kind == "raw" || kind == "text") req.body = render(scalar(body), vars);
        }
    } else { require(!url.empty(), "Missing URL"); req.url = join_http_url(rule.s("baseURL"), render(url, vars, true)); if (post) { req.method = "POST";
            auto hash = req.url.find('#'); if (hash != req.url.npos) req.url.resize(hash); auto q = req.url.find('?');
            if (q != req.url.npos) { req.body = req.url.substr(q + 1); req.url.resize(q); } req.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded"); } }
    require(is_safe_http_url(req.url), "Unsafe URL"); Resp r = http_request(req); require(r.ok(), "HTTP request failed");
    require(r.body.size() <= body_cap, "Response too large"); if (r.final_url.empty()) r.final_url = req.url; require(is_safe_http_url(r.final_url), "Unsafe redirect"); return r;
}
JVal document(const std::string& s) { JVal j; require(s.size() <= body_cap && json_parse_strict(s, j), "Invalid JSON document"); return j; }
bool safe_ref(const std::string& s) { return !s.empty() && s[0] != '#' && (s.find(':') >= s.find_first_of("/?#") || is_safe_http_url(s)); }
std::string media_kind(const std::string& url) { auto s = lower_ascii(url.substr(0, url.find_first_of("?#"))); return ends_with(s, ".m3u8") ? "hls" : ends_with(s, ".mp4") ? "mp4" : ""; }
} // namespace

bool kazumi_parse_rule(const std::string& raw, KazumiRule& out, std::string& err) {
    try { require(raw.size() <= 256 * 1024, "Rule too large"); auto j = document(raw); require(j.is_obj(), "Rule must be an object");
        require(field(j, "name").t == JVal::T::Str && !trim(j.s("name")).empty() && is_safe_http_url(j.s("baseURL")), "Invalid name/baseURL");
        const auto& script = field(field(j, "antiCrawlerConfig"), "captchaScript");
        require(!script.valid() || (script.t == JVal::T::Str && script.str.empty()), "CAPTCHA scripts are unsupported");
        require(j.s("userAgent").find_first_of("\r\n") == std::string::npos, "Invalid User-Agent");
        Html empty(1);
        HeaderList vars{{"keyword", "test"}, {"source", "1"}, {"id", "1"}, {"episodeUrl", "1"}};
        for (bool search : {true, false}) { const auto& c = field(j, search ? "searchApiConfig" : "chapterApiConfig");
            if (c.valid()) { require(c.is_obj() && field(c, "request").is_obj(), "Invalid API request"); const auto& r = field(c, "request"); endpoint(r, vars, j.s("baseURL"));
                require(r.s("method", "GET") == "GET" || r.s("method") == "POST", "Unsupported request method");
                auto bt = r.s("bodyType", "none"); require(bt == "none" || bt == "json" || bt == "form" || bt == "raw" || bt == "text", "Unsupported body type");
                require(!field(r, "headers").valid() || field(r, "headers").is_obj(), "Invalid headers");
                for (const auto& h : field(r, "headers").obj) {
                    require(!h.first.empty() && h.first.find_first_of(":\r\n") == h.first.npos && h.second.t == JVal::T::Str &&
                        h.second.str.find_first_of("\r\n") == h.second.str.npos, "Invalid request header");
                }
                if (bt == "form") form(field(r, "body"), vars);
                std::vector<const char*> paths = search ? std::vector<const char*>{"listPath", "namePath", "sourcePath"} : c.s("format", "nested") == "nested" ?
                    std::vector<const char*>{"episodesPath", "episodeNamePath", "episodeUrlPath"} : std::vector<const char*>{"roadNamesPath", "roadEpisodesPath"};
                for (auto p : paths) jpath(JVal(), c.s(p));
                if (!search) { require(c.s("format", "nested") == "nested" || c.s("format") == "delimited", "Unsupported chapter format");
                    for (auto p : {"roadsPath", "roadNamePath"}) if (!c.s(p).empty()) jpath(JVal(), c.s(p));
                    for (auto p : {"roadSeparator", "episodeSeparator", "fieldSeparator"}) if (c.find(p)) require(!c.s(p).empty(), "Empty separator");
                    if (c.find("episodePage")) endpoint(field(c, "episodePage"), vars, j.s("baseURL"));
                } else if (!c.s("sourceTemplate").empty()) require(is_safe_http_url(join_http_url(j.s("baseURL"), render(c.s("sourceTemplate"), vars, true))), "Unsafe source template");
            } else { for (auto p : search ? std::vector<const char*>{"searchList", "searchName", "searchResult"} : std::vector<const char*>{"chapterRoads", "chapterResult"}) {
                    require(field(j, p).t == JVal::T::Str, "XPath must be a string"); xpath(empty, 0, j.s(p)); }
                if (search) require(!j.s("searchURL").empty() && is_safe_http_url(join_http_url(j.s("baseURL"), render(j.s("searchURL"), vars, true))), "Invalid searchURL"); }
        }
        const auto api = j.s("api"); size_t version = api.empty() ? 0 : number(api);
        require(version <= 2147483647, "Invalid API version");
        KazumiRule r; r.key = j.s("name"); r.name = trim(j.s("name")); r.version = j.s("version");
        r.base_url = j.s("baseURL"); r.raw_json = raw; r.api_ver = int(version);
        out = std::move(r); err.clear(); return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
VodPage kazumi_search(const KazumiRule& rule, const std::string& keyword, int timeout) {
    VodPage out;
    try { auto j = document(rule.raw_json); const auto& c = field(j, "searchApiConfig");
        auto r = fetch(j, c, {{"keyword", keyword}}, j.s("searchURL"), timeout, field(j, "usePost").b); std::set<std::string> seen;
        auto add = [&](std::string name, std::string ref) { if (!safe_ref(ref) || trim(name).empty()) return;
            if (!field(j, "chapterApiConfig").is_obj()) ref = join_http_url(r.final_url, ref);
            if ((!field(j, "chapterApiConfig").is_obj() && !is_safe_http_url(ref)) || !seen.insert(ref).second) return;
            Vod v; v.src = "kz:" + rule.key; v.id = ref; v.name = trim(name); v.remarks = rule.name; out.items.push_back(std::move(v)); };
        if (c.is_obj()) { auto data = document(r.body); for (auto v : jpath(data, c.s("listPath"))) { auto source = jvalue(*v, c.s("sourcePath"));
                if (!safe_ref(source)) continue;
                if (!source.empty() && !c.s("sourceTemplate").empty()) source = render(c.s("sourceTemplate"), {{"source", source}}, true);
                add(jvalue(*v, c.s("namePath")), source); } }
        else { auto h = html(r.body);
            for (int id : xpath(h, 0, j.s("searchList")))
                add(xvalue(h, id, j.s("searchName")), xvalue(h, id, j.s("searchResult"), "href"));
        }
        out.ok = true; out.total = int(out.items.size());
    } catch (const std::exception& e) { out.items.clear(); out.err = e.what(); }
    return out;
}
bool kazumi_detail(const KazumiRule& rule, const std::string& ref, Vod& out, int timeout) {
    out.routes.clear();
    try { require(safe_ref(ref), "Unsafe detail reference"); auto j = document(rule.raw_json); const auto& c = field(j, "chapterApiConfig");
        HeaderList vars{{"source", ref}, {"id", ref}}; auto r = fetch(j, c, vars, ref, timeout); std::set<std::string> routes;
        auto save = [&](Route road) { if (road.eps.empty()) return; std::string key; for (const auto& e : road.eps) key += e.url + '\n';
            if (routes.insert(key).second) { if (road.name.empty()) road.name = "线路 " + std::to_string(out.routes.size() + 1); out.routes.push_back(std::move(road)); } };
        auto add = [&](Route& road, std::string name, std::string url) { url = trim(url); if (!safe_ref(url)) return;
            if (field(c, "episodePage").is_obj()) { auto v = vars; v.emplace_back("episodeUrl", url); url = endpoint(field(c, "episodePage"), v, rule.base_url); }
            else url = join_http_url(c.is_obj() ? rule.base_url : r.final_url, url);
            if (!is_safe_http_url(url) || std::any_of(road.eps.begin(), road.eps.end(), [&](const Episode& e) { return e.url == url; })) return;
            road.eps.push_back({trim(name).empty() ? "第" + std::to_string(road.eps.size() + 1) + "集" : trim(name), url}); };
        if (!c.is_obj()) { auto h = html(r.body); for (int id : xpath(h, 0, j.s("chapterRoads"))) { Route road;
                for (int ep : xpath(h, id, j.s("chapterResult"))) add(road, text(h, ep), attr(h[ep], "href"));
                save(std::move(road)); } }
        else { auto data = document(r.body);
            if (c.s("format", "nested") == "nested") { for (auto v : jpath(data, c.s("roadsPath", "$"))) { Route road;
                    if (!c.s("roadNamePath").empty()) road.name = jvalue(*v, c.s("roadNamePath"));
                    for (auto ep : jpath(*v, c.s("episodesPath"))) add(road, jvalue(*ep, c.s("episodeNamePath")), jvalue(*ep, c.s("episodeUrlPath")));
                    save(std::move(road)); } }
            else { auto names = split(jvalue(data, c.s("roadNamesPath")), c.s("roadSeparator", "$$$")); auto groups = split(jvalue(data, c.s("roadEpisodesPath")), c.s("roadSeparator", "$$$"));
                for (size_t i = 0; i < groups.size(); ++i) { Route road; if (i < names.size()) road.name = names[i];
                    for (const auto& ep : split(groups[i], c.s("episodeSeparator", "#"))) { auto sep = c.s("fieldSeparator", "$"), p = ep.substr(0, ep.find(sep));
                        if (p.size() < ep.size()) add(road, p, ep.substr(p.size() + sep.size())); } save(std::move(road)); }
            }
        } out.src = "kz:" + rule.key; out.id = ref; return !out.routes.empty();
    } catch (const std::exception&) { out.routes.clear(); return false; }
}
Stream kazumi_resolve(const KazumiRule& rule, const std::string& ep, int timeout) {
    if (!is_safe_http_url(ep) || !is_safe_http_url(rule.base_url)) return {};
    auto direct = [&](const std::string& url) {
        return media_kind(url) == "mp4" ? Stream{url, url, rule.base_url, 1, 0, 0, {}} : resolve_stream(url, rule.base_url, timeout, "kz:" + rule.key); };
    if (!media_kind(ep).empty()) return direct(ep);
    try { auto j = document(rule.raw_json);
        // Some official episodePage wrappers merely carry an already usable media URL.
        // Unwrap only the configured literal endpoint and its @episodeUrl query field.
        const auto& page = field(field(j, "chapterApiConfig"), "episodePage"); auto q = ep.find('?');
        if (q != ep.npos && page.s("url").find('@') == std::string::npos && ep.substr(0, q) == page.s("url"))
            for (const auto& param : field(page, "query").obj) if (scalar(param.second) == "@episodeUrl") {
                std::string candidate; int matches = 0;
                for (const auto& part : split(ep.substr(q + 1, ep.find('#', q) - q - 1), "&")) { auto eq = part.find('=');
                    if (eq != part.npos && url_decode(part.substr(0, eq)) == param.first) { candidate = url_decode(part.substr(eq + 1)); ++matches; } }
                if (matches == 1 && is_safe_http_url(candidate) && !media_kind(candidate).empty()) return direct(candidate);
            }
        auto r = fetch(j, JVal(), {}, ep, timeout); auto raw = extract_player_aaaa_url(r.body);
        if (!raw.empty()) { auto url = join_http_url(r.final_url, raw); if (is_safe_http_url(url)) return direct(url); }
    } catch (const std::exception&) {}
    return resolve_stream(ep, rule.base_url, timeout, "kz:" + rule.key);
}
std::vector<KazumiRule> kazumi_builtin_rules() {
    // Exact official f2cc4121 schemas. Inclusion is policy, not an ad/codec certification.
    static const char* const rules[] = {
        R"KZ({"api":"4",
            "type":"anime",
            "name":"7sefun",
            "version":"1.3",
            "muliSources":true,
            "useWebview":true,
            "useNativePlayer":true,
            "userAgent":"",
            "baseURL":"https://www.7sefun.top/",
            "searchURL":"https://www.7sefun.top/vodsearch/-------------.html?wd=@keyword",
            "searchList":"//div[2]/div[2]/div[2]/div[2]/div",
            "searchName":"//div[2]/text()",
            "searchResult":"//a",
            "chapterRoads":"//div[2]/div[2]/div[2]/div/div[2]/div[1]//div",
            "chapterResult":"//a"})KZ",
        R"KZ({"api":"9",
            "type":"anime",
            "name":"giriGiriLove",
            "version":"2.7",
            "muliSources":true,
            "useWebview":true,
            "useNativePlayer":true,
            "usePost":false,
            "useLegacyParser":false,
            "adBlocker":false,
            "userAgent":"",
            "baseURL":"https://ani.girigirilove.com",
            "searchMode":"api",
            "chapterMode":"api",
            "searchApiConfig":{"request":{"method":"GET",
            "url":"https://m3u8.girigirilove.com/api.php/Vod/get_list",
            "query":{"vod_name":"@keyword",
            "offset":"0",
            "limit":"24"}},
            "listPath":"$.info.rows[*]",
            "namePath":"$.vod_name",
            "sourcePath":"$.vod_id",
            "sourceTemplate":""},
            "chapterApiConfig":{"request":{"method":"GET",
            "url":"https://m3u8.girigirilove.com/api.php/Vod/get_detail",
            "query":{"vod_id":"@source"}},
            "format":"delimited",
            "roadNamesPath":"$.info.vod_play_from",
            "roadEpisodesPath":"$.info.vod_play_url",
            "roadSeparator":"$$$",
            "episodeSeparator":"#",
            "fieldSeparator":"$",
            "episodePage":{"url":"https://pl.girigirilove.com/addons/aplyer/atom.php",
            "query":{"key":"0",
            "url":"@episodeUrl"}}},
            "searchURL":"",
            "searchList":"",
            "searchName":"",
            "searchResult":"",
            "chapterRoads":"",
            "chapterResult":"",
            "referer":""})KZ"
    };
    std::vector<KazumiRule> out; for (auto raw : rules) { KazumiRule r; std::string err; if (kazumi_parse_rule(raw, r, err)) { r.builtin = true; out.push_back(std::move(r)); } } return out;
}
} // namespace jy
