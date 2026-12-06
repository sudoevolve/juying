// Offline only: g++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-unused-parameter
//   -Isrc tools/cloud_test.cpp src/cloud.cpp -o cloud_test
// Run with --ttl to also exercise the real 60/90 second steady-clock deadlines.
#include "cloud.h"
#include "json.h"
#include "text.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace test {
using namespace jy;
using Clock = std::chrono::steady_clock;
std::atomic<int> checks{0};
int suites = 0, failed = 0;
std::mutex mock_mutex;
struct Expected { std::string method, url; Resp response; std::function<void(const HttpReq&)> inspect; };
std::deque<Expected> pending;
std::vector<Clock::time_point> calls;
std::string cache_dir;
void require(bool condition, const std::string& label) { ++checks; if (!condition) throw std::runtime_error(label); }
std::string header(const HeaderList& h, const std::string& name) {
    for (const auto& p : h) if (lower_ascii(p.first) == lower_ascii(name)) return p.second;
    return "";
}
JVal json(const std::string& body) { JVal j; require(json_parse_strict(body, j), "request JSON parses"); return j; }
void expect(const std::string& method, const std::string& url, const std::string& body,
            std::function<void(const HttpReq&)> inspect = {}, int status = 200) {
    Resp response; response.status = status; response.body = body;
    std::lock_guard<std::mutex> lock(mock_mutex); pending.push_back({method, url, response, std::move(inspect)});
}
void drained() { std::lock_guard<std::mutex> lock(mock_mutex); require(pending.empty(), "all expected HTTP requests consumed"); }
void run(const char* name, const std::function<void()>& test_case) {
    ++suites;
    try { test_case(); drained(); std::cout << "PASS " << name << '\n'; }
    catch (const std::exception& e) { ++failed; std::cout << "FAIL " << name << ": " << e.what() << '\n'; }
    std::lock_guard<std::mutex> lock(mock_mutex); pending.clear();
}
CloudAccount account(DriveKind kind, const std::string& suffix = "") {
    CloudAccount a; a.kind = kind; a.id = std::string(drive_meta(kind).id) + suffix; a.secret = "test-secret+value"; return a;
}
CloudEntry entry(const std::string& id = "f1", const std::string& name = "Movie.2160P.mkv") {
    CloudEntry e; e.id = id; e.name = name; e.size = 1524713390; e.is_video = true; return e;
}
const CloudEntry& file(const CloudListResult& r) {
    require(r.ok(), "list succeeds"); require(r.entries.size() == 2, "list has folder and file");
    require(r.entries[0].is_dir && !r.entries[1].is_dir, "folder sorted first");
    require(r.entries[1].is_video, "video classified"); require(r.entries[1].size == 9007199254740993LL, "64-bit size preserved"); return r.entries[1];
}
void auth(const HttpReq& r, const std::string& token = "test-secret+value") {
    require(header(r.headers, "Authorization") == "Bearer " + token, "exact Bearer profile");
    require(header(r.headers, "Cookie").empty(), "Bearer profile has no Cookie");
}
void resolved(const ProxyTarget& out, const std::string& url, bool forward) {
    require(out.url == url, "resolved download URL"); require(out.send_auth_on_redirect == forward, "redirect authorization policy");
    require(bool(out.refresh), "refresh closure present"); require(!out.filename.empty() && out.size >= 0, "file metadata retained");
}
std::string response(const std::string& href, const std::string& props, const std::string& prefix = "D:") {
    return '<' + prefix + "response><" + prefix + "href>" + href + "</" + prefix + "href><" + prefix + "propstat><" + prefix + "prop>" + props + "</" + prefix + "prop><" + prefix + "status>HTTP/1.1 200 OK</" + prefix + "status></" + prefix + "propstat></" + prefix + "response>";
}
std::string dav_listing() {
    return "<D:multistatus xmlns:D=\"DAV:\" xmlns:d=\"DAV:\">" +
        response("/dav/Movies/Movie.2160P.mkv", "<d:getcontentlength>9007199254740993</d:getcontentlength><d:resourcetype/><d:getetag>&quot;abc&amp;1&quot;</d:getetag><d:getlastmodified>Tue, 02 Jan 2024 03:04:05 GMT</d:getlastmodified>") +
        response("/dav/Movies/", "<D:resourcetype><D:collection/></D:resourcetype>") +
        response("/dav/Movies/Z-folder/", "<D:displayname>Z-folder</D:displayname><D:resourcetype><D:collection/></D:resourcetype>") + "</D:multistatus>";
}
const std::string huge = "9007199254740993";
const std::string ali_base = "https://openapi.alipan.com";
const std::string gbase = "https://graph.microsoft.com/v1.0";
const std::string p123 = "https://open-api.123pan.com";
const std::string empty_graph = "{\"value\":[]}";
const std::string graph_listing = "{\"value\":[{\"id\":\"f1\",\"name\":\"Movie.2160P.mkv\",\"size\":" + huge + ",\"file\":{\"mimeType\":\"video/mp4\"}},{\"id\":\"d1\",\"name\":\"Z-folder\",\"folder\":{}}]}";
const std::string empty_115 = "{\"state\":true,\"data\":[],\"count\":0}";
} // namespace test

namespace jy {
Resp http_request(const HttpReq& req) {
    test::Expected expected;
    { std::lock_guard<std::mutex> lock(test::mock_mutex); test::require(!test::pending.empty(), "unexpected HTTP request (offline mock only)"); expected = std::move(test::pending.front()); test::pending.pop_front(); test::calls.push_back(test::Clock::now()); }
    test::require(req.method == expected.method, "HTTP method");
    const bool wildcard = !expected.url.empty() && expected.url.back() == '*';
    test::require(wildcard ? req.url.compare(0, expected.url.size() - 1, expected.url, 0, expected.url.size() - 1) == 0 : req.url == expected.url, "HTTP URL and query");
    test::require(!req.follow_redirects, "credential-bearing requests use explicit redirect policy");
    test::require(req.max_bytes <= 8u * 1024u * 1024u, "bounded request body");
    if (expected.inspect) expected.inspect(req);
    return expected.response;
}
std::string Resp::header(std::string_view name) const { return test::header(headers, std::string(name)); }
bool platform_io_cancelled() { return false; }
std::string base64_encode(std::string_view s) {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; unsigned acc = 0; int bits = 0;
    for (unsigned char c : s) { acc = (acc << 8) | c; bits += 8; while (bits >= 6) { bits -= 6; out += alphabet[(acc >> bits) & 63]; } }
    if (bits) out += alphabet[(acc << (6 - bits)) & 63];
    while (out.size() % 4) out += '=';
    return out;
}
std::string url_encode(const std::string& s) { return url_percent_encode(s, true); }
std::string url_decode(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) { unsigned n = 0; const auto r = std::from_chars(s.data() + i + 1, s.data() + i + 3, n, 16); if (r.ec == std::errc() && r.ptr == s.data() + i + 3) { out += char(n); i += 2; continue; } }
        out += s[i];
    }
    return out;
}
bool is_safe_http_url(std::string_view url) {
    const auto low = lower_ascii(std::string(url)); const auto p = low.find("://");
    if (p == low.npos || (low.substr(0, p) != "https" && low.substr(0, p) != "http")) return false;
    const auto authority = low.substr(p + 3, low.find_first_of("/?#", p + 3) - p - 3);
    if (authority.empty() || authority.find('@') != authority.npos || authority.find(' ') != authority.npos) return false;
    for (unsigned char c : url) if (c < 32 || c == 127 || c == '\\' || c == '"' || c == '\'') return false;
    return true;
}
std::string join_http_url(std::string_view base_view, std::string_view ref_view) {
    const std::string base(base_view), ref(ref_view); const auto scheme = base.find("://");
    if (ref.find(':') < ref.find_first_of("/?#")) return ref;
    if (ref.compare(0, 2, "//") == 0) return base.substr(0, scheme) + ':' + ref;
    const auto start = base.find('/', scheme + 3); const auto origin = base.substr(0, start);
    if (ref.empty()) return base;
    if (ref[0] == '/') return origin + ref;
    if (ref[0] == '?') return base.substr(0, base.find_first_of("?#")) + ref;
    const auto clean = base.substr(0, base.find_first_of("?#"));
    return start == base.npos ? base + '/' + ref : clean.substr(0, clean.rfind('/') + 1) + ref;
}
std::string data_dir() { return test::cache_dir; }
} // namespace jy

