#include "cloud.h"
#include "json.h"
#include "text.h"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <thread>

namespace jy {
namespace {
using Clock = std::chrono::steady_clock;
const char* const browser_ua = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
const char* const ali = "https://openapi.alipan.com";
const char* const pan123 = "https://open-api.123pan.com";
const char* const graph = "https://graph.microsoft.com/v1.0";
const DriveMeta metadata[] = {
    {DriveKind::WebDav, "webdav", "WebDAV", "服务器", "用户名", "密码 / Token", "", "支持 AList、OpenList；Token 模式留空用户名"},
    {DriveKind::Alipan, "alipan", "阿里云盘", "", "云盘 ID（选填）", "OpenAPI Token", "", "留空云盘 ID 自动选择资源盘"},
    {DriveKind::Quark, "quark", "夸克网盘", "", "", "Cookie", "UA（选填）", "填写网页端完整 Cookie"},
    {DriveKind::UC, "uc", "UC 网盘", "", "", "Cookie", "UA（选填）", "填写网页端完整 Cookie"},
    {DriveKind::Pan115, "115", "115 网盘", "", "", "Token / Cookie", "", "播放需要 OpenAPI Token；Cookie 可浏览目录"},
    {DriveKind::Cloud189, "189", "天翼云盘", "", "", "Cookie", "", "填写 cloud.189.cn 网页 Cookie"},
    {DriveKind::Baidu, "baidu", "百度网盘", "", "", "Access Token", "", "使用拥有网盘读取权限的开放平台 Token"},
    {DriveKind::Pan123, "123", "123 云盘", "", "Client ID", "Token（选填）", "Client Secret", "可直接填 Token，或用应用 ID 与密钥获取"},
    {DriveKind::PikPak, "pikpak", "PikPak", "API 地址（选填）", "", "Access Token", "设备 ID（选填）", "默认 api-drive.mypikpak.net"},
    {DriveKind::OneDrive, "onedrive", "OneDrive", "", "", "Access Token", "", "Microsoft Graph 委托权限 Files.Read"}
};
const JVal& field(const JVal& j, const char* key) { static const JVal empty; const auto* p = j.find(key); return p ? *p : empty; }
int64_t integer(const std::string& s, int64_t fallback = -1) {
    int64_t n = 0; const auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    return r.ec == std::errc() && r.ptr == s.data() + s.size() ? n : fallback;
}
std::string quote(const std::string& s) {
    std::string out = "\""; constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '\\' || c == '"') { out += '\\'; out += char(c); }
        else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += char(c);
    }
    return out + '"';
}
std::string extension(std::string_view s) { const auto dot = s.rfind('.'); return dot == s.npos ? "" : lower_ascii(std::string(s.substr(dot))); }
std::string bearer(const std::string& s) { return starts_with(lower_ascii(s), "bearer ") ? s : "Bearer " + s; }
bool open115(const CloudAccount& a) { return starts_with(lower_ascii(a.secret), "bearer ") || a.secret.find('=') == a.secret.npos; }
std::string origin(const std::string& url) { const auto p = url.find("://"); return p == url.npos ? "" : lower_ascii(url.substr(0, url.find_first_of("/?#", p + 3))); }
std::string canonical(const std::string& url) {
    const auto host = origin(url); std::string path = url.substr(host.size()); path.resize(path.find_first_of("?#") == path.npos ? path.size() : path.find_first_of("?#"));
    std::vector<std::string> parts;
    for (const auto& raw : split(path, "/")) {
        const auto p = url_decode(replace_all(raw, "+", "%2B"));
        if (p == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!p.empty() && p != ".") parts.push_back(url_encode(p));
    }
    std::string result = host; for (const auto& p : parts) result += '/' + p;
    return result + (parts.empty() ? "/" : "");
}
bool within(const std::string& url, const std::string& root) {
    if (!is_safe_http_url(url) || origin(url) != origin(root)) return false;
    const auto a = canonical(url), b = canonical(root);
    return a == b || a.compare(0, b.size() + (b.back() == '/' ? 0 : 1), b + (b.back() == '/' ? "" : "/")) == 0;
}
int64_t timestamp(const std::string& s) {
    const int64_t n = integer(s, -1); if (n >= 0) return n > 100000000000LL ? n / 1000 : n;
    std::tm t{}; std::istringstream in(s); in.imbue(std::locale::classic());
    in >> std::get_time(&t, s.find(',') != s.npos ? "%a, %d %b %Y %H:%M:%S" : "%Y-%m-%dT%H:%M:%S");
    if (in.fail()) { in.clear(); in.str(s); in >> std::get_time(&t, "%Y-%m-%d %H:%M:%S"); } if (in.fail()) return 0;
    int y = t.tm_year + 1900, m = t.tm_mon + 1; y -= m <= 2; const int era = (y >= 0 ? y : y - 399) / 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t.tm_mday - 1, yoe = y - era * 400;
    int64_t seconds = int64_t(era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468) * 86400 + t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
    const auto zone = s.find_first_of("+-", 19);
    if (zone != s.npos && zone + 5 < s.size()) seconds -= (s[zone] == '+' ? 1 : -1) * (integer(s.substr(zone + 1, 2), 0) * 3600 + integer(s.substr(zone + 4, 2), 0) * 60);
    return seconds;
}
void decorate(CloudEntry& e) { e.is_video = !e.is_dir && is_video_filename(e.name); e.is_subtitle = !e.is_dir && is_subtitle_filename(e.name); e.quality = e.is_video ? parse_quality_badge(e.name) : ""; }
void sort_entries(std::vector<CloudEntry>& entries) {
    std::sort(entries.begin(), entries.end(), [](const CloudEntry& a, const CloudEntry& b) { return a.is_dir != b.is_dir ? a.is_dir : a.name < b.name; });
}
struct Cached { CloudListResult result; Clock::time_point until; };
struct State {
    std::mutex mutex;
    std::string profile, drive, token;
    int64_t token_until = 0;
    Clock::time_point last{};
    std::map<std::string, Cached> folders;
};
std::mutex states_mutex, subtitle_mutex;
std::map<std::string, std::shared_ptr<State>> states;
std::shared_ptr<State> account_state(const CloudAccount& a) {
    std::lock_guard<std::mutex> lock(states_mutex); const auto key = a.id.empty() ? quote(a.url) + quote(a.user) + quote(a.secret) : a.id;
    auto& p = states[key]; if (!p) p = std::make_shared<State>(); return p;
}
void configure(State& s, const CloudAccount& a) {
    const auto profile = std::to_string(int(a.kind)) + quote(a.url) + quote(a.user) + quote(a.secret) + quote(a.extra);
    if (s.profile != profile) { s.profile = profile; s.drive.clear(); s.token = a.secret; s.token_until = 0; s.folders.clear(); }
}
void pace(State& s, DriveKind kind, const std::string& url) {
    // Account mutex serializes issuance and cache fills. Configuration can only
    // raise the strict 115 floor; clearing listings never resets this clock.
    const char* setting = std::getenv("JY_CLOUD_MIN_INTERVAL_MS");
    int64_t ms = std::max<int64_t>(0, std::min<int64_t>(60000, setting ? integer(setting, 125) : 125));
    if (kind == DriveKind::Pan115) ms = std::max<int64_t>(ms, 1000);
    if (kind == DriveKind::Alipan) ms = std::max<int64_t>(ms, url.find("getDownloadUrl") != url.npos || url.find("getVideoPreview") != url.npos ? 1120 : 260);
    if (s.last != Clock::time_point{} && ms > 0) {
        const auto until = s.last + std::chrono::milliseconds(ms);
        while (Clock::now() < until && !platform_io_cancelled())
            std::this_thread::sleep_until(std::min(until, Clock::now() + std::chrono::milliseconds(50)));
    }
    s.last = Clock::now();
}
std::string quark_base(DriveKind k) { return k == DriveKind::Quark ? "https://drive.quark.cn/1/clouddrive" : "https://pc-api.uc.cn/1/clouddrive"; }
HeaderList auth_headers(const CloudAccount& a, const State& s) {
    HeaderList h{{"Accept", "application/json"}, {"User-Agent", browser_ua}};
    switch (a.kind) {
    case DriveKind::WebDav:
        if (!a.user.empty() || !a.secret.empty()) h.emplace_back("Authorization", a.user.empty() ? bearer(a.secret) : "Basic " + base64_encode(a.user + ':' + a.secret));
        break;
    case DriveKind::Quark: case DriveKind::UC:
        h[1].second = a.extra.empty() ? browser_ua : a.extra; h.emplace_back("Cookie", a.secret);
        h.emplace_back("Referer", a.kind == DriveKind::Quark ? "https://pan.quark.cn/" : "https://drive.uc.cn/"); break;
    case DriveKind::Pan115:
        h[1].second = "Mozilla/5.0 115Browser/35.6.0.3"; h.emplace_back(open115(a) ? "Authorization" : "Cookie", open115(a) ? bearer(a.secret) : a.secret); break;
    case DriveKind::Cloud189:
        h[0].second = "application/json;charset=UTF-8"; h.emplace_back("Cookie", a.secret); h.emplace_back("Referer", "https://cloud.189.cn/"); break;
    case DriveKind::Baidu: h[1].second = "pan.baidu.com"; break;
    default:
        if (!(a.kind == DriveKind::Pan123 ? s.token : a.secret).empty()) h.emplace_back("Authorization", bearer(a.kind == DriveKind::Pan123 ? s.token : a.secret));
        if (a.kind == DriveKind::Pan123) h.emplace_back("Platform", "open_platform");
        if (a.kind == DriveKind::PikPak && !a.extra.empty()) h.emplace_back("X-Device-ID", a.extra);
    }
    return h;
}
bool api(const CloudAccount& a, State& s, HttpReq req, JVal& j, std::string& err, bool* expired = nullptr) {
    err.clear(); j = JVal(); req.follow_redirects = false; req.max_bytes = 8u * 1024u * 1024u;
    if (!is_safe_http_url(req.url)) { err = "无效的服务器地址"; return false; }
    pace(s, a.kind, req.url); const auto r = http_request(req);
    s.last = Clock::now(); // Pace from completion: even scheduling jitter cannot shorten the interval.
    const bool parsed = json_parse_strict(r.body, j) && j.is_obj();
    if (expired) *expired = r.status == 401 || j.i("code") == 401;
    if (!r.ok()) { err = std::string(drive_meta(a.kind).name) + " 请求失败（HTTP " + std::to_string(r.status) + "），请检查网络或凭据"; return false; }
    if (!parsed) { err = "服务器返回了无效 JSON"; return false; }
    const auto bad_code = [&](const char* key, const char* success) { return j.find(key) && j.s(key) != success; };
    if (bad_code("errno", "0") || bad_code("code", "0") || bad_code("res_code", "0") || bad_code("errorCode", "0") ||
        bad_code("error_code", "0") || (j.find("state") && j.s("state") != "1") || (j.find("status") && j.i("status") != 200) || field(j, "error").valid()) {
        err = "服务拒绝请求，请更新凭据或检查权限；如需验证码，请先在官网完成验证"; return false;
    }
    return true;
}
bool exchange123(const CloudAccount& a, State& s, std::string& err) {
    HttpReq r; r.method = "POST"; r.url = std::string(pan123) + "/api/v1/access_token";
    r.headers = {{"Platform", "open_platform"}, {"Content-Type", "application/json"}};
    r.body = "{\"clientID\":" + quote(a.user) + ",\"clientSecret\":" + quote(a.extra) + '}'; JVal j;
    if (!api(a, s, r, j, err)) return false;
    const auto& data = field(j, "data"); const auto token = data.s("accessToken");
    if (token.empty()) { err = "123 云盘未返回 Token，请检查应用 ID 与密钥"; return false; }
    s.token = token; s.token_until = timestamp(data.s("expiredAt")); return true;
}
bool call(const CloudAccount& a, State& s, const std::string& url, JVal& j, std::string& err, const std::string& body = "", bool form = false) {
    const bool can_refresh = a.kind == DriveKind::Pan123 && !a.user.empty() && !a.extra.empty();
    if (can_refresh && (s.token.empty() || (s.token_until && s.token_until <= std::time(nullptr) + 30)) && !exchange123(a, s, err)) return false;
    HttpReq req; req.url = url; req.body = body; req.method = body.empty() ? "GET" : "POST";
    for (int attempt = 0; attempt < 2; ++attempt) {
        req.headers = auth_headers(a, s); if (!body.empty()) req.headers.emplace_back("Content-Type", form ? "application/x-www-form-urlencoded" : "application/json");
        bool expired = false; if (api(a, s, req, j, err, &expired)) return true;
        if (!can_refresh || !expired || attempt || !exchange123(a, s, err)) return false;
    }
    return false;
}
bool drive_id(const CloudAccount& a, State& s, std::string& err) {
    if (!a.user.empty()) s.drive = a.user;
    if (!s.drive.empty()) return true;
    JVal j; if (!call(a, s, std::string(ali) + "/adrive/v1.0/user/getDriveInfo", j, err, "{}")) return false;
    s.drive = j.s("resource_drive_id"); if (s.drive.empty()) s.drive = j.s("default_drive_id");
    if (s.drive.empty()) err = "阿里云盘未返回云盘 ID，请手动填写";
    return !s.drive.empty();
}
std::string root_folder(const CloudAccount& a, const std::string& folder) {
    if (!folder.empty()) return folder;
    if (!a.root_id.empty()) return a.root_id;
    switch (a.kind) {
    case DriveKind::Alipan: return "root"; case DriveKind::Cloud189: return "-11"; case DriveKind::Baidu: return "/";
    case DriveKind::Quark: case DriveKind::UC: case DriveKind::Pan115: case DriveKind::Pan123: return "0";
    default: return "";
    }
}
std::string collection_url(std::string url) {
    const auto query = url.find_first_of("?#");
    const auto end = query == url.npos ? url.size() : query;
    if (end && url[end - 1] != '/') url.insert(end, "/");
    return url;
}
std::string dav_url(const CloudAccount& a, const std::string& path) {
    const auto base = collection_url(a.url);
    return url_percent_encode(path.empty() ? base : join_http_url(base, path), false);
}
std::string no_cache() { return "&noCache=" + std::to_string(std::random_device{}()); }
std::string pik_base(const CloudAccount& a) { auto b = a.url.empty() ? "https://api-drive.mypikpak.net" : a.url; while (!b.empty() && b.back() == '/') b.pop_back(); return b; }

