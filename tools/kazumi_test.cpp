// Offline GCC build (keep compiler runtime DLLs on PATH on Windows):
// g++ -std=c++17 -O2 -ffunction-sections -fdata-sections -Dhttp_request=unused_http_request -c src/net_common.cpp -o /tmp/kz-common.o
// g++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -ffunction-sections -fdata-sections -Isrc tools/kazumi_test.cpp src/kazumi.cpp src/stream.cpp /tmp/kz-common.o -Wl,--gc-sections -o /tmp/kazumi-test
// Live: build with -DKAZUMI_TEST_LIVE and the production net_*.cpp, then --live.
// Direct MP4s bypass probing by contract; --live verifies discovery, not media bytes.
// No fixture or live result constitutes an ad-cleanliness / resolution certification.
#include "kazumi.h"
#include "text.h"
#include <functional>
#include <iostream>
#include <map>
#include <stdexcept>

using namespace jy;
namespace {
#ifndef KAZUMI_TEST_LIVE
void check(bool ok, const std::string& msg) { if (!ok) throw std::runtime_error(msg); }
std::string quote(const std::string& s) { std::string out = "\""; for (char c : s) { if (c == '\\' || c == '"') out += '\\'; out += c; } return out + '"'; }
KazumiRule rule(const std::string& json) { KazumiRule r; std::string err; check(kazumi_parse_rule(json, r, err), err); return r; }
std::map<std::string, Resp> fixtures;
std::vector<HttpReq> requests;
std::vector<std::string> segments;
void response(const std::string& url, const std::string& body, const std::string& final = {}) {
    Resp r; r.status = 200; r.body = body; r.final_url = final; fixtures[url] = std::move(r);
}
std::string header(const HttpReq& r, const std::string& key) { for (const auto& h : r.headers) if (lower_ascii(h.first) == lower_ascii(key)) return h.second; return {}; }
std::string player(const std::string& value, const std::string& mode = "0", const std::string& name = "player_aaaa") {
    return "<html><script>var " + name + "={\"url\":" + quote(value) + ",\"encrypt\":" + mode + "};</script></html>";
}
const char* html_config = R"JSON({"name":"fixture","api":"9","baseURL":"https://anime.test/","userAgent":"Kazumi fixture",
    "searchURL":"https://anime.test/search?wd=@keyword","searchList":"//section[contains(@class,'results')]/div[starts-with(@id,'card')][not(@hidden)]",
    "searchName":".//h3[1]/text()","searchResult":".//a[1]/@href","chapterRoads":"//ul[@class='episodes']","chapterResult":".//li/a"})JSON";
const char* nested_config = R"JSON({"name":"nested","baseURL":"https://anime.test/","useWebview":true,
    "searchApiConfig":{"request":{"method":"POST","url":"https://api.test/search/@keyword","query":{"q":"@keyword"},"headers":{"X-Query":"@keyword"},
        "bodyType":"json","body":{"keyword":"@keyword","page":1,"active":true,"extra":["@keyword",null]}},"listPath":"$.data[*].rows[*]","namePath":"$.title","sourcePath":"$.id"},
    "chapterApiConfig":{"request":{"method":"GET","url":"https://api.test/detail/@id","query":{"id":"@source"}},"format":"nested","roadsPath":"$.payload[0].roads[*]",
        "roadNamePath":"$.name","episodesPath":"$.episodes[*]","episodeNamePath":"$.title","episodeUrlPath":"$.id",
        "episodePage":{"url":"https://anime.test/anime/@source/play/@episodeUrl","query":{"id":"@id"}}}})JSON";
std::string second_divs(std::string s, int count) { while (count--) s = "<div></div><div>" + s + "</div>"; return "<html><head><meta charset=utf-8><link href='/x'></head><body>" + s + "</body></html>"; }
struct Suite {
    int passed = 0, failed = 0;
    void test(const std::string& name, const std::function<void()>& fn) {
        fixtures.clear(); requests.clear(); segments.clear();
        try { fn(); ++passed; std::cout << "PASS " << name << '\n'; }
        catch (const std::exception& e) { ++failed; std::cout << "FAIL " << name << ": " << e.what() << '\n'; }
    }
};
#endif
} // namespace