namespace test {
void metadata_and_utilities() {
    for (int i = 0; i < kDriveKindCount; ++i) {
        const auto& m = drive_meta(static_cast<DriveKind>(i)); require(m.kind == static_cast<DriveKind>(i), "all ten metadata entries");
        require(drive_kind_from_id(m.id) == m.kind, "drive ID round-trip"); require(*m.name && *m.hint, "Chinese name and useful hint");
        int fields = 0; for (const auto* label : {m.url_label, m.user_label, m.secret_label, m.extra_label}) fields += *label != '\0';
        require(fields >= 1 && fields <= 3, "only required account fields");
    }
    require(drive_kind_from_id("ONEDRIVE") == DriveKind::OneDrive && drive_kind_from_id("unknown") == DriveKind::WebDav, "ID normalization and fallback");
    require(drive_meta(static_cast<DriveKind>(99)).kind == DriveKind::WebDav, "invalid enum metadata safe");
    for (const auto* name : {"Movie.MKV", "a.mp4", "b.TS", "c.webm", "d.m3u8", "e.rmvb"}) require(is_video_filename(name), "video extensions");
    require(!is_video_filename("mkv") && !is_video_filename("a.mkv.txt"), "non-video classification");
    for (const auto* name : {"Movie.ASS", "a.ssa", "a.srt", "a.VTT"}) require(is_subtitle_filename(name), "subtitle extensions");
    require(!is_subtitle_filename("a.ass.bak"), "subtitle suffix exact");
    for (const auto& p : std::vector<std::pair<std::string, std::string>>{{"Movie.2160P.mkv", "4K"}, {"Movie.4K.mp4", "4K"}, {"Movie.HDR10.mkv", "HDR"}, {"Movie.DV.mkv", "DV"}, {"Movie.REMUX.mkv", "REMUX"}, {"Movie.1080p.mkv", "1080P"}, {"Movie.720P.mp4", "720P"}, {"Movie.mkv", ""}}) require(parse_quality_badge(p.first) == p.second, "quality badge");
    require(parse_quality_badge("Movie.DVD.mkv").empty() && parse_quality_badge("4Kids.mkv").empty(), "quality words require boundaries");
    require(format_file_size(1524713390) == "1.42 GB", "GB precision"); require(format_file_size(820LL * 1024 * 1024) == "820 MB", "MB precision");
    require(format_file_size(12698) == "12.4 KB", "KB precision"); require(format_file_size(0) == "0 B" && format_file_size(1024) == "1 KB" && format_file_size(-1) == "—", "zero and unknown sizes");
    CloudEntry video = entry("v", "Movie.mkv"); std::vector<CloudEntry> siblings{entry("1", "Movie.zh.srt"), entry("2", "Movie.chs.ass"), entry("3", "Movie2.ass")};
    require(cloud_find_subtitle(video, siblings) == &siblings[1], "prefix ASS preferred");
    siblings.push_back(entry("4", "Movie.srt")); require(cloud_find_subtitle(video, siblings) == &siblings[3], "exact stem before prefix");
    siblings.push_back(entry("5", "movie.SSA")); require(cloud_find_subtitle(video, siblings) == &siblings[4], "exact SSA preferred, case insensitive");
    siblings[4].is_dir = true; require(cloud_find_subtitle(video, siblings) == &siblings[3], "folders excluded");
    require(cloud_find_subtitle(entry("x", "Different.mp4"), siblings) == nullptr, "no false subtitle match");
}
void xml_cases() {
    const auto list = parse_webdav_propfind_xml(dav_listing(), "https://dav.example/dav/Movies/"); const auto& f = file(list);
    require(f.name == "Movie.2160P.mkv" && f.etag == "\"abc&1\"" && f.mtime == 1704164645, "DAV decoded properties and date");
    for (const auto& prefix : {std::string("D:"), std::string("d:"), std::string("dav:"), std::string("")}) {
        const auto ns = prefix.empty() ? "" : " xmlns:" + prefix.substr(0, prefix.size() - 1) + "=\"DAV:\"";
        const auto xml = '<' + prefix + "multistatus" + ns + '>' + response("/dav/%E4%B8%AD%E6%96%87/%E7%94%B5%E5%BD%B1.mkv", '<' + prefix + "getcontentlength>42</" + prefix + "getcontentlength>", prefix) + response("/dav/中文/", "", prefix) + "</" + prefix + "multistatus>";
        const auto r = parse_webdav_propfind_xml(xml, "https://dav.example/dav/%E4%B8%AD%E6%96%87");
        require(r.ok() && r.entries.size() == 1 && r.entries[0].name == "电影.mkv", "namespace and encoded CJK self-entry normalization");
    }
    const auto tricky = "<multistatus xmlns=\"DAV:\" xmlns:x=\"urn:foreign\">" + response("a+b%2520%2Fc.mkv", "<displayname>A &amp;amp; B &#x4e2d; &#25991;</displayname><x:getcontentlength>999</x:getcontentlength><getcontentlength>42</getcontentlength>", "") +
        response("//evil.example/dav/foreign.mkv", "", "") + response("/other/escape.mkv", "", "") + response("../escape.mkv", "", "") + "</multistatus>";
    auto r = parse_webdav_propfind_xml(tricky, "https://dav.example/dav/");
    require(r.ok() && r.entries.size() == 1 && r.entries[0].size == 42, "foreign namespaces and escaping hrefs excluded");
    require(r.entries[0].name == "A &amp; B 中 文" && r.entries[0].id == "/dav/a+b%2520%2Fc.mkv", "entities unescaped once, locator stays encoded");
    r = parse_webdav_propfind_xml("<multistatus>" + response("a+b%2520%2Fc.mkv", "<resourcetype/>", "") + "</multistatus>", "https://dav.example/dav/");
    require(r.entries[0].name == "a+b%20/c.mkv", "path plus and encoded slash display decoding once");
    const std::string mixed = "<multistatus><response><href>/dav/ok.mkv</href><propstat><prop><displayname>Wrong</displayname><getcontentlength>999</getcontentlength></prop><status>HTTP/1.1 404 Not Found</status></propstat><propstat><prop><getcontentlength>7</getcontentlength></prop><status>HTTP/1.1 200 OK</status></propstat></response></multistatus>";
    r = parse_webdav_propfind_xml(mixed, "https://dav.example/dav/"); require(r.entries.size() == 1 && r.entries[0].name == "ok.mkv" && r.entries[0].size == 7, "only successful propstats merged");
    for (const auto* invalid : {"<multistatus><response></multistatus>", "<!DOCTYPE x SYSTEM 'file:///etc/passwd'><multistatus/>", "<x:multistatus xmlns:x='foreign'/>", "not XML"}) require(!parse_webdav_propfind_xml(invalid, "https://dav.example/dav/").ok(), "invalid XML and DTD rejected");
    std::string deep; for (int i = 0; i < 70; ++i) deep += "<x>"; for (int i = 0; i < 70; ++i) deep += "</x>";
    require(!parse_webdav_propfind_xml(deep, "https://dav.example/").ok(), "XML depth bounded");
    require(!parse_webdav_propfind_xml(std::string(8u * 1024u * 1024u + 1, ' '), "https://dav.example/").ok(), "XML body bounded");
}
void webdav() {
    auto a = account(DriveKind::WebDav); a.url = "https://dav.example/dav/"; a.root_id = "Movies"; a.user = "alice"; a.secret = "secret";
    const auto inspect = [](const HttpReq& req) { require(header(req.headers, "Authorization") == "Basic YWxpY2U6c2VjcmV0", "Basic auth"); require(header(req.headers, "Depth") == "1", "DAV depth"); require(header(req.headers, "Content-Type") == "application/xml; charset=utf-8", "DAV content type"); require(req.body.find("<d:propfind xmlns:d=\"DAV:\">") != req.body.npos && req.body.find("<d:getlastmodified/>") != req.body.npos, "standard PROPFIND body"); };
    expect("PROPFIND", "https://dav.example/dav/Movies/", dav_listing(), inspect, 207);
    const auto r = cloud_list(a); const auto e = file(r); require(e.quality == "4K", "DAV quality");
    require(cloud_list(a).entries.size() == 2, "DAV cached"); ProxyTarget t; std::string err = "old";
    require(cloud_resolve(a, e, t, err), "DAV resolve"); resolved(t, "https://dav.example/dav/Movies/Movie.2160P.mkv", false);
    require(header(t.headers, "Authorization") == "Basic YWxpY2U6c2VjcmV0" && err.empty(), "DAV target credentials and error reset");
    require(t.refresh(t, err), "DAV refresh can replace itself");
    require(!cloud_resolve(a, entry("https://evil.example/video.mkv"), t, err) && t.url.empty(), "DAV cross-origin resolve rejected");
    require(!cloud_resolve(a, entry("/other/video.mkv"), t, err), "DAV outside mount rejected");
    for (const auto& secret : {std::string("Bearer token"), std::string("token")}) {
        a.user.clear(); a.secret = secret;
        require(cloud_resolve(a, e, t, err), "DAV Bearer resolve"); require(header(t.headers, "Authorization") == "Bearer token", "DAV Bearer no double prefix");
    }
    a.secret.clear(); require(cloud_resolve(a, e, t, err) && header(t.headers, "Authorization").empty(), "anonymous DAV");
    a.user = "alice"; a.secret = "secret";
    expect("PROPFIND", "https://dav.example/dav/Movies/", "", inspect, 301); pending.back().response.location = "/dav/Movies/canonical/";
    expect("PROPFIND", "https://dav.example/dav/Movies/canonical/", "<multistatus>" + response("track.mkv", "<getcontentlength>7</getcontentlength>", "") + "</multistatus>", inspect, 207);
    const auto redirected = cloud_list(a, "", true);
    require(redirected.ok() && redirected.entries.size() == 1 && redirected.entries[0].id == "/dav/Movies/canonical/track.mkv", "DAV redirects preserve method and resolve relative href at final collection");
    expect("PROPFIND", "https://dav.example/dav/Movies/", "", inspect, 302); pending.back().response.location = "https://evil.example/dav/";
    require(!cloud_list(a, "", true).ok(), "DAV directory redirects cannot leak Basic auth");
}
void alipan() {
    auto a = account(DriveKind::Alipan);
    expect("POST", ali_base + "/adrive/v1.0/user/getDriveInfo", R"({"resource_drive_id":"resource","default_drive_id":"default"})", [](const HttpReq& r) { auth(r); require(r.body == "{}", "discovery POST body"); });
    const auto inspect = [](const HttpReq& r) { auth(r); const auto j = json(r.body); require(j.s("drive_id") == "resource" && j.s("parent_file_id") == "root" && j.i("limit") == 100 && j.s("order_by") == "updated_at", "Ali list payload"); require(header(r.headers, "Content-Type") == "application/json", "Ali JSON content type"); };
    expect("POST", ali_base + "/adrive/v1.0/openFile/list", "{\"items\":[{\"file_id\":\"f1\",\"name\":\"Movie.2160P.mkv\",\"type\":\"file\",\"size\":" + huge + "}],\"next_marker\":\"next+page\"}", inspect);
    expect("POST", ali_base + "/adrive/v1.0/openFile/list", R"({"items":[{"file_id":"d1","name":"Z-folder","type":"folder"}]})", [&](const HttpReq& r) { inspect(r); require(json(r.body).s("marker") == "next+page", "Ali marker paging"); });
    const auto r = cloud_list(a); const auto e = file(r); ProxyTarget t; std::string err;
    auto download = [&](const std::string& body, int status = 200) { expect("POST", ali_base + "/adrive/v1.0/openFile/getDownloadUrl", body, [](const HttpReq& req) { auth(req); auto j = json(req.body); require(j.s("drive_id") == "resource" && j.s("file_id") == "f1" && j.i("expire_sec") == 14400, "Ali download payload"); }, status); };
    download(R"({"url":"https://cdn.example/ali"})"); require(cloud_resolve(a, e, t, err), "Ali direct URL"); resolved(t, "https://cdn.example/ali", false); require(t.headers.empty(), "Ali token absent on CDN");
    download(R"({"code":"Forbidden","message":"test-secret+value"})", 403);
    expect("POST", ali_base + "/adrive/v1.0/openFile/getVideoPreviewPlayInfo", R"({"video_preview_play_info":{"live_transcoding_task_list":[{"status":"running","template_width":7680,"template_height":4320,"url":"https://cdn.example/pending"},{"status":"finished","template_width":1920,"template_height":1080,"url":"https://cdn.example/1080"},{"status":"finished","template_width":3840,"template_height":2160,"url":"https://cdn.example/4k"}]}})", [](const HttpReq& req) { const auto j = json(req.body); require(j.s("category") == "live_transcoding" && j.i("url_expire_sec") == 14400, "Ali preview payload"); });
    require(t.refresh(t, err), "Ali refresh with preview fallback"); resolved(t, "https://cdn.example/4k", false); require(err.empty(), "fallback clears original error");
    a.id += "-configured"; a.user = "manual";
    expect("POST", ali_base + "/adrive/v1.0/openFile/list", R"({"items":[]})", [](const HttpReq& req) { require(json(req.body).s("drive_id") == "manual", "explicit Ali drive skips discovery"); });
    require(cloud_list(a).ok(), "configured Ali drive");
}
void quark_uc() {
    for (const auto kind : {DriveKind::Quark, DriveKind::UC}) {
        auto a = account(kind); a.secret = "cookie=test-cookie"; a.extra = "Stable Desktop UA";
        const std::string base = kind == DriveKind::Quark ? "https://drive.quark.cn/1/clouddrive" : "https://pc-api.uc.cn/1/clouddrive";
        const std::string referer = kind == DriveKind::Quark ? "https://pan.quark.cn/" : "https://drive.uc.cn/";
        auto check_headers = [&](const HttpReq& r) { require(header(r.headers, "Cookie") == a.secret && header(r.headers, "Referer") == referer && header(r.headers, "User-Agent") == a.extra, "shared Quark/UC credential and UA profile"); };
        expect("GET", base + "/file/sort?pr=" + (kind == DriveKind::UC ? "UCBrowser" : "ucpro") + "&fr=pc&pdir_fid=0&_page=1&_size=100&_fetch_total=1&_sort=file_type:asc,updated_at:desc", "{\"status\":200,\"code\":0,\"data\":{\"list\":[{\"fid\":\"f1\",\"file_name\":\"Movie.2160P.mkv\",\"file\":true,\"size\":" + huge + ",\"updated_at\":1704164645000},{\"fid\":\"d1\",\"file_name\":\"Z &amp; folder\",\"file\":false}]},\"metadata\":{\"_total\":2}}", check_headers);
        const auto r = cloud_list(a); const auto e = file(r); require(r.entries[0].name == "Z & folder" && e.mtime == 1704164645, "Quark entities and millisecond timestamps");
        auto download = [&](const std::string& link) { expect("POST", base + "/file/download?pr=" + (kind == DriveKind::UC ? "UCBrowser" : "ucpro") + "&fr=pc", "{\"status\":200,\"code\":0,\"data\":[{\"fid\":\"other\",\"download_url\":\"https://cdn.example/wrong\"},{\"fid\":\"f1\",\"download_url\":\"" + link + "\"}]}", [&](const HttpReq& req) { check_headers(req); require(req.body == R"({"fids":["f1"]})", "Quark fids payload"); require(header(req.headers, "Content-Type") == "application/json", "Quark JSON content type"); }); };
        ProxyTarget t; std::string err; download("https://cdn.example/quark"); require(cloud_resolve(a, e, t, err), "Quark/UC resolve"); resolved(t, "https://cdn.example/quark", true);
        require(header(t.headers, "Cookie") == a.secret && header(t.headers, "Referer") == referer && header(t.headers, "User-Agent") == a.extra, "Quark playback headers");
        download("https://cdn.example/quark-fresh"); require(t.refresh(t, err) && t.url == "https://cdn.example/quark-fresh", "Quark/UC refresh");
    }
}
void pan115() {
    auto a = account(DriveKind::Pan115); const auto first = calls.size();
    const std::string list_url = "https://proapi.115.com/open/ufile/files?cid=0&limit=200&show_dir=1&offset=0";
    const auto inspect = [](const HttpReq& r) { auth(r); require(header(r.headers, "User-Agent") == "Mozilla/5.0 115Browser/35.6.0.3", "115 fixed UA"); };
    expect("GET", list_url, "{\"state\":true,\"count\":2,\"data\":[{\"fid\":\"f1\",\"fn\":\"Movie.2160P.mkv\",\"fc\":\"1\",\"fs\":\"" + huge + "\",\"pc\":\"p+c /\"},{\"fid\":\"d1\",\"fn\":\"Z-folder\",\"fc\":\"0\"}]}", inspect);
    const auto r = cloud_list(a); const auto e = file(r); require(e.pick_code == "p+c /", "115 pick code preserved");
    auto download = [&](const char* path) { expect("POST", "https://proapi.115.com/open/ufile/downurl", std::string("{\"state\":true,\"data\":{\"f1\":{\"url\":{\"url\":\"https://cdn.example/") + path + "\"}}}}", [&](const HttpReq& req) { inspect(req); require(req.body == "pick_code=p%2Bc%20%2F" && header(req.headers, "Content-Type") == "application/x-www-form-urlencoded", "115 form and selector"); }); };
    ProxyTarget t; std::string err; download("115"); require(cloud_resolve(a, e, t, err), "115 Open resolve"); resolved(t, "https://cdn.example/115", true);
    require(header(t.headers, "User-Agent") == "Mozilla/5.0 115Browser/35.6.0.3" && header(t.headers, "Authorization").empty(), "115 exact UA without API bearer on CDN");
    download("115-fresh"); require(t.refresh(t, err) && t.url == "https://cdn.example/115-fresh", "115 refresh");
    for (size_t i = first + 1; i < calls.size(); ++i) require(calls[i] - calls[i - 1] >= std::chrono::milliseconds(1000), "115 minimum 1000ms spacing even when configured zero");
    a.id += "-cookie"; a.secret = "UID=u; CID=c; SEID=s";
    expect("GET", "https://webapi.115.com/files?aid=1&cid=0&limit=200&show_dir=1&offset=0", "{\"state\":true,\"count\":2,\"data\":[{\"fid\":\"f1\",\"cid\":\"0\",\"n\":\"Movie.2160P.mkv\",\"s\":\"" + huge + "\",\"pc\":\"pick\"},{\"cid\":\"d1\",\"pid\":\"0\",\"n\":\"Z-folder\"}]}", [&](const HttpReq& req) { require(header(req.headers, "Cookie") == a.secret && header(req.headers, "Authorization").empty(), "115 cookie list auth"); });
    const auto cookie = cloud_list(a); file(cookie);
    require(!cloud_resolve(a, cookie.entries[1], t, err) && err.find("OpenAPI") != err.npos && err.find(a.secret) == err.npos, "115 cookie download actionable unsupported mode");
    a.id += "-bearer"; a.secret = "Bearer padded==";
    expect("GET", list_url, empty_115, [](const HttpReq& req) { auth(req, "padded=="); }); require(cloud_list(a).ok(), "explicit Bearer wins over equal separator");
}
void cloud189() {
    auto a = account(DriveKind::Cloud189); a.secret = "189_cookie=value";
    auto inspect = [&](const HttpReq& r) { require(header(r.headers, "Cookie") == a.secret && header(r.headers, "Accept") == "application/json;charset=UTF-8" && header(r.headers, "Referer") == "https://cloud.189.cn/", "189 cookie profile"); require(r.url.back() >= '0' && r.url.back() <= '9', "189 cache busting nonce"); };
    const auto list_url = [](int page) { return "https://cloud.189.cn/api/open/file/listFiles.action?pageSize=100&pageNum=" + std::to_string(page) + "&mediaType=0&folderId=-11&iconOption=5&orderBy=lastOpTime&descending=true&noCache=*"; };
    expect("GET", list_url(1), "{\"res_code\":0,\"fileListAO\":{\"count\":2,\"folderList\":[{\"id\":\"d1\",\"name\":\"Z-folder\"}],\"fileList\":[{\"id\":\"f1\",\"name\":\"Movie.2160P.mkv\",\"size\":" + huge + "}]}}", inspect);
    expect("GET", list_url(2), R"({"res_code":0,"fileListAO":{"count":0,"folderList":[],"fileList":[]}})", inspect);
    const auto r = cloud_list(a); const auto e = file(r); require(r.folder_id == "-11", "189 root ID"); ProxyTarget t; std::string err;
    expect("GET", "https://cloud.189.cn/api/portal/getFileInfo.action?fileId=f1&noCache=*", R"({"res_code":0,"downloadUrl":"//cdn.example/189"})", inspect);
    require(cloud_resolve(a, e, t, err), "189 resolve"); resolved(t, "https://cdn.example/189", false);
    require(header(t.headers, "Referer") == "https://cloud.189.cn/" && !header(t.headers, "User-Agent").empty(), "189 playback headers");
    expect("GET", "https://cloud.189.cn/api/portal/getFileInfo.action?fileId=f1&noCache=*", R"({"downloadUrl":"https://cdn.example/189-fresh"})", inspect);
    require(t.refresh(t, err) && t.url == "https://cdn.example/189-fresh", "189 refresh");
    expect("GET", "https://cloud.189.cn/api/portal/getFileInfo.action?fileId=f1&noCache=*", "{}"); require(!cloud_resolve(a, e, t, err), "189 missing download URL rejected");
}
void baidu() {
    auto a = account(DriveKind::Baidu); const auto token = url_encode(a.secret);
    expect("GET", "https://pan.baidu.com/rest/2.0/xpan/file?method=list&dir=%2F&order=time&desc=1&limit=200&access_token=" + token + "&start=0", "{\"errno\":0,\"list\":[{\"fs_id\":9007199254740993,\"server_filename\":\"Movie.2160P.mkv\",\"size\":" + huge + ",\"isdir\":0},{\"fs_id\":2,\"path\":\"/Z folder\",\"server_filename\":\"Z-folder\",\"isdir\":1}]}", [](const HttpReq& r) { require(header(r.headers, "Authorization").empty(), "Baidu token in query only"); });
    const auto r = cloud_list(a); const auto e = file(r); require(e.id == huge && r.entries[0].id == "/Z folder", "Baidu numeric ID exact, folder locator is path");
    const auto meta = "https://pan.baidu.com/rest/2.0/xpan/multimedia?method=filemetas&fsids=%5B" + huge + "%5D&dlink=1&access_token=" + token;
    expect("GET", meta, "{\"errno\":0,\"list\":[{\"fs_id\":" + huge + ",\"dlink\":\"https://cdn.example/baidu\"}]}");
    ProxyTarget t; std::string err; require(cloud_resolve(a, e, t, err), "Baidu resolve"); resolved(t, "https://cdn.example/baidu?access_token=" + token, true);
    require(header(t.headers, "User-Agent") == "pan.baidu.com", "mandatory Baidu UA");
    expect("GET", meta, "{\"errno\":0,\"list\":[{\"fs_id\":" + huge + ",\"dlink\":\"https://cdn.example/baidu?sign=x\"}]}");
    require(t.refresh(t, err) && t.url == "https://cdn.example/baidu?sign=x&access_token=" + token, "Baidu refresh preserves dlink query");
}
void pan123() {
    auto a = account(DriveKind::Pan123); a.user = "client\"ID"; a.extra = "client-secret"; a.secret.clear();
    const auto exchange = [&](const std::string& token, const std::string& expiry = "2100-01-01T00:00:00+08:00") { expect("POST", p123 + "/api/v1/access_token", "{\"code\":0,\"data\":{\"accessToken\":\"" + token + "\",\"expiredAt\":\"" + expiry + "\"}}", [&](const HttpReq& r) { require(header(r.headers, "Platform") == "open_platform" && header(r.headers, "Authorization").empty(), "123 token exchange headers"); const auto j = json(r.body); require(j.s("clientID") == a.user && j.s("clientSecret") == a.extra, "123 client credentials JSON escaped"); }); };
    exchange("exchanged");
    expect("GET", p123 + "/api/v2/file/list?parentFileId=0&limit=100&trashed=false", "{\"code\":0,\"data\":{\"lastFileId\":-1,\"fileList\":[{\"fileId\":\"f1\",\"filename\":\"Movie.2160P.mkv\",\"type\":0,\"size\":" + huge + "},{\"fileId\":\"d1\",\"filename\":\"Z-folder\",\"type\":1},{\"fileId\":\"trash\",\"filename\":\"Gone.mkv\",\"trashed\":1}]}}", [](const HttpReq& r) { auth(r, "exchanged"); require(header(r.headers, "Platform") == "open_platform", "123 Platform header"); });
    const auto r = cloud_list(a); const auto e = file(r); ProxyTarget t; std::string err;
    expect("GET", p123 + "/api/v1/file/download_info?fileId=f1", R"({"code":0,"data":{"downloadUrl":"https://cdn.example/123"}})", [](const HttpReq& req) { auth(req, "exchanged"); });
    require(cloud_resolve(a, e, t, err), "123 resolve GET"); resolved(t, "https://cdn.example/123", false); require(t.headers.empty(), "123 API credentials absent on CDN");
    expect("GET", p123 + "/api/v1/file/download_info?fileId=f1", R"({"code":401,"message":"test-secret+value"})", {}, 401); exchange("renewed");
    expect("GET", p123 + "/api/v1/file/download_info?fileId=f1", R"({"code":0,"data":{"downloadUrl":"https://cdn.example/123-fresh"}})", [](const HttpReq& req) { auth(req, "renewed"); });
    require(t.refresh(t, err) && t.url == "https://cdn.example/123-fresh", "123 expired token exchanged and retried once");
    a.id += "-expired"; a.secret = "old-token";
    expect("GET", p123 + "/api/v2/file/list?parentFileId=0&limit=100&trashed=false", R"({"code":401})"); exchange("fresh");
    expect("GET", p123 + "/api/v2/file/list?parentFileId=0&limit=100&trashed=false", R"({"code":0,"data":{"fileList":[],"lastFileId":-1}})", [](const HttpReq& req) { auth(req, "fresh"); });
    require(cloud_list(a).ok(), "123 supplied expired token supports configured app exchange");
    a.id += "-timestamp"; a.secret.clear(); exchange("short", "2000-01-01T00:00:00Z");
    expect("GET", p123 + "/api/v2/file/list?parentFileId=0&limit=100&trashed=false", R"({"code":0,"data":{"fileList":[],"lastFileId":-1}})"); require(cloud_list(a).ok(), "123 expiry recorded");
    exchange("long"); expect("GET", p123 + "/api/v1/file/download_info?fileId=f1", R"({"code":0,"data":{"downloadUrl":"https://cdn.example/expiry"}})", [](const HttpReq& req) { auth(req, "long"); });
    require(cloud_resolve(a, e, t, err), "123 known expired cached token refreshed before API call");
}
void pikpak() {
    auto a = account(DriveKind::PikPak); a.extra = "device-123";
    auto inspect = [](const HttpReq& r) { auth(r); require(header(r.headers, "X-Device-ID") == "device-123", "PikPak device ID"); };
    expect("GET", "https://api-drive.mypikpak.net/drive/v1/files?parent_id=&limit=100&thumbnail_size=SIZE_LARGE&with_audit=true", "{\"files\":[{\"id\":\"f1\",\"name\":\"Movie.2160P.mkv\",\"kind\":\"drive#file\",\"size\":\"" + huge + "\"},{\"id\":\"d1\",\"name\":\"Z-folder\",\"kind\":\"drive#folder\"}]}", inspect);
    const auto r = cloud_list(a); const auto e = file(r); ProxyTarget t; std::string err;
    const std::string detail = "https://api-drive.mypikpak.net/drive/v1/files/f1?_magic=2021&usage=CACHE&thumbnail_size=SIZE_LARGE";
    expect("GET", detail, R"({"medias":[{"is_visible":true,"need_more_quota":true,"video":{"width":7680,"height":4320},"link":{"url":"https://cdn.example/locked"}},{"is_visible":false,"video":{"width":7680,"height":4320},"link":{"url":"https://cdn.example/hidden"}},{"is_visible":true,"video":{"width":1920,"height":1080},"link":{"url":"https://cdn.example/1080"}},{"is_visible":true,"need_more_quota":false,"video":{"width":3840,"height":2160},"link":{"url":"https://cdn.example/4k"}}],"web_content_link":"https://cdn.example/original"})", inspect);
    require(cloud_resolve(a, e, t, err), "PikPak preferred playable media"); resolved(t, "https://cdn.example/4k", false); require(t.headers.empty(), "PikPak bearer absent on CDN");
    expect("GET", detail, R"({"web_content_link":"https://cdn.example/original"})", inspect);
    require(t.refresh(t, err) && t.url == "https://cdn.example/original", "PikPak refresh falls back to original");
    a.id += "-custom"; a.url = "https://custom.pik.example/";
    expect("GET", "https://custom.pik.example/drive/v1/files?parent_id=&limit=100&thumbnail_size=SIZE_LARGE&with_audit=true", R"({"files":[]})", inspect);
    require(cloud_list(a).ok(), "explicit PikPak API override");
}
void onedrive() {
    auto a = account(DriveKind::OneDrive);
    expect("GET", gbase + "/me/drive/root/children?$top=200", graph_listing, [](const HttpReq& req) { auth(req); require(header(req.headers, "Accept") == "application/json", "Graph Accept JSON"); });
    const auto r = cloud_list(a); const auto e = file(r); require(e.mime == "video/mp4", "Graph MIME"); ProxyTarget t; std::string err;
    const auto detail = gbase + "/me/drive/items/f1?$select=@microsoft.graph.downloadUrl,name,size";
    expect("GET", detail, R"({"@microsoft.graph.downloadUrl":"https://cdn.example/graph"})", [](const HttpReq& req) { auth(req); });
    require(cloud_resolve(a, e, t, err), "Graph download metadata"); resolved(t, "https://cdn.example/graph", false); require(t.headers.empty(), "Graph bearer absent on CDN");
    expect("GET", detail, R"({"@microsoft.graph.downloadUrl":"https://cdn.example/graph-fresh"})"); require(t.refresh(t, err) && t.url == "https://cdn.example/graph-fresh", "Graph refresh");
    const auto next = gbase + "/me/drive/items/folder/children?$skiptoken=a%2Bb";
    expect("GET", gbase + "/me/drive/items/folder/children?$top=200", "{\"value\":[{\"id\":\"a\",\"name\":\"a.mkv\"}],\"@odata.nextLink\":\"" + next + "\"}");
    expect("GET", next, R"({"value":[{"id":"b","name":"b.mkv"},{"id":"shortcut","remoteItem":{}}]})");
    const auto paged = cloud_list(a, "folder"); require(paged.ok() && paged.entries.size() == 2, "Graph nextLink followed verbatim, shortcuts excluded");
    expect("GET", gbase + "/me/drive/items/bad/children?$top=200", R"({"value":[],"@odata.nextLink":"https://evil.example/steal"})");
    require(!cloud_list(a, "bad").ok(), "Graph unsafe paging never sends token");
}
void errors_and_security() {
    const char* const envelopes[] = {"<bad", R"({"code":"AccessTokenExpired","message":"test-secret+value"})",
        R"({"status":200,"code":32003,"message":"test-secret+value"})", R"({"status":403,"code":0,"message":"test-secret+value"})",
        R"({"state":false,"error":"test-secret+value"})", R"({"res_code":509,"res_message":"test-secret+value"})",
        R"({"errno":111,"errmsg":"test-secret+value"})", R"({"code":401,"message":"test-secret+value"})",
        R"({"error_code":9,"error_description":"test-secret+value"})", R"({"error":{"code":"accessDenied","message":"test-secret+value"}})"};
    for (int k = 0; k < 10; ++k) {
        auto a = account(static_cast<DriveKind>(k), "-error"); a.url = k == 0 ? "https://dav.example/dav/" : ""; a.user = k == 1 ? "drive" : "";
        expect(k == 0 ? "PROPFIND" : k == 1 ? "POST" : "GET", "*", "token=" + a.secret, {}, 401);
        const auto result = cloud_list(a, "", true); require(!result.ok() && result.err.find(a.secret) == result.err.npos && result.err.find("401") != result.err.npos, "all providers sanitize HTTP auth errors");
        expect(k == 0 ? "PROPFIND" : k == 1 ? "POST" : "GET", "*", envelopes[k]);
        int count = -1; std::string err; require(!cloud_test(a, count, err) && count == 0 && !err.empty() && err.find(a.secret) == err.npos, "cloud_test exact failure and provider envelope redaction");
    }
    for (const auto kind : {DriveKind::Quark, DriveKind::UC, DriveKind::Pan115, DriveKind::Cloud189, DriveKind::Baidu, DriveKind::Pan123, DriveKind::PikPak, DriveKind::OneDrive}) {
        auto a = account(kind, "-unsafe"); auto e = entry(kind == DriveKind::Baidu ? "123" : "f1"); e.pick_code = "p";
        std::string body;
        switch (kind) {
        case DriveKind::Quark: case DriveKind::UC: body = R"({"data":[{"download_url":"file:///etc/passwd"}]})"; break;
        case DriveKind::Pan115: body = R"({"state":true,"data":{"f1":{"url":{"url":"file:///etc/passwd"}}}})"; break;
        case DriveKind::Cloud189: body = R"json({"downloadUrl":"javascript:alert(1)"})json"; break;
        case DriveKind::Baidu: body = R"({"errno":0,"list":[{"dlink":"file:///etc/passwd"}]})"; break;
        case DriveKind::Pan123: body = R"({"code":0,"data":{"downloadUrl":"file:///etc/passwd"}})"; break;
        case DriveKind::PikPak: body = R"({"web_content_link":"file:///etc/passwd"})"; break;
        default: body = R"({"@microsoft.graph.downloadUrl":"file:///etc/passwd"})"; break;
        }
        expect(kind == DriveKind::Quark || kind == DriveKind::UC || kind == DriveKind::Pan115 ? "POST" : "GET", "*", body);
        ProxyTarget t; std::string err; require(!cloud_resolve(a, e, t, err) && t.url.empty(), "unsafe resolved URL rejected");
    }
    auto a = account(DriveKind::Alipan, "-unsafe"); a.user = "drive";
    expect("POST", ali_base + "/adrive/v1.0/openFile/getDownloadUrl", R"({"url":"data:private"})");
    ProxyTarget t; std::string err; require(!cloud_resolve(a, entry(), t, err), "Ali unsafe URL rejected");
    auto dir = entry(); dir.is_dir = true; require(!cloud_resolve(a, dir, t, err), "folder cannot resolve");
}
void pagination_and_cache() {
    auto a = account(DriveKind::Pan123, "-paging");
    expect("GET", p123 + "/api/v2/file/list?parentFileId=0&limit=100&trashed=false", R"({"code":0,"data":{"fileList":[{"fileId":1,"filename":"A"}],"lastFileId":1}})");
    expect("GET", p123 + "/api/v2/file/list?parentFileId=0&limit=100&trashed=false&lastFileId=1", R"({"code":0,"data":{"fileList":[{"fileId":2,"filename":"B"}],"lastFileId":-1}})");
    require(cloud_list(a).entries.size() == 2, "123 cursor pagination");
    a = account(DriveKind::PikPak, "-paging");
    expect("GET", "https://api-drive.mypikpak.net/drive/v1/files?parent_id=&limit=100&thumbnail_size=SIZE_LARGE&with_audit=true", R"({"files":[{"id":"a","name":"A"}],"next_page_token":"cursor+1"})");
    expect("GET", "https://api-drive.mypikpak.net/drive/v1/files?parent_id=&limit=100&thumbnail_size=SIZE_LARGE&with_audit=true&page_token=cursor%2B1", R"({"files":[{"id":"b","name":"B"}]})");
    require(cloud_list(a).entries.size() == 2, "PikPak cursor encoding");
    a = account(DriveKind::OneDrive, "-cache"); auto b = account(DriveKind::OneDrive, "-cache-other");
    const auto root = gbase + "/me/drive/root/children?$top=200";
    expect("GET", root, graph_listing); require(cloud_list(a).entries.size() == 2, "initial cache load");
    expect("GET", root, empty_graph); require(cloud_list(b).entries.empty(), "account caches isolated");
    require(cloud_list(a).entries.size() == 2, "cached result reused");
    expect("GET", root, empty_graph); int count = -1; std::string err;
    require(cloud_test(a, count, err) && count == 0 && err.empty(), "cloud_test bypasses cache");
    expect("GET", gbase + "/me/drive/items/nested/children?$top=200", graph_listing); require(cloud_list(a, "nested").entries.size() == 2, "folder caches isolated");
    cloud_clear_cache(a.id); expect("GET", root, graph_listing); require(cloud_list(a).entries.size() == 2, "account cache clear"); require(cloud_list(b).entries.empty(), "clear preserves other account");
    cloud_clear_cache(); expect("GET", root, graph_listing); require(cloud_list(b).entries.size() == 2, "global cache clear");
    a.secret = "changed"; expect("GET", root, empty_graph, [](const HttpReq& r) { auth(r, "changed"); }); require(cloud_list(a).entries.empty(), "credential change invalidates cached directory");
    a = account(DriveKind::OneDrive, "-repeat"); const auto next = gbase + "/repeat";
    const auto repeated = "{\"value\":[{\"id\":\"a\"}],\"@odata.nextLink\":\"" + next + "\"}";
    expect("GET", root, repeated); expect("GET", next, repeated); require(!cloud_list(a).ok(), "repeated pagination bounded");
    a = account(DriveKind::OneDrive, "-concurrent"); expect("GET", root, graph_listing);
    std::exception_ptr errors[2]; CloudListResult results[2];
    auto job = [&](int i) { try { results[i] = cloud_list(a); } catch (...) { errors[i] = std::current_exception(); } };
    std::thread t1(job, 0), t2(job, 1); t1.join(); t2.join();
    require(!errors[0] && !errors[1] && results[0].entries.size() == 2 && results[1].entries.size() == 2, "concurrent identical lists single flight");
}
void numbered_pages_and_pacing() {
    for (const auto kind : {DriveKind::Quark, DriveKind::UC}) {
        const auto a = account(kind, "-paging");
        const std::string base = kind == DriveKind::Quark ? "https://drive.quark.cn/1/clouddrive" : "https://pc-api.uc.cn/1/clouddrive";
        for (int p = 1; p <= 2; ++p) expect("GET", base + "/file/sort?pr=" + (kind == DriveKind::UC ? "UCBrowser" : "ucpro") + "&fr=pc&pdir_fid=0&_page=" + std::to_string(p) + "&_size=100&_fetch_total=1&_sort=file_type:asc,updated_at:desc", "{\"data\":{\"list\":[{\"fid\":\"" + std::to_string(p) + "\",\"file_name\":\"file.mkv\",\"file\":true}]},\"metadata\":{\"_total\":101}}");
        require(cloud_list(a).entries.size() == 2, "Quark/UC numbered pages");
    }
    auto a = account(DriveKind::Pan115, "-paging");
    for (int p = 0; p < 2; ++p) expect("GET", "https://proapi.115.com/open/ufile/files?cid=0&limit=200&show_dir=1&offset=" + std::to_string(p * 200), "{\"state\":true,\"count\":201,\"data\":[{\"fid\":\"" + std::to_string(p + 1) + "\",\"fn\":\"file.mkv\",\"fc\":1}]}");
    require(cloud_list(a).entries.size() == 2, "115 offset pagination"); const auto last = calls.back(); cloud_clear_cache(a.id);
    expect("GET", "https://proapi.115.com/open/ufile/files?cid=0&limit=200&show_dir=1&offset=0", empty_115);
    require(cloud_list(a).ok() && calls.back() - last >= std::chrono::milliseconds(1000), "115 clearing cache preserves pacing");
    a = account(DriveKind::Baidu, "-paging"); std::string page = "{\"errno\":0,\"list\":[";
    for (int i = 0; i < 200; ++i) page += std::string(i ? "," : "") + "{\"fs_id\":" + std::to_string(i + 1) + ",\"server_filename\":\"file.mkv\"}";
    page += "]}";
    const auto url = "https://pan.baidu.com/rest/2.0/xpan/file?method=list&dir=%2F&order=time&desc=1&limit=200&access_token=" + url_encode(a.secret) + "&start=";
    expect("GET", url + "0", page); expect("GET", url + "200", R"({"errno":0,"list":[]})");
    require(cloud_list(a).entries.size() == 200, "Baidu full page continues with start offset");
#ifdef _WIN32
    _putenv_s("JY_CLOUD_MIN_INTERVAL_MS", "200");
#else
    setenv("JY_CLOUD_MIN_INTERVAL_MS", "200", 1);
#endif
    a = account(DriveKind::OneDrive, "-paced"); const auto root = gbase + "/me/drive/root/children?$top=200";
    expect("GET", root, empty_graph); require(cloud_list(a, "", true).ok(), "configurable pacing first request"); const auto first = calls.back();
    expect("GET", root, empty_graph); require(cloud_list(a, "", true).ok() && calls.back() - first >= std::chrono::milliseconds(200), "configured per-account pacing");
#ifdef _WIN32
    _putenv_s("JY_CLOUD_MIN_INTERVAL_MS", "0");
#else
    setenv("JY_CLOUD_MIN_INTERVAL_MS", "0", 1);
#endif
}
void subtitle_download() {
    auto a = account(DriveKind::WebDav, "-sub"); a.url = "https://dav.example/dav/"; a.user = "alice"; a.secret = "secret";
    auto sub = entry("/dav/Movie.ass", "Movie.ass"); sub.etag = "first";
    expect("GET", "https://dav.example/dav/Movie.ass", "", [](const HttpReq& req) { require(header(req.headers, "Authorization") == "Basic YWxpY2U6c2VjcmV0" && req.max_bytes == 4u * 1024u * 1024u, "subtitle auth and 4MiB cap"); }, 302);
    pending.back().response.location = "https://cdn.example/Movie.ass";
    const std::string bytes("[Script Info]\nTitle: test\0end", 28);
    expect("GET", "https://cdn.example/Movie.ass", bytes, [](const HttpReq& req) { require(header(req.headers, "Authorization").empty() && header(req.headers, "Cookie").empty(), "DAV redirect strips credentials"); });
    const auto path = cloud_fetch_subtitle_file(a, sub); require(!path.empty() && std::filesystem::u8path(path).extension().u8string() == ".ass", "subtitle cache path");
    std::ifstream input(std::filesystem::u8path(path), std::ios::binary); const std::string saved((std::istreambuf_iterator<char>(input)), {}); require(saved == bytes, "subtitle saved byte exact");
    expect("GET", "https://dav.example/dav/Movie.ass", std::string(4u * 1024u * 1024u + 1, 'x')); require(cloud_fetch_subtitle_file(a, sub).empty(), "oversized subtitles rejected even if transport misbehaves");
    expect("GET", "https://dav.example/dav/Movie.ass", "", {}, 302); pending.back().response.location = "http://cdn.example/unsafe";
    require(cloud_fetch_subtitle_file(a, sub).empty(), "subtitle HTTPS downgrade rejected");
    a = account(DriveKind::Quark, "-sub"); a.secret = "cookie=present";
    expect("POST", "https://drive.quark.cn/1/clouddrive/file/download?pr=ucpro&fr=pc", R"({"data":[{"download_url":"https://cdn.example/quark.ass"}]})");
    expect("GET", "https://cdn.example/quark.ass", "", {}, 302); pending.back().response.location = "https://cdn2.example/quark.ass";
    expect("GET", "https://cdn2.example/quark.ass", "subtitle", [&](const HttpReq& req) { require(header(req.headers, "Cookie") == a.secret && header(req.headers, "Referer") == "https://pan.quark.cn/", "Quark authorized redirect retains playback profile"); });
    require(!cloud_fetch_subtitle_file(a, entry("s", "Movie.srt")).empty(), "Quark subtitle download");
    require(cloud_fetch_subtitle_file(a, entry()).empty(), "video not fetched as subtitle");
}
void real_ttl() {
    auto a = account(DriveKind::OneDrive, "-ttl"), b = account(DriveKind::Pan115, "-ttl");
    const auto root = gbase + "/me/drive/root/children?$top=200";
    const std::string list115 = "https://proapi.115.com/open/ufile/files?cid=0&limit=200&show_dir=1&offset=0";
    expect("GET", root, graph_listing); expect("GET", list115, empty_115);
    require(cloud_list(a).ok() && cloud_list(b).ok(), "TTL listings primed"); const auto began = Clock::now();
    require(cloud_list(a).entries.size() == 2 && cloud_list(b).ok(), "TTL cache hits before deadline");
    std::cout << "TTL waiting for real 60s deadline..." << std::endl;
    std::this_thread::sleep_until(began + std::chrono::seconds(59));
    std::this_thread::sleep_until(began + std::chrono::seconds(61));
    expect("GET", root, empty_graph); require(cloud_list(a).entries.empty(), "60s directory cache expires");
    require(cloud_list(b).ok(), "115 cache remains valid beyond 60s"); drained();
    std::cout << "TTL waiting for real 90s 115 deadline..." << std::endl;
    std::this_thread::sleep_until(began + std::chrono::seconds(91));
    expect("GET", list115, empty_115); require(cloud_list(b).ok(), "115 90s cache expires");
}
} // namespace test

int main(int argc, char** argv) {
    using namespace test;
#ifdef _WIN32
    _putenv_s("JY_CLOUD_MIN_INTERVAL_MS", "0");
#else
    setenv("JY_CLOUD_MIN_INTERVAL_MS", "0", 1);
#endif
    const auto tmp = std::filesystem::temp_directory_path() / ("juying-cloud-test-" + std::to_string(Clock::now().time_since_epoch().count()));
    cache_dir = tmp.u8string();
    run("metadata, quality, size and sibling subtitles", metadata_and_utilities);
    run("namespace-aware bounded WebDAV XML", xml_cases); run("WebDAV transport, auth and resolve", webdav);
    run("Alipan discovery, pagination, direct and preview", alipan); run("shared Quark and UC adapters", quark_uc);
    run("115 OpenAPI, Cookie and real pacing", pan115); run("Cloud189 web cookie dialect", cloud189);
    run("Baidu exact IDs, dlink and mandatory UA", baidu); run("123 token exchange, expiry and refresh", pan123);
    run("PikPak media filtering and original fallback", pikpak); run("OneDrive Graph and credential isolation", onedrive);
    run("all provider errors and resolved URL security", errors_and_security); run("pagination, cache isolation and concurrency", pagination_and_cache);
    run("numbered pagination and configurable pacing", numbered_pages_and_pacing);
    run("subtitle bytes, cap and redirect headers", subtitle_download);
    if (argc > 1 && std::string(argv[1]) == "--ttl") run("real 60s/90s cache TTL", real_ttl);
    // This test-owned directory is created uniquely under the OS temporary root.
    std::error_code ec;
    if (std::filesystem::weakly_canonical(tmp, ec).parent_path() == std::filesystem::canonical(std::filesystem::temp_directory_path(), ec)) std::filesystem::remove_all(tmp, ec);
    std::cout << (suites - failed) << '/' << suites << " suites passed; " << checks << " assertions; " << failed << " failures\n";
    return failed ? 1 : 0;
}