// A bounded XML tree; only DAV/legacy local names are exposed, never external entities.
std::string unescape(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { out += s[i]; continue; } const auto end = s.find(';', i + 1);
        if (end == s.npos) { out += '&'; continue; } const std::string e(s.substr(i + 1, end - i - 1)); std::string decoded;
        if (e == "amp") decoded = "&"; else if (e == "lt") decoded = "<"; else if (e == "gt") decoded = ">";
        else if (e == "quot") decoded = "\""; else if (e == "apos") decoded = "'";
        else if (!e.empty() && e[0] == '#') {
            unsigned cp = 0; const bool hex = e.size() > 1 && (e[1] == 'x' || e[1] == 'X');
            const auto r = std::from_chars(e.data() + (hex ? 2 : 1), e.data() + e.size(), cp, hex ? 16 : 10);
            if (r.ec == std::errc() && r.ptr == e.data() + e.size() && cp && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff)) append_utf8(decoded, cp);
        }
        if (decoded.empty()) out.append(s.substr(i, end - i + 1)); else out += decoded; i = end;
    }
    return out;
}
struct XmlNode { std::string name, tag, text; std::vector<size_t> children; };
bool xml_tree(std::string_view xml, std::vector<XmlNode>& nodes) {
    nodes.emplace_back(); std::vector<size_t> stack{0}; std::vector<std::map<std::string, std::string>> scopes(1);
    if (xml.size() > 8u * 1024u * 1024u) return false;
    for (size_t p = 0; p < xml.size();) {
        if (xml[p] != '<') { const auto end = xml.find('<', p); const auto n = (end == xml.npos ? xml.size() : end) - p; nodes[stack.back()].text += unescape(xml.substr(p, n)); p += n; continue; }
        if (xml.substr(p, 4) == "<!--" || xml.substr(p, 2) == "<?") {
            const auto stop = xml.substr(p, 4) == "<!--" ? "-->" : "?>"; const auto end = xml.find(stop, p + 2); if (end == xml.npos) return false; p = end + std::strlen(stop); continue;
        }
        if (xml.substr(p, 9) == "<![CDATA[") { const auto end = xml.find("]]>", p + 9); if (end == xml.npos) return false; nodes[stack.back()].text.append(xml.substr(p + 9, end - p - 9)); p = end + 3; continue; }
        if (xml.substr(p, 2) == "<!") return false;
        ++p; const bool closing = p < xml.size() && xml[p] == '/'; if (closing) ++p;
        const size_t begin = p; while (p < xml.size() && !ascii_space(xml[p]) && xml[p] != '/' && xml[p] != '>') ++p;
        const std::string tag(xml.substr(begin, p - begin)); if (tag.empty()) return false;
        auto ns = scopes.back(); bool self = false;
        while (p < xml.size() && xml[p] != '>') {
            if (ascii_space(xml[p])) { ++p; continue; } if (xml[p] == '/' && p + 1 < xml.size() && xml[p + 1] == '>') { self = true; ++p; break; }
            const size_t b = p; while (p < xml.size() && !ascii_space(xml[p]) && xml[p] != '=') ++p; const std::string key(xml.substr(b, p - b));
            while (p < xml.size() && ascii_space(xml[p])) ++p;
            if (closing || p == xml.size() || xml[p++] != '=') return false;
            while (p < xml.size() && ascii_space(xml[p])) ++p;
            if (p == xml.size() || (xml[p] != '\'' && xml[p] != '"')) return false;
            const char q = xml[p++]; const auto end = xml.find(q, p); if (end == xml.npos) return false;
            if (key == "xmlns" || starts_with(key, "xmlns:")) ns[key == "xmlns" ? "" : key.substr(6)] = unescape(xml.substr(p, end - p));
            p = end + 1;
        }
        if (p == xml.size()) return false;
        ++p;
        if (closing) { if (self || stack.size() < 2 || nodes[stack.back()].tag != tag) return false; stack.pop_back(); scopes.pop_back(); continue; }
        const auto colon = tag.find(':'); const auto prefix = colon == tag.npos ? "" : tag.substr(0, colon); const auto it = ns.find(prefix);
        const auto name = it == ns.end() || it->second.empty() || it->second == "DAV:" ? tag.substr(colon == tag.npos ? 0 : colon + 1) : "";
        if (nodes.size() >= 200000 || stack.size() > 64) return false;
        nodes[stack.back()].children.push_back(nodes.size()); nodes.push_back({name, tag, "", {}});
        if (!self) { stack.push_back(nodes.size() - 1); scopes.push_back(std::move(ns)); }
    }
    return stack.size() == 1 && nodes[0].children.size() == 1;
}
const XmlNode& child(const std::vector<XmlNode>& nodes, const XmlNode& parent, const char* name) {
    static const XmlNode empty; for (const auto i : parent.children) if (nodes[i].name == name) return nodes[i]; return empty;
}
CloudEntry parse_entry(const CloudAccount& a, const JVal& j, const std::string& parent, bool dir = false) {
    CloudEntry e; e.parent_id = parent; e.id = j.s("id"); e.name = j.s("name"); e.is_dir = dir; e.size = integer(j.s("size"));
    e.etag = j.s("etag"); e.mime = j.s("mime_type"); std::string modified;
    switch (a.kind) {
    case DriveKind::Alipan: e.id = j.s("file_id"); e.is_dir = j.s("type") == "folder"; modified = j.s("updated_at"); break;
    case DriveKind::Quark: case DriveKind::UC:
        e.id = j.s("fid"); e.name = unescape(j.s("file_name")); e.is_dir = j.s("file", "1") == "0"; modified = j.s("updated_at"); break;
    case DriveKind::Pan115:
        e.is_dir = open115(a) ? j.s("fc") == "0" : j.s("fid").empty(); e.id = !open115(a) && e.is_dir ? j.s("cid") : j.s("fid");
        e.name = j.s(open115(a) ? "fn" : "n"); e.size = integer(j.s(open115(a) ? "fs" : "s")); e.pick_code = j.s("pc"); modified = j.s(open115(a) ? "upt" : "t"); break;
    case DriveKind::Cloud189: modified = j.s("lastOpTime"); break;
    case DriveKind::Baidu:
        e.is_dir = j.i("isdir") == 1; e.id = e.is_dir ? j.s("path") : j.s("fs_id"); e.name = j.s("server_filename"); modified = j.s("server_mtime"); break;
    case DriveKind::Pan123: e.id = j.s("fileId"); e.name = j.s("filename"); e.is_dir = j.i("type") == 1; modified = j.s("updateAt"); break;
    case DriveKind::PikPak: e.is_dir = j.s("kind") == "drive#folder"; modified = j.s("modified_time"); break;
    case DriveKind::OneDrive: e.is_dir = field(j, "folder").is_obj(); e.mime = field(j, "file").s("mimeType"); modified = j.s("lastModifiedDateTime"); break;
    default: break;
    }
    e.mtime = timestamp(modified); decorate(e); return e;
}
} // namespace