#ifndef KAZUMI_TEST_LIVE
namespace jy {
Resp http_request(const HttpReq& r) { requests.push_back(r); auto i = fixtures.find(r.url); if (i != fixtures.end()) return i->second; Resp fail; fail.err = "Unmocked URL: " + r.url; return fail; }
Resp http_get_text(const std::string& url, int timeout, const std::string& ref) { HttpReq r; r.url = url; r.timeout_ms = timeout; r.headers = {{"Referer", ref}}; return http_request(r); }
int probe_url(const std::string& url, int, const std::string&) { return ends_with(lower_ascii(url.substr(0, url.find_first_of("?#"))), ".mp4") ? 1 : 2; }
bool url_reachable(const std::string& url, int, const std::string&) { segments.push_back(url); return true; }
std::string data_dir() { throw std::runtime_error("Offline tests must not write playlists"); }
} // namespace jy
#endif

int main(int argc, char** argv) {
#ifdef KAZUMI_TEST_LIVE
    if (argc != 2 || std::string(argv[1]) != "--live") { std::cerr << "Live build requires --live\n"; return 2; }
    int failures = 0;
    for (const auto& r : kazumi_builtin_rules()) {
        const std::string keyword = "葬送的芙莉莲"; auto page = kazumi_search(r, keyword, 9000); Vod detail; Stream stream;
        const Vod* selected = nullptr; for (const auto& v : page.items) if (v.name == keyword) { selected = &v; break; }
        if (page.ok && selected && kazumi_detail(r, selected->id, detail, 9000))
            for (const auto& route : detail.routes) { stream = kazumi_resolve(r, route.eps.front().url, 9000); if (stream.ok()) break; }
        std::cout << "LIVE " << r.name << " search=" << page.items.size() << " routes=" << detail.routes.size() << " stream_kind=" << stream.kind << " url=" << stream.raw_url << " error=" << page.err << '\n';
        if (!stream.ok()) ++failures;
    } return failures ? 1 : 0;
#else
    if (argc != 1) { std::cerr << "Offline build: no arguments. Build -DKAZUMI_TEST_LIVE with native transport to use --live.\n"; return 2; }
    Suite t; const auto builtins = kazumi_builtin_rules();
    t.test("builtin.exact_two_official", [&] {
        check(builtins.size() == 2, "expected two valid rules");
        check(builtins[0].name == "7sefun" && builtins[1].name == "giriGiriLove", "unexpected built-in policy");
        for (const auto& r : builtins) { auto parsed = rule(r.raw_json); JVal j; json_parse(r.raw_json, j);
            check(r.builtin && parsed.key == r.key && !j.find("deprecated"), "invalid built-in metadata"); }
        check(builtins[0].version == "1.3" && builtins[1].version == "2.7", "snapshot version drift");
    });
    const std::string media = "https://cdn.test/video.mp4?token=a+b&part=2";
    for (const auto& name : {"player_aaaa", "player_data", "cms_player"})
        t.test(std::string("player.raw.") + name, [&] { check(extract_player_aaaa_url(player(media, "0", name)) == media, "raw URL changed"); });
    for (const auto& mode : {"1", "\"1\"", "2", "\"2\""}) t.test(std::string("player.encrypt.") + mode, [&] {
        auto encoded = url_encode(media); if (std::string(mode).find('2') != std::string::npos) encoded = base64_encode(encoded);
        check(extract_player_aaaa_url(player(encoded, mode)) == media, "encoded URL changed");
    });
    t.test("player.utf16_surrogates_plus", [&] {
        check(extract_player_aaaa_url(player("https%3A//cdn.test/%u4E2D%u6587/%uD83D%uDE00.mp4?a+b", "1")) == "https://cdn.test/中文/😀.mp4?a+b", "JS unescape mismatch");
        check(extract_player_aaaa_url(player(base64_encode("https%3A//cdn.test/%u4E2D.mp4"), "2")) == "https://cdn.test/中.mp4", "base64 UTF16 mismatch");
        check(extract_player_aaaa_url(player("https%3A//cdn.test/%25u4E2D.mp4", "1")) == "https://cdn.test/%u4E2D.mp4", "double decoding");
    });
    t.test("player.balanced_braces_escapes", [&] {
        check(extract_player_aaaa_url("<SCRIPT>var player_aaaa={\"other\":{\"text\":\"}\\\"{\"},\"url\":\"https:\\/\\/cdn.test/a.mp4\",\"encrypt\":\"0\"};</SCRIPT>") == "https://cdn.test/a.mp4", "brace scanner failed");
    });
    for (const auto& bad : {"javascript:alert(1)", "file:///secret.mp4", "data:video/mp4,AAAA", "garbageCiphertext", "https://cdn.test/x\n.mp4"})
        t.test(std::string("player.unsafe.") + std::to_string(std::string(bad).size()), [&] {
            check(extract_player_aaaa_url(player(bad)).empty(), "unsafe raw accepted");
            check(extract_player_aaaa_url(player(url_encode(bad), "1")).empty(), "unsafe encoded accepted");
        });
    t.test("player.malformed_configs", [&] {
        for (const auto& body : {"<script>var player_aaaa={\"url\":\"https://cdn.test/a.mp4\";</script>", "player_aaaa={\"url\":\"https://cdn.test/a.mp4\"}"})
            check(extract_player_aaaa_url(body).empty(), "non-object/script accepted");
        for (const auto& mode : {"true", "[]", "3", "1.5"}) check(extract_player_aaaa_url(player(media, mode)).empty(), "bad encrypt accepted");
        check(extract_player_aaaa_url(player("!!!", "2")).empty(), "bad base64 accepted");
        check(extract_player_aaaa_url(player("https://cdn.test/%uD800.mp4", "1")).empty(), "surrogate accepted");
    });
    t.test("player.ignore_comments_and_strings", [&] {
        check(extract_player_aaaa_url("<!--" + player(media) + "-->").empty(), "HTML comment accepted");
        check(extract_player_aaaa_url("<script>/* var player_aaaa={\"url\":\"https://bad.test/a.mp4\"}; */\n" + std::string("var note='player_aaaa={\"url\":\"https://bad.test/a.mp4\"}';") + "</script>" + player(media)) == media, "JS comment/string selected");
        for (const auto& tag : {"style", "textarea", "title"}) check(extract_player_aaaa_url("<" + std::string(tag) + ">" + player(media) + "</" + tag + ">").empty(), "inert script accepted");
    });
    t.test("player.relative_media", [&] { for (const auto& url : {"/vod/a.mp4", "../a.m3u8", "index.m3u8", "//cdn.test/a.mp4"}) check(extract_player_aaaa_url(player(url)) == url, "relative rejected"); });
    for (const auto& invalid : {"{}", "[]", "{", "null", "{\"name\":\"x\",\"baseURL\":\"file:///x\"}"})
        t.test(std::string("rule.invalid.") + invalid, [&] { KazumiRule r; std::string err; check(!kazumi_parse_rule(invalid, r, err) && !err.empty(), "invalid rule accepted"); });
    t.test("rule.strict_and_scripts", [&] {
        KazumiRule r; std::string err; check(!kazumi_parse_rule(std::string(html_config) + " garbage", r, err), "trailing JSON accepted");
        check(!kazumi_parse_rule(replace_all(html_config, "\"api\":\"9\"", "\"antiCrawlerConfig\":{\"captchaScript\":\"run()\"}"), r, err), "script accepted");
        check(rule(replace_all(html_config, "\"api\":\"9\"", "\"useWebview\":true")).name == "fixture", "WebView hint rejected");
    });
    t.test("rule.reject_unsafe_endpoints", [&] {
        for (const auto& raw : {replace_all(html_config, "https://anime.test/search", "javascript:search"), replace_all(nested_config, "https://api.test/search", "file:///search"), replace_all(nested_config, "https://anime.test/anime", "javascript:play")}) {
            KazumiRule r; std::string err; check(!kazumi_parse_rule(raw, r, err), "unsafe endpoint accepted"); }
    });
    t.test("rule.reject_unsupported_selectors", [&] {
        for (const auto& selector : {"//div[evil()]", "//div[1]garbage", "//div[", "//div|//a"}) { KazumiRule r; std::string err;
            check(!kazumi_parse_rule(replace_all(html_config, ".//h3[1]/text()", selector), r, err), "unsupported XPath accepted"); }
        for (const auto& selector : {"$..rows", "$[?(@.x)]", "$[-1]", "$[999999999999999999999999]"}) { KazumiRule r; std::string err;
            check(!kazumi_parse_rule(replace_all(nested_config, "$.data[*].rows[*]", selector), r, err), "unsupported JSONPath accepted"); }
    });
    t.test("rule.require_request_urls", [&] {
        for (const auto& raw : {replace_all(html_config, "https://anime.test/search?wd=@keyword", ""), replace_all(nested_config, "https://api.test/search/@keyword", "")}) {
            KazumiRule r; std::string err; check(!kazumi_parse_rule(raw, r, err), "missing endpoint accepted as baseURL"); }
    });
    t.test("rule.reject_bad_header_and_version", [&] {
        for (const auto& raw : {replace_all(html_config, "\"api\":\"9\"", "\"api\":\"2147483648\""),
                replace_all(html_config, "Kazumi fixture", "bad\\r\\nInjected: yes"),
                replace_all(nested_config, "\"X-Query\":\"@keyword\"", "\"X-Query\":{\"bad\":true}")}) {
            KazumiRule r; std::string err; check(!kazumi_parse_rule(raw, r, err), "invalid rule accepted"); }
    });
    t.test("html.official_7sefun_search", [&] {
        const auto& r = builtins.at(0); auto row = [](const std::string& name, const std::string& url) { return "<div><div><a href='" + url + "'><img src=x></a></div><div>" + name + "</div></div>"; };
        response("https://www.7sefun.top/vodsearch/-------------.html?wd=" + url_encode("芙莉莲"), second_divs(row("葬送的芙莉莲", "/vod/1.html") + row("第二季", "../vod/2.html"), 4));
        auto p = kazumi_search(r, "芙莉莲"); check(p.ok && p.items.size() == 2, "official search path failed: " + p.err);
        check(p.items[0].name == "葬送的芙莉莲" && p.items[0].id == "https://www.7sefun.top/vod/1.html" && p.items[0].src == "kz:7sefun", "wrong fields");
    });
    t.test("html.official_7sefun_chapters", [&] {
        auto content = "<div><div>aside</div><div><div><div><a href='/play/1'>第1集</a><a href='/play/2'>第2集</a></div><div><a href='https://cdn.test/1.mp4'>01</a></div></div></div></div>";
        response("https://www.7sefun.top/vod/1.html", second_divs(content, 3)); Vod v;
        check(kazumi_detail(builtins.at(0), "https://www.7sefun.top/vod/1.html", v) && v.routes.size() == 2 && v.routes[0].eps.size() == 2, "official chapter paths failed");
    });
    t.test("html.7sefun_implicit_body_recovery", [&] {
        const auto& r = builtins.at(0);
        const std::string page = "<html><head><title>search</title><meta charset=utf-8><style>.x{}</style><div id=notification><b>notice</b><br></div><script>notice()</script></head><body>"
            "<div class=container><div class=sidebar>sidebar</div><div class=wrapper><div class=header>header</div><div class=main-container><div>title</div><div class=videos>"
            "<div class=video><div>28集</div><a href='/voddetail/32644.html'><img src=x></a><div>葬送的芙莉莲</div><div></div></div></div></div></div></div></body></html>";
        response("https://www.7sefun.top/vodsearch/-------------.html?wd=x", page);
        auto p = kazumi_search(r, "x"); check(p.ok && p.items.size() == 1 && p.items[0].name == "葬送的芙莉莲", "head content changed official div positions");
    });
    t.test("html.predicates_positions_void_tags", [&] {
        auto r = rule(html_config); response("https://anime.test/search?wd=a%2Bb", "<meta><link><section class='wide results'><div id='card1'><h3>A &amp; B</h3><h3>wrong</h3><a href='/detail/1'><img><br>first</a><a href='/wrong'>wrong</a></div><div id='card2' hidden><h3>hidden</h3><a href='/hidden'></a></div></section>");
        auto p = kazumi_search(r, "a+b", 4321); check(p.ok && p.items.size() == 1 && p.items[0].name == "A & B" && p.items[0].id == "https://anime.test/detail/1", "selector context failed");
        check(header(requests.at(0), "User-Agent") == "Kazumi fixture" && header(requests[0], "Referer") == r.base_url && requests[0].timeout_ms == 4321, "request metadata lost");
    });
    t.test("html.last_string_context_and_redirect", [&] {
        auto r = rule(replace_all(replace_all(html_config, ".//h3[1]/text()", "string(.)"), ".//a[1]/@href", ".//a[last()]/@href"));
        response("https://anime.test/search?wd=x", "<section class=results><div id=card1><a href='wrong'>A</a><a href='../ok'>B</a></div></section>", "https://redirect.test/path/page");
        auto p = kazumi_search(r, "x"); check(p.ok && p.items.size() == 1 && p.items[0].name == "AB" && p.items[0].id == "https://redirect.test/ok", "last()/string(.)/redirect failed");
    });
    t.test("html.attribute_leaf_skips_missing", [&] {
        auto r = rule(replace_all(html_config, ".//a[1]/@href", ".//a/@href"));
        response("https://anime.test/search?wd=x", "<section class=results><div id=card1><h3>name</h3><a>missing</a><a href='/good'>good</a></div></section>");
        auto p = kazumi_search(r, "x"); check(p.ok && p.items.size() == 1 && p.items[0].id == "https://anime.test/good", "attribute nodeset selected missing attribute");
    });
    t.test("html.absolute_child_and_self_selectors", [&] {
        auto raw = replace_all(html_config, "//section[contains(@class,'results')]/div[starts-with(@id,'card')][not(@hidden)]", "/html/body/section/a");
        raw = replace_all(replace_all(raw, ".//h3[1]/text()", "string(.)"), ".//a[1]/@href", ".");
        response("https://anime.test/search?wd=x", "<html><body><section><a href='/one'>Title<span> One</span></a></section></body></html>");
        auto p = kazumi_search(rule(raw), "x"); check(p.ok && p.items.size() == 1 && p.items[0].name == "Title One" && p.items[0].id == "https://anime.test/one", "child/self selector failed");
    });
    t.test("html.recovery_scripts_and_dedup", [&] {
        auto r = rule(html_config); response("https://anime.test/detail", "<style><ul class=episodes><li><a href='/fake'>bad</a></li></ul></style><!-- <ul class=episodes> --><ul class=episodes><li><a href='/p1'>一<li><a href='/p2'>二<li><a href='javascript:bad()'>bad</ul><ul class=episodes><li><a href='/p1'>一<li><a href='/p2'>二</ul><ul class=episodes></ul>");
        Vod v; check(kazumi_detail(r, "/detail", v) && v.routes.size() == 1 && v.routes[0].eps.size() == 2, "recovery/dedup failed");
        check(v.routes[0].eps[0].name == "一" && v.routes[0].eps[1].url == "https://anime.test/p2", "unclosed siblings mixed");
    });
    t.test("html.post_and_numeric_entities", [&] {
        auto raw = replace_all(html_config, "\"api\":\"9\"", "\"usePost\":true"); response("https://anime.test/search", "<section class=results><div id=card1><h3>&#x4e2d;&#25991;</h3><a href='/a?x=1&amp;y=2'></a></div></section>");
        auto p = kazumi_search(rule(raw), "中&+文"); check(p.ok && p.items.size() == 1 && p.items[0].name == "中文", "entities failed");
        check(requests.at(0).method == "POST" && requests[0].body == "wd=" + url_encode("中&+文") && p.items[0].id == "https://anime.test/a?x=1&y=2", "form POST/attribute failed");
    });
    t.test("html.limits", [&] {
        auto r = rule(html_config); std::string deep, many; for (int i = 0; i < 65; ++i) deep += "<div>"; for (int i = 0; i < 20000; ++i) many += "<br>";
        for (const auto& body : {deep, many, std::string(2 * 1024 * 1024 + 1, 'x')}) { response("https://anime.test/search?wd=x", body); auto p = kazumi_search(r, "x"); check(!p.ok && !p.err.empty(), "unbounded HTML accepted"); }
    });
    t.test("api.giri_search_delimited_detail", [&] {
        const auto& r = builtins.at(1); response("https://m3u8.girigirilove.com/api.php/Vod/get_list?vod_name=" + url_encode("芙莉莲") + "&offset=0&limit=24",
            R"({"info":{"rows":[{"vod_name":"葬送的芙莉莲","vod_id":26},{"vod_name":"duplicate","vod_id":26},{"vod_name":"bad","vod_id":"file:///bad"}]}})");
        auto p = kazumi_search(r, "芙莉莲"); check(p.ok && p.items.size() == 1 && p.items[0].id == "26", "opaque source/JSONPath failed");
        response("https://m3u8.girigirilove.com/api.php/Vod/get_detail?vod_id=26", R"({"info":{"vod_play_from":"线路一$$$线路二$$$空","vod_play_url":"第1集$https://cdn.test/a.mp4?token=a+b#第2集$https://cdn.test/b.mp4$$$01$https://cdn.test/c.m3u8#bad$javascript:alert(1)$$$"}})");
        Vod v; check(kazumi_detail(r, "26", v) && v.routes.size() == 2 && v.routes[0].eps.size() == 2 && v.routes[1].eps.size() == 1, "delimited routes failed");
        check(v.routes[0].eps[0].url == "https://pl.girigirilove.com/addons/aplyer/atom.php?key=0&url=" + url_encode("https://cdn.test/a.mp4?token=a+b"), "episodePage encoding failed");
    });
    t.test("api.nested_jsonpost_and_tokens", [&] {
        auto r = rule(nested_config); std::string keyword = "中&+\"文";
        response("https://api.test/search/" + url_encode(keyword) + "?q=" + url_encode(keyword), R"({"data":[{"rows":[{"title":"Anime","id":"a/b"}]},{"rows":[{"title":"Next","id":27}]}]})");
        auto p = kazumi_search(r, keyword); check(p.ok && p.items.size() == 2 && p.items[0].id == "a/b", "wildcard traversal failed");
        JVal body; check(json_parse_strict(requests.at(0).body, body) && body.s("keyword") == keyword && body.i("page") == 1 && body.find("active")->b, "JSON typed substitution failed");
        check(header(requests[0], "X-Query") == keyword && requests[0].method == "POST", "headers lost");
        response("https://api.test/detail/a%2Fb?id=a%2Fb", R"({"payload":[{"roads":[{"name":"高清","episodes":[{"title":"01","id":4},{"title":"02","id":"x/y"}]}]}]})");
        Vod v; check(kazumi_detail(r, "a/b", v) && v.routes[0].eps.size() == 2 && v.routes[0].eps[1].url == "https://anime.test/anime/a%2Fb/play/x%2Fy?id=a%2Fb", "nested/array index/template failed");
    });
    t.test("api.form_post_and_source_template", [&] {
        auto raw = replace_all(replace_all(nested_config, "\"bodyType\":\"json\"", "\"bodyType\":\"form\""), ",\"extra\":[\"@keyword\",null]", "");
        raw = replace_all(raw, "\"sourcePath\":\"$.id\"", "\"sourcePath\":\"$.id\",\"sourceTemplate\":\"https://anime.test/detail/@source\"");
        response("https://api.test/search/a%2Bb?q=a%2Bb", R"({"data":[{"rows":[{"title":"A","id":"1/2"}]}]})");
        auto p = kazumi_search(rule(raw), "a+b"); check(p.ok && p.items[0].id == "https://anime.test/detail/1%2F2", "sourceTemplate failed");
        check(requests.at(0).body == "keyword=a%2Bb&page=1&active=true", "form body changed types/encoding");
    });
    t.test("api.failures_do_not_leave_stale_routes", [&] {
        auto r = rule(nested_config); Vod v; v.routes.push_back({"old", {{"old", media}}});
        check(!kazumi_detail(r, "1", v) && v.routes.empty(), "HTTP failure retained old routes");
        response("https://api.test/search/x?q=x", "{malformed}"); auto p = kazumi_search(r, "x"); check(!p.ok && p.items.empty(), "malformed API accepted");
    });
    t.test("api.jsonpath_match_limit", [&] {
        std::string body = "{\"data\":[{\"rows\":[";
        for (int i = 0; i < 20001; ++i) body += std::string(i ? "," : "") + "{\"title\":\"x\",\"id\":1}";
        response("https://api.test/search/x?q=x", body + "]}]}");
        auto p = kazumi_search(rule(nested_config), "x"); check(!p.ok && p.err == "JSONPath result limit", "JSONPath unbounded");
    });
    t.test("api.root_single_route_and_mixed_modes", [&] {
        auto raw = replace_all(replace_all(nested_config, "$.payload[0].roads[*]", "$"), "\"episodeUrlPath\":\"$.id\"", "\"episodeUrlPath\":\"$.url\"");
        response("https://api.test/detail/1?id=1", R"({"name":"single","episodes":[{"title":"01","url":"2"}]})");
        Vod v; check(kazumi_detail(rule(raw), "1", v) && v.routes.size() == 1 && v.routes[0].eps.size() == 1, "root JSONPath failed");
        const std::string mixed = R"({"name":"mixed","baseURL":"https://anime.test/","searchApiConfig":{"request":{"url":"https://api.test/search"},"listPath":"$[*]","namePath":"$.name","sourcePath":"$.id","sourceTemplate":"https://anime.test/vod/@source"},"chapterRoads":"//ul","chapterResult":"//a"})";
        response("https://api.test/search", R"JSON([{"name":"Good","id":1},{"name":"Bad","id":"javascript:alert(1)"}])JSON");
        auto r = rule(mixed); auto p = kazumi_search(r, "x"); check(p.ok && p.items.size() == 1 && p.items[0].id == "https://anime.test/vod/1", "mixed API/XPath search failed");
        response("https://anime.test/vod/1", "<ul><a href='/play/1'>01</a></ul>"); check(kazumi_detail(r, p.items[0].id, v) && v.routes[0].eps.size() == 1, "mixed API/XPath detail failed");
    });
    t.test("resolve.giri_configured_wrapper", [&] {
        const auto& r = builtins.at(1); const auto url = "https://pl.girigirilove.com/addons/aplyer/atom.php?key=0&url=" + url_encode(media);
        auto s = kazumi_resolve(r, url); check(s.ok() && s.raw_url == media && requests.empty(), "configured wrapper obscured raw MP4");
        s = kazumi_resolve(r, replace_all(url, "pl.girigirilove.com", "other.test")); check(!s.ok(), "unconfigured wrapper was unwrapped");
        s = kazumi_resolve(r, url + "&url=" + url_encode(media)); check(!s.ok(), "ambiguous duplicate wrapper was unwrapped");
    });
    t.test("resolve.direct_mp4", [&] { auto s = kazumi_resolve(builtins.at(0), media); check(s.ok() && s.raw_url == media && s.referer == builtins[0].base_url && requests.empty(), "direct MP4 unnecessarily fetched"); });
    t.test("resolve.player_html_and_referrer", [&] { auto r = rule(html_config); response("https://anime.test/play", player(base64_encode(url_encode(media)), "2"));
        auto s = kazumi_resolve(r, "https://anime.test/play"); check(s.ok() && s.url == media && s.referer == r.base_url && header(requests.at(0), "User-Agent") == "Kazumi fixture", "player resolve failed"); });
    t.test("resolve.hls_uses_stream_filter_path", [&] {
        response("https://cdn.test/v.m3u8", "#EXTM3U\n#EXT-X-TARGETDURATION:5\n#EXTINF:5,\nseg.ts\n#EXT-X-ENDLIST\n");
        auto s = kazumi_resolve(builtins.at(0), "https://cdn.test/v.m3u8"); check(s.ok() && segments.size() == 1 && segments[0] == "https://cdn.test/seg.ts", "HLS bypassed resolver");
    });
    t.test("stream.player_priority_over_plain_hls", [&] {
        response("https://anime.test/play", "<script>var distractor='https://cdn.test/wrong.m3u8'</script>" + player(base64_encode(media), "2"));
        auto s = resolve_stream("https://anime.test/play", "https://anime.test/"); check(s.ok() && s.raw_url == media && requests.size() == 1, "generic stream did not prefer player config");
    });
    t.test("stream.decoded_hls_master_and_media", [&] {
        response("https://anime.test/play", player(base64_encode(url_encode("https://cdn.test/master.m3u8")), "2"));
        response("https://cdn.test/master.m3u8", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=100\nsmall.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=200\nbest.m3u8\n");
        response("https://cdn.test/best.m3u8", "#EXTM3U\n#EXTINF:5,\nseg.ts\n#EXT-X-ENDLIST\n");
        auto s = resolve_stream("https://anime.test/play"); check(s.ok() && s.raw_url == "https://cdn.test/best.m3u8" && segments.size() == 1, "decoded HLS skipped variant/segment validation");
    });
    t.test("stream.relative_player_and_iframe_fallback", [&] {
        response("https://anime.test/dir/play", player("../v.mp4")); auto s = resolve_stream("https://anime.test/dir/play"); check(s.ok() && s.raw_url == "https://anime.test/v.mp4", "relative stream failed");
        response("https://anime.test/frame", "<iframe src='/dir/play'></iframe>"); s = resolve_stream("https://anime.test/frame"); check(s.ok() && s.raw_url == "https://anime.test/v.mp4", "iframe fallback regressed");
    });
    std::cout << "KAZUMI " << t.passed << " PASS / " << t.failed << " FAIL / " << t.passed + t.failed << " total\n";
    return t.failed ? 1 : 0;
#endif
}