const DriveMeta& drive_meta(DriveKind kind) { const int i = int(kind); return metadata[i >= 0 && i < kDriveKindCount ? i : 0]; }
DriveKind drive_kind_from_id(std::string_view id) {
    const auto key = lower_ascii(std::string(id));
    for (const auto& m : metadata) if (key == m.id) return m.kind;
    return DriveKind::WebDav;
}
bool is_video_filename(std::string_view name) {
    const auto e = extension(name);
    return !e.empty() && std::string("|.mkv|.mp4|.avi|.mov|.wmv|.flv|.m4v|.ts|.m2ts|.mts|.webm|.rmvb|.rm|.mpg|.mpeg|.vob|.iso|.m3u8|").find('|' + e + '|') != std::string::npos;
}
bool is_subtitle_filename(std::string_view name) {
    const auto e = extension(name);
    return e == ".ass" || e == ".ssa" || e == ".srt" || e == ".vtt";
}
std::string parse_quality_badge(std::string_view name) {
    const auto n = lower_ascii(std::string(name));
    const auto boundary = [&](size_t p) { return p == n.size() || !std::isalnum(static_cast<unsigned char>(n[p])); };
    const auto has = [&](const std::string& word) {
        size_t p = 0;
        while ((p = n.find(word, p)) != n.npos) {
            const size_t end = p + word.size();
            if ((!p || boundary(p - 1)) && boundary(end)) return true;
            p = end;
        }
        return false;
    };
    if (has("2160p") || has("4k")) return "4K";
    if (has("dolby.vision") || has("dolby vision") || has("dv")) return "DV";
    if (has("hdr") || has("hdr10")) return "HDR";
    if (has("remux")) return "REMUX";
    if (has("1080p")) return "1080P";
    if (has("720p")) return "720P";
    return "";
}
std::string format_file_size(int64_t bytes) {
    if (bytes < 0) return "—";
    const char* units[] = {"B", "KB", "MB", "GB", "TB", "PB", "EB"}; int u = 0; double size = double(bytes);
    while (size >= 1024 && u < 6) { size /= 1024; ++u; } char b[64]; std::snprintf(b, sizeof b, "%.*f", u == 0 || size >= 100 ? 0 : size >= 10 ? 1 : 2, size);
    std::string text(b); if (text.find('.') != text.npos) { while (text.back() == '0') text.pop_back(); if (text.back() == '.') text.pop_back(); } return text + ' ' + units[u];
}
CloudListResult parse_webdav_propfind_xml(std::string_view xml, const std::string& request_url) {
    CloudListResult result; result.folder_id = request_url; std::vector<XmlNode> nodes;
    if (!is_safe_http_url(request_url) || !xml_tree(xml, nodes) || nodes[1].name != "multistatus") { result.err = "WebDAV 返回了无效 XML"; return result; }
    std::set<std::string> seen;
    for (const auto i : nodes[1].children) {
        const auto& r = nodes[i]; if (r.name != "response") continue;
        const auto href = trim(child(nodes, r, "href").text); if (href.empty()) continue;
        const auto url = url_percent_encode(join_http_url(request_url, href), false); const auto key = canonical(url);
        if (!within(url, request_url) || key == canonical(request_url) || !seen.insert(key).second) continue;
        CloudEntry e; e.id = url.substr(origin(url).size()); e.parent_id = request_url; bool valid = false;
        for (const auto ps : r.children) {
            const auto& propstat = nodes[ps]; if (propstat.name != "propstat") continue;
            const auto status = trim(child(nodes, propstat, "status").text); const auto space = status.find(' ');
            if (!status.empty() && (space == status.npos || integer(status.substr(space + 1, 3), 0) / 100 != 2)) continue;
            const auto& props = child(nodes, propstat, "prop"); if (props.name.empty()) continue; valid = true;
            for (const auto p : props.children) {
                const auto& v = nodes[p];
                if (v.name == "displayname") e.name = v.text; else if (v.name == "getcontentlength") e.size = std::max<int64_t>(-1, integer(trim(v.text)));
                else if (v.name == "getetag") e.etag = v.text; else if (v.name == "getlastmodified") e.mtime = timestamp(trim(v.text));
                else if (v.name == "resourcetype") e.is_dir = !child(nodes, v, "collection").name.empty();
            }
        }
        if (!valid) continue;
        if (e.name.empty()) { auto path = e.id.substr(0, e.id.find_first_of("?#")); while (!path.empty() && path.back() == '/') path.pop_back(); e.name = url_decode(replace_all(path.substr(path.find_last_of('/') + 1), "+", "%2B")); }
        decorate(e); result.entries.push_back(std::move(e));
    }
    sort_entries(result.entries); return result;
}
CloudListResult cloud_list(const CloudAccount& a, const std::string& folder_id, bool force) {
    CloudListResult out; out.folder_id = root_folder(a, folder_id);
    auto state = account_state(a); std::lock_guard<std::mutex> lock(state->mutex);
    auto& s = *state; configure(s, a);
    const auto cached = s.folders.find(out.folder_id);
    if (!force && cached != s.folders.end() && Clock::now() < cached->second.until) return cached->second.result;
    if (a.kind == DriveKind::WebDav) {
        HttpReq r; r.url = collection_url(dav_url(a, out.folder_id)); r.method = "PROPFIND";
        r.headers = auth_headers(a, s); r.headers[0].second = "application/xml, text/xml";
        r.headers.emplace_back("Depth", "1"); r.headers.emplace_back("Content-Type", "application/xml; charset=utf-8"); r.follow_redirects = false; r.max_bytes = 8u * 1024u * 1024u;
        r.body = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><d:propfind xmlns:d=\"DAV:\"><d:prop><d:displayname/><d:getcontentlength/><d:resourcetype/><d:getlastmodified/><d:getetag/></d:prop></d:propfind>";
        if (!within(r.url, a.url)) { out.err = "WebDAV 目录不在配置的服务器路径内"; return out; }
        Resp response;
        for (int hop = 0; hop < 5; ++hop) {
            pace(s, a.kind, r.url); response = http_request(r); s.last = Clock::now();
            if (!response.err.empty() || response.status < 300 || response.status >= 400) break;
            const auto location = response.location.empty() ? response.header("Location") : response.location;
            const auto next = join_http_url(r.url, location);
            if (location.empty() || !within(next, a.url)) { out.err = "WebDAV 重定向超出配置的服务器路径"; return out; }
            r.url = next; // Same mount only: preserve PROPFIND, Depth and auth.
        }
        if (!response.ok()) out.err = "WebDAV 请求失败（HTTP " + std::to_string(response.status) + "），请检查地址和凭据";
        else {
            const auto final_url = response.final_url.empty() ? r.url : response.final_url;
            if (!within(final_url, a.url)) { out.err = "WebDAV 响应地址超出配置的服务器路径"; return out; }
            auto parsed = parse_webdav_propfind_xml(response.body, final_url);
            out.entries = std::move(parsed.entries); out.err = parsed.err;
        }
    } else {
        std::string cursor; std::set<std::string> cursors, ids; if (a.kind == DriveKind::Alipan && !drive_id(a, s, out.err)) return out;
        for (int page = 1; page <= 100; ++page) {
            JVal j; std::string url, body, next; const JVal* list = nullptr; int limit = 100; bool more = false;
            const auto f = url_encode(out.folder_id);
            switch (a.kind) {
            case DriveKind::Alipan:
                url = std::string(ali) + "/adrive/v1.0/openFile/list"; body = "{\"drive_id\":" + quote(s.drive) + ",\"parent_file_id\":" + quote(out.folder_id) + ",\"limit\":100,\"order_by\":\"updated_at\",\"marker\":" + quote(cursor) + '}'; break;
            case DriveKind::Quark: case DriveKind::UC:
                url = quark_base(a.kind) + "/file/sort?pr=" + (a.kind == DriveKind::UC ? "UCBrowser" : "ucpro") + "&fr=pc&pdir_fid=" + f + "&_page=" + std::to_string(page) + "&_size=100&_fetch_total=1&_sort=file_type:asc,updated_at:desc"; break;
            case DriveKind::Pan115:
                limit = 200; url = std::string(open115(a) ? "https://proapi.115.com/open/ufile/files?" : "https://webapi.115.com/files?aid=1&") + "cid=" + f + "&limit=200&show_dir=1&offset=" + std::to_string((page - 1) * limit); break;
            case DriveKind::Cloud189:
                url = "https://cloud.189.cn/api/open/file/listFiles.action?pageSize=100&pageNum=" + std::to_string(page) + "&mediaType=0&folderId=" + f + "&iconOption=5&orderBy=lastOpTime&descending=true" + no_cache(); break;
            case DriveKind::Baidu:
                limit = 200; url = "https://pan.baidu.com/rest/2.0/xpan/file?method=list&dir=" + f + "&order=time&desc=1&limit=200&access_token=" + url_encode(a.secret) + "&start=" + std::to_string((page - 1) * limit); break;
            case DriveKind::Pan123: url = std::string(pan123) + "/api/v2/file/list?parentFileId=" + f + "&limit=100&trashed=false" + (cursor.empty() ? "" : "&lastFileId=" + url_encode(cursor)); break;
            case DriveKind::PikPak: url = pik_base(a) + "/drive/v1/files?parent_id=" + f + "&limit=100&thumbnail_size=SIZE_LARGE&with_audit=true" + (cursor.empty() ? "" : "&page_token=" + url_encode(cursor)); break;
            case DriveKind::OneDrive: url = cursor.empty() ? std::string(graph) + (out.folder_id.empty() || out.folder_id == "root" ? "/me/drive/root/children?$top=200" : "/me/drive/items/" + f + "/children?$top=200") : cursor; break;
            default: out.err = "不支持的网盘类型"; return out;
            }
            if (!call(a, s, url, j, out.err, body)) break;
            switch (a.kind) {
            case DriveKind::Alipan: list = j.find("items"); next = j.s("next_marker"); break;
            case DriveKind::Quark: case DriveKind::UC: list = field(j, "data").find("list"); more = field(j, "metadata").i("_total") > page * limit; break;
            case DriveKind::Pan115: list = j.find("data"); more = j.i("count") > page * limit; break;
            case DriveKind::Cloud189: list = field(j, "fileListAO").find("fileList"); more = field(j, "fileListAO").i("count") > 0; break;
            case DriveKind::Baidu: list = j.find("list"); more = list && list->list().size() == size_t(limit); break;
            case DriveKind::Pan123: list = field(j, "data").find("fileList"); next = field(j, "data").s("lastFileId"); if (next == "-1") next.clear(); break;
            case DriveKind::PikPak: list = j.find("files"); next = j.s("next_page_token"); break;
            case DriveKind::OneDrive: list = j.find("value"); next = j.s("@odata.nextLink"); if (!next.empty() && (!is_safe_http_url(next) || origin(next) != origin(graph))) { out.err = "OneDrive 分页地址无效"; } break;
            default: break;
            }
            if (!out.err.empty()) break;
            if ((!list || !list->is_arr()) && !(a.kind == DriveKind::Cloud189 && field(field(j, "fileListAO"), "folderList").is_arr())) { out.err = "服务器未返回目录列表，请检查凭据和权限"; break; }
            const auto before = out.entries.size();
            const auto append = [&](const JVal& rows, bool dir) { for (const auto& row : rows.list()) {
                if ((a.kind == DriveKind::Pan123 && row.i("trashed")) || (a.kind == DriveKind::OneDrive && row.find("remoteItem"))) continue;
                auto e = parse_entry(a, row, out.folder_id, dir); if (!e.id.empty() && ids.insert(e.id).second) out.entries.push_back(std::move(e));
            } };
            if (list) append(*list, false);
            if (a.kind == DriveKind::Cloud189) append(field(field(j, "fileListAO"), "folderList"), true);
            if (!more && next.empty()) break;
            if (page == 100 || out.entries.size() == before || (!next.empty() && !cursors.insert(next).second)) { out.err = "目录分页未取得进展或超过安全上限"; break; }
            cursor = next;
        }
    }
    sort_entries(out.entries);
    if (out.ok()) {
        if (s.folders.size() >= 256) s.folders.clear();
        s.folders[out.folder_id] = {out, Clock::now() + std::chrono::seconds(a.kind == DriveKind::Pan115 ? 90 : 60)};
    }
    return out;
}
bool cloud_resolve(const CloudAccount& a, const CloudEntry& e, ProxyTarget& out, std::string& err) {
    out = ProxyTarget(); err.clear();
    if (e.is_dir) { err = "目录无法播放"; return false; }
    auto state = account_state(a); std::lock_guard<std::mutex> lock(state->mutex);
    auto& s = *state; configure(s, a); JVal j;
    const auto get = [&](const std::string& url, const std::string& body = "", bool form = false) { return call(a, s, url, j, err, body, form); };
    std::string url; HeaderList headers; bool forward = false;
    switch (a.kind) {
    case DriveKind::WebDav:
        url = dav_url(a, e.id); if (!within(url, a.url)) { err = "WebDAV 文件不在配置的服务器路径内"; return false; } headers = auth_headers(a, s); break;
    case DriveKind::Alipan: {
        if (!drive_id(a, s, err)) return false;
        const auto args = "\"drive_id\":" + quote(s.drive) + ",\"file_id\":" + quote(e.id);
        if (get(std::string(ali) + "/adrive/v1.0/openFile/getDownloadUrl", '{' + args + ",\"expire_sec\":14400}")) url = j.s("url");
        if (url.empty()) {
            if (!get(std::string(ali) + "/adrive/v1.0/openFile/getVideoPreviewPlayInfo", '{' + args + ",\"category\":\"live_transcoding\",\"url_expire_sec\":14400}")) return false;
            int64_t best = -1; for (const auto& v : field(field(j, "video_preview_play_info"), "live_transcoding_task_list").list()) {
                const int64_t score = int64_t(v.i("template_width")) * v.i("template_height");
                if (v.s("status") == "finished" && !v.s("url").empty() && score > best) { url = v.s("url"); best = score; }
            }
        }
        break;
    }
    case DriveKind::Quark: case DriveKind::UC:
        if (!get(quark_base(a.kind) + "/file/download?pr=" + (a.kind == DriveKind::UC ? "UCBrowser" : "ucpro") + "&fr=pc", "{\"fids\":[" + quote(e.id) + "]}")) return false;
        for (const auto& v : field(j, "data").list()) if (v.s("fid", e.id) == e.id) { url = v.s("download_url"); break; }
        headers = auth_headers(a, s); forward = true; break;
    case DriveKind::Pan115:
        if (!open115(a)) { err = "115 Cookie 仅支持目录浏览；请改用 OpenAPI Access Token 后播放"; return false; }
        if (e.pick_code.empty()) { err = "115 文件缺少 pick_code，请刷新目录"; return false; }
        if (!get("https://proapi.115.com/open/ufile/downurl", "pick_code=" + url_encode(e.pick_code), true)) return false;
        url = field(field(field(j, "data"), e.id.c_str()), "url").s("url"); headers = {{"User-Agent", "Mozilla/5.0 115Browser/35.6.0.3"}}; forward = true; break;
    case DriveKind::Cloud189:
        if (!get("https://cloud.189.cn/api/portal/getFileInfo.action?fileId=" + url_encode(e.id) + no_cache())) return false;
        if (!j.s("downloadUrl").empty()) url = join_http_url("https://cloud.189.cn/", j.s("downloadUrl"));
        headers = {{"Referer", "https://cloud.189.cn/"}, {"User-Agent", browser_ua}}; break;
    case DriveKind::Baidu: {
        if (integer(e.id, -1) < 0) { err = "百度网盘文件 ID 无效"; return false; }
        if (!get("https://pan.baidu.com/rest/2.0/xpan/multimedia?method=filemetas&fsids=" + url_encode('[' + e.id + ']') + "&dlink=1&access_token=" + url_encode(a.secret))) return false;
        for (const auto& v : field(j, "list").list()) if (v.s("fs_id", e.id) == e.id) { url = v.s("dlink"); break; }
        if (!url.empty()) { const auto fragment = url.find('#'); if (fragment != url.npos) url.resize(fragment); url += (url.find('?') == url.npos ? "?" : "&") + std::string("access_token=") + url_encode(a.secret); }
        headers = {{"User-Agent", "pan.baidu.com"}}; forward = true; break;
    }
    case DriveKind::Pan123:
        if (!get(std::string(pan123) + "/api/v1/file/download_info?fileId=" + url_encode(e.id))) return false;
        url = field(j, "data").s("downloadUrl"); break;
    case DriveKind::PikPak: {
        if (!get(pik_base(a) + "/drive/v1/files/" + url_encode(e.id) + "?_magic=2021&usage=CACHE&thumbnail_size=SIZE_LARGE")) return false;
        int64_t best = -1; for (const auto& v : field(j, "medias").list()) {
            const auto& video = field(v, "video"); const int64_t score = int64_t(video.i("width")) * video.i("height"); const auto link = field(v, "link").s("url");
            if (v.s("is_visible", "1") != "0" && v.s("need_more_quota", "0") == "0" && !link.empty() && score > best) { url = link; best = score; }
        }
        if (url.empty()) url = j.s("web_content_link");
        break;
    }
    case DriveKind::OneDrive:
        if (!get(std::string(graph) + "/me/drive/items/" + url_encode(e.id) + "?$select=@microsoft.graph.downloadUrl,name,size")) return false;
        url = j.s("@microsoft.graph.downloadUrl"); break;
    default: err = "不支持的网盘类型"; return false;
    }
    if (url.empty() || !is_safe_http_url(url)) { err = "未获得有效下载地址，请检查权限或等待转码完成"; return false; }
    out.url = url; out.headers = std::move(headers); out.send_auth_on_redirect = forward; out.filename = e.name; out.mime = e.mime; out.size = e.size;
    out.refresh = [a, e](ProxyTarget& target, std::string& error) {
        // The caller may refresh the very target that owns this closure.
        const auto account = a; const auto entry = e;
        return cloud_resolve(account, entry, target, error);
    };
    err.clear(); return true;
}
bool cloud_test(const CloudAccount& a, int& item_count, std::string& err) {
    auto r = cloud_list(a, a.root_id, true);
    // Only connection testing may discover a conventional mount. Keep explicit
    // folder listings strict, and never retry auth/network errors on another path.
    const auto base = origin(a.url);
    const auto path = a.url.substr(base.size());
    if (a.kind == DriveKind::WebDav && is_safe_http_url(a.url) && (path.empty() || path == "/") &&
        (a.root_id.empty() || a.root_id == "/") && !platform_io_cancelled() &&
        (r.err.find("HTTP 404") != r.err.npos || r.err.find("HTTP 405") != r.err.npos || r.err == "WebDAV 返回了无效 XML")) {
        auto dav = a; dav.url = base + "/dav/"; dav.root_id.clear();
        r = cloud_list(dav, "", true);
    }
    err = r.err; item_count = r.ok() ? int(r.entries.size()) : 0;
    return r.ok();
}
void cloud_clear_cache(const std::string& account_id) {
    std::vector<std::shared_ptr<State>> all;
    { std::lock_guard<std::mutex> lock(states_mutex); for (const auto& p : states) if (account_id.empty() || p.first == account_id) all.push_back(p.second); }
    for (const auto& s : all) { std::lock_guard<std::mutex> lock(s->mutex); s->folders.clear(); }
}
const CloudEntry* cloud_find_subtitle(const CloudEntry& video, const std::vector<CloudEntry>& siblings) {
    const auto stem = lower_ascii(video.name.substr(0, video.name.size() - extension(video.name).size())); const CloudEntry* best = nullptr; int rank = 100;
    for (const auto& e : siblings) {
        if (e.is_dir || !is_subtitle_filename(e.name)) continue;
        const auto ext = extension(e.name), name = lower_ascii(e.name.substr(0, e.name.size() - ext.size()));
        const bool exact = name == stem, prefix = name.size() > stem.size() && name.compare(0, stem.size(), stem) == 0 && std::string("._- ").find(name[stem.size()]) != std::string::npos;
        const int r = (exact ? 0 : 4) + (ext == ".ass" || ext == ".ssa" ? 0 : ext == ".srt" ? 1 : 2);
        if ((exact || prefix) && r < rank) { rank = r; best = &e; }
    }
    return best;
}
std::string cloud_fetch_subtitle_file(const CloudAccount& a, const CloudEntry& sub) {
    if (!is_subtitle_filename(sub.name) || sub.is_dir) return "";
    ProxyTarget target; std::string err;
    if (!cloud_resolve(a, sub, target, err)) return "";
    HttpReq req; req.url = target.url; req.headers = target.headers;
    req.follow_redirects = false; req.max_bytes = 4u * 1024u * 1024u; Resp response;
    for (int hop = 0; hop < 8; ++hop) {
        response = http_request(req);
        if (!response.err.empty()) return "";
        if (response.status < 300 || response.status >= 400) break;
        const auto location = response.location.empty() ? response.header("Location") : response.location;
        if (location.empty()) return "";
        const auto next = join_http_url(req.url, location);
        if (!is_safe_http_url(next) || (starts_with(lower_ascii(req.url), "https:") && !starts_with(lower_ascii(next), "https:"))) return "";
        if (!target.send_auth_on_redirect && origin(next) != origin(req.url)) {
            req.headers.erase(std::remove_if(req.headers.begin(), req.headers.end(), [](const auto& h) {
                const auto k = lower_ascii(h.first);
                return k == "authorization" || k == "cookie" || k == "proxy-authorization";
            }), req.headers.end());
        }
        req.url = next;
    }
    if (!response.ok() || response.body.empty() || response.body.size() > req.max_bytes) return "";
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : quote(a.id) + quote(a.url) + quote(sub.id) + quote(sub.etag)) { hash ^= c; hash *= 1099511628211ULL; }
    std::lock_guard<std::mutex> lock(subtitle_mutex); std::error_code ec;
    const auto dir = std::filesystem::u8path(data_dir()) / "sub_cache";
    std::filesystem::create_directories(dir, ec); if (ec) return "";
    const auto path = dir / (std::to_string(hash) + extension(sub.name));
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(response.body.data(), std::streamsize(response.body.size())); file.close();
    if (!file) { std::filesystem::remove(path, ec); return ""; }
    return path.u8string();
}
} // namespace jy
