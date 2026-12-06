// Deterministic, entirely offline edge/regression tests. Do NOT link net_*.cpp.
// Build (MSYS2 UCRT64; also works with a normal C++17 compiler on other platforms):
//   PATH="/c/msys64/ucrt64/bin:$PATH" g++ -std=c++17 -O2 -I. -Isrc tools/edge_tests.cpp src/api.cpp src/feed.cpp src/douban.cpp src/stream.cpp -o /tmp/jyedgetests.exe
// Keep /c/msys64/ucrt64/bin on PATH when running too (MinGW runtime DLLs).
// Run: jyedgetests [--json] [--filter substring]
// Exit 0 = all pass, 1 = regression failures, 2 = invalid invocation/harness error.
// Baseline defects are deliberately FAIL, never XFAIL or silently accepted.
// JSON's documented BOM/trailing-garbage tolerance is tested as compatibility;
// invalid escapes, invalid Unicode and non-JSON/nonfinite numbers must be rejected.
// strip_html returns display text, not safe HTML: decoded <script> is plain text.
// UTF-8 repair policy is unspecified, so malformed title tests require valid output
// without dictating replacement vs omission, except preserving a valid prefix.
//
// Baseline 2696dd1, GCC 16.2.0 -O2, Windows 11: 139 PASS / 29 FAIL / 168 total.
// Currently failing IDs (each is a real regression assertion, not an XFAIL):
// name_key: yi_yi, yi_dai_zong_shi, chinese_hd_brackets, utf8_invalid_lead,
//           utf8_bad_continuation, utf8_overlong.
// json.reject_: unknown_escape, javascript_hex_escape, unpaired_high_surrogate,
//   unpaired_low_surrogate, wrong_surrogate_pair, raw_control_character,
//   invalid_utf8, nan, inf, negative_infinity, leading_plus, leading_zero,
//   hex_number, missing_integer_part, missing_fraction_part, overflow_exponent,
//   overflow_integer.
// feed.sort: transitivity_500, equivalence_transitivity_500, global_order_500.
// adult.clean.Java; stream.implicit_iv_after_clear_ad; stream.url.query_only.
// All strip_html and version cases pass; trailing JSON garbage is intentionally
// tolerated by the existing API and is not mislabeled as a baseline defect.

#include "api.h"
#include "feed.h"
#include "json.h"
#include "platform.h"
#include "text.h"
#include "version.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace jy {
Resp http_get_text(const std::string&, int, const std::string&) {
    throw std::runtime_error("unexpected HTTP call: edge tests are offline");
}
bool http_get_bytes(const std::string&, std::vector<uint8_t>&, int, const std::string&) {
    throw std::runtime_error("unexpected binary HTTP call: edge tests are offline");
}
int probe_url(const std::string&, int, const std::string&) {
    throw std::runtime_error("unexpected probe: edge tests are offline");
}
bool url_reachable(const std::string&, int, const std::string&) {
    throw std::runtime_error("unexpected reachability call: edge tests are offline");
}
std::string data_dir() { throw std::runtime_error("unexpected data_dir: edge tests never write cache files"); }
std::string url_encode(const std::string&) { throw std::runtime_error("unexpected URL encoding in edge tests"); }
} // namespace jy

namespace test {
std::string escaped(const std::string& text) {
    // Byte-escaped ASCII diagnostics remain valid even for corrupted UTF-8 output.
    std::ostringstream s;
    s << '"';
    for (unsigned char c : text) {
        if (c == '\\' || c == '"') s << '\\' << char(c);
        else if (c >= 32 && c < 127) s << char(c);
        else s << "\\x" << std::hex << std::setw(2) << std::setfill('0') << unsigned(c);
    }
    s << '"';
    return s.str();
}
std::string json_quote(const std::string& text) {
    std::string out = "\"";
    const char* hex = "0123456789abcdef";
    for (unsigned char c : text) {
        if (c == '\\' || c == '"') { out += '\\'; out += char(c); }
        else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += char(c);
    }
    return out + '"';
}
void expect(bool ok, const std::string& detail) {
    if (!ok) throw std::runtime_error(detail);
}
void equal(const std::string& actual, const std::string& expected) {
    expect(actual == expected, "expected " + escaped(expected) + ", got " + escaped(actual));
}
bool utf8(const std::string& s) {
    // Independent scalar-value validator; deliberately not jy::valid_utf8.
    for (size_t i = 0; i < s.size();) {
        unsigned c = static_cast<unsigned char>(s[i++]);
        if (c < 128) continue;
        unsigned cp = 0, minimum = 0;
        size_t n = 0;
        if (c >= 0xc2 && c <= 0xdf) { cp = c & 31; n = 1; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { cp = c & 15; n = 2; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { cp = c & 7; n = 3; minimum = 0x10000; }
        else return false;
        if (i + n > s.size()) return false;
        while (n--) {
            c = static_cast<unsigned char>(s[i++]);
            if ((c & 0xc0) != 0x80) return false;
            cp = cp * 64 + (c & 63);
        }
        if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    }
    return true;
}

struct Record { std::string name, detail; bool pass; };
struct Suite {
    bool json = false;
    std::string filter;
    std::vector<Record> records;
    void run(const std::string& name, const std::function<void()>& fn) {
        if (!filter.empty() && name.find(filter) == std::string::npos) return;
        Record r{name, {}, true};
        try { fn(); }
        catch (const std::exception& e) { r.pass = false; r.detail = e.what(); }
        catch (...) { r.pass = false; r.detail = "non-standard exception"; }
        if (!json) std::cout << (r.pass ? "PASS\t" : "FAIL\t") << r.name << (r.detail.empty() ? "" : "\t" + r.detail) << '\n';
        records.push_back(std::move(r));
    }
    int finish() const {
        if (records.empty()) throw std::runtime_error("filter matched no tests");
        const size_t pass = std::count_if(records.begin(), records.end(), [](const Record& r) { return r.pass; });
        if (json) {
            std::cout << "{\"suite\":\"juying_offline_edges_v1\",\"seed\":1592594996,\"passed\":" << pass
                      << ",\"failed\":" << records.size() - pass << ",\"total\":" << records.size() << ",\"tests\":[";
            for (size_t i = 0; i < records.size(); ++i) {
                const auto& r = records[i];
                std::cout << (i ? "," : "") << "{\"name\":" << json_quote(r.name) << ",\"pass\":" << (r.pass ? "true" : "false") << ",\"detail\":" << json_quote(r.detail) << '}';
            }
            std::cout << "]}\n";
        } else std::cout << "SUMMARY\tpassed=" << pass << "\tfailed=" << records.size() - pass << "\ttotal=" << records.size() << "\tseed=0x5eed1234\n";
        return pass == records.size() ? 0 : 1;
    }
};

void text_tests(Suite& t) {
    const std::pair<const char*, const char*> names[] = {
        {"一", "一"}, {"一一", "一一"}, {"一代宗师", "一代宗师"}, {"的", "的"},
        {"我的世界", "我的世界"}, {"大", "大"}, {"大明王朝", "大明王朝"},
        {"三体【HD】", "三体"}, {"三体(2024)", "三体"}, {"三体[国语]", "三体"},
        {"三体2023", "三体"}, {"大地(2024)[国语]", "大地"},
        {"The Last-of:Us (2024)", "thelastofus"}, {"", ""}};
    const char* ids[] = {"yi", "yi_yi", "yi_dai_zong_shi", "de", "wo_de_shi_jie", "da", "da_ming_wang_chao",
                         "chinese_hd_brackets", "year_parentheses", "language_brackets", "year_suffix", "two_annotations", "english_mixed_case", "empty"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        t.run(std::string("name_key.") + ids[i], [&, i] { equal(jy::name_key(names[i].first), names[i].second); });
    const std::pair<const char*, std::string> malformed[] = {
        {"stray_continuation", std::string("Alpha") + char(0x80) + "Beta"},
        {"invalid_lead", std::string("大地") + char(0xff)},
        {"bad_continuation", std::string("Film") + "\xe4\x41\x81"},
        {"overlong", std::string("Film") + "\xc0\xaf"},
        {"surrogate_utf8", std::string("Film") + "\xed\xa0\x80"},
        {"truncated_two_bytes", std::string("三体") + "\xe4\xb8"},
        {"truncated_four_bytes", std::string("三体") + "\xf0\x9f\x98"},
    };
    for (const auto& m : malformed) t.run(std::string("name_key.utf8_") + m.first, [&] {
        const auto out = jy::name_key(m.second);
        expect(utf8(out), "malformed input produced invalid UTF-8: " + escaped(out));
    });
    t.run("name_key.truncated_preserves_prefix", [&] { equal(jy::name_key(std::string("三体") + "\xe4\xb8"), "三体"); });
    t.run("normalize_name.ascii", [&] { equal(jy::normalize_name("The Film: 2024!"), "thefilm2024"); });
    t.run("normalize_name.han", [&] { equal(jy::normalize_name("一的大神"), "一的大神"); });
    const std::pair<const char*, const char*> html[] = {
        {"&amp;lt;script&amp;gt;", "<script>"}, // Text display, not an HTML-sanitizer contract.
        {"prefix <tag", "prefix"},
        {"<p>A<b>B</b><i>C</i></p>", "A B C"},
        {"&amp;amp; &bogus; &lt", "&amp; &bogus; &lt"},
        {"&amp;lt;&amp;gt;", "<>"},
        {" \n<p> A\t B </p>\r\n<br/> C  ", "A B C"},
        {"&nbsp;&quot;A&amp;B&quot;&#39;&apos;", "\"A&B\"''"},
        {"<div><broken <b>text</b></div>", "text"},
        {"a &amp without-semicolon", "a &amp without-semicolon"},
        {"", ""}, {"没有标签的简介", "没有标签的简介"},
    };
    const char* html_ids[] = {"double_encoded_tag_is_text", "unclosed_tag", "nested_tags", "nested_broken_entities", "nested_angle_entities", "collapse_whitespace", "common_entities", "broken_nested_tag", "missing_semicolon", "empty", "plain_han"};
    for (size_t i = 0; i < sizeof(html) / sizeof(html[0]); ++i)
        t.run(std::string("strip_html.") + html_ids[i], [&, i] { equal(jy::strip_html(html[i].first), html[i].second); });
}

void json_tests(Suite& t) {
    t.run("json.utf8_bom", [] {
        jy::JVal v; expect(jy::json_parse("\xef\xbb\xbf{\"title\":\"三体\"}", v), "BOM rejected"); equal(v.s("title"), "三体");
    });
    t.run("json.surrogate_pair", [] {
        jy::JVal v; expect(jy::json_parse(R"({"s":"\uD83D\uDE00"})", v), "pair rejected"); equal(v.s("s"), "\xf0\x9f\x98\x80");
    });
    t.run("json.valid_escapes", [] {
        jy::JVal v; expect(jy::json_parse(R"({"s":"\"\\\/\b\f\n\r\t\u4e00"})", v), "valid escapes rejected"); equal(v.s("s"), "\"\\/\b\f\n\r\t一");
    });
    const std::pair<const char*, std::string> invalid[] = {
        {"unknown_escape", R"({"s":"\q"})"}, {"javascript_hex_escape", R"({"s":"\x41"})"},
        {"bad_unicode_hex", R"({"s":"\uZZZZ"})"}, {"truncated_unicode", R"({"s":"\u12"})"},
        {"unpaired_high_surrogate", R"({"s":"\uD83D"})"}, {"unpaired_low_surrogate", R"({"s":"\uDE00"})"},
        {"wrong_surrogate_pair", R"({"s":"\uD83D\u0041"})"},
        {"raw_control_character", std::string("{\"s\":\"a\nb\"}")},
        {"invalid_utf8", std::string("{\"s\":\"") + char(0xff) + "\"}"},
        {"nan", "{\"n\":NaN}"}, {"inf", "{\"n\":Inf}"}, {"negative_infinity", "{\"n\":-Infinity}"},
        {"leading_plus", "{\"n\":+1}"}, {"leading_zero", "{\"n\":01}"},
        {"hex_number", "{\"n\":0x10}"}, {"missing_integer_part", "{\"n\":.5}"},
        {"missing_fraction_part", "{\"n\":1.}"},
        {"overflow_exponent", "{\"n\":1e309}"}, {"overflow_integer", "{\"n\":" + std::string(400, '9') + "}"},
        {"empty", ""}, {"whitespace_only", " \r\n\t"}, {"truncated_object", "{"},
        {"truncated_array", "[1,"}, {"truncated_string", "\"abc"}, {"truncated_escape", "\"abc\\"},
        {"truncated_literal", "tru"}, {"truncated_exponent", "{\"n\":1e}"},
        {"missing_colon", "{\"a\" 1}"}, {"missing_comma", "[1 2]"}, {"trailing_array_comma", "[1,]"},
        {"trailing_object_comma", "{\"a\":1,}"},
    };
    for (const auto& c : invalid) t.run(std::string("json.reject_") + c.first, [&] {
        jy::JVal v; const bool ok = jy::json_parse(c.second, v);
        expect(!ok, "accepted invalid JSON: " + escaped(c.second.substr(0, 80)));
    });
    t.run("json.depth_64", [] {
        jy::JVal v; expect(jy::json_parse(std::string(64, '[') + '0' + std::string(64, ']'), v), "depth 64 rejected");
    });
    t.run("json.reject_depth_65", [] {
        jy::JVal v; expect(!jy::json_parse(std::string(65, '[') + '0' + std::string(65, ']'), v), "depth 65 accepted");
    });
    t.run("json.reject_depth_4096", [] {
        jy::JVal v; expect(!jy::json_parse(std::string(4096, '[') + '0' + std::string(4096, ']'), v), "deep input accepted");
    });
    t.run("json.trailing_garbage_compatibility", [] {
        jy::JVal v; expect(jy::json_parse("{\"n\":2} trailing garbage", v) && v.i("n") == 2, "documented tolerant suffix behavior changed");
    });
    t.run("json.finite_huge_number", [] {
        jy::JVal v; expect(jy::json_parse("{\"n\":1e300}", v) && std::isfinite(v.n("n")) && v.n("n") == 1e300, "finite huge number changed");
    });
    t.run("json.large_integer_double_precision", [] {
        jy::JVal v; expect(jy::json_parse("{\"n\":9007199254740993}", v) && v.n("n") == 9007199254740992.0, "JVal's documented double storage changed");
    });
    t.run("json.null_bool_empty_containers", [] {
        jy::JVal v; expect(jy::json_parse("{\"n\":null,\"t\":true,\"f\":false,\"a\":[],\"o\":{}}", v), "valid root rejected");
        expect(v.find("n") && v.find("n")->t == jy::JVal::T::Null && v.find("t")->b && !v.find("f")->b && v.find("a")->is_arr() && v.find("o")->is_obj(), "wrong JSON values");
    });
}

struct Rng {
    uint32_t state = 0x5eed1234u;
    uint32_t next() { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }
};
struct Ordering {
    std::vector<jy::FeedSite> sites;
    std::vector<uint8_t> less;
    static constexpr size_t n = 500;
    Ordering() : less(n * n, 0) {
        Rng rng;
        for (size_t i = 0; i < n; ++i) {
            jy::FeedSite s;
            s.name = "site-" + std::to_string(i); s.api = "https://s" + std::to_string(i) + ".example.test/api.php/provide/vod";
            s.uptime = rng.next() % 4 ? int(rng.next() % 101) : -1;
            s.rating = double(rng.next() % 21) / 2;
            s.response_ms = rng.next() % 5 ? int(rng.next() % 5001) : 0;
            s.marked_down = rng.next() % 7 == 0;
            sites.push_back(s);
        }
        // Known minimal witnesses are part of the 500-member seeded corpus.
        sites[0].uptime = 100; sites[0].rating = 0;
        sites[1].uptime = -1; sites[1].rating = 5;
        sites[2].uptime = 90; sites[2].rating = 10;
        for (int i = 0; i < 6; ++i) { sites[i].marked_down = false; sites[i].response_ms = 1000; }
        for (int i = 3; i < 6; ++i) { sites[i].uptime = -1; sites[i].rating = 20; }
        sites[4].response_ms = 0; sites[5].response_ms = 2000;
        // Recover preference through the PUBLIC implementation, not a copied
        // comparator. Stable merge({b,a}) puts a first iff a is preferred to b.
        // No diagonal inference: equal hosts are deduplicated by merge_sites.
        for (size_t a = 0; a < n; ++a) for (size_t b = 0; b < n; ++b) if (a != b) {
            const auto out = jy::merge_sites({sites[b], sites[a]}, 2);
            expect(out.size() == 2, "unique-host pair lost an item");
            less[a * n + b] = out.front().api == sites[a].api;
        }
    }
    bool lt(size_t a, size_t b) const { return less[a * n + b] != 0; }
    bool equivalent(size_t a, size_t b) const { return !lt(a, b) && !lt(b, a); }
    std::string describe(size_t a) const {
        const auto& s = sites[a];
        return std::to_string(a) + "(uptime=" + std::to_string(s.uptime) + ",rating=" + std::to_string(s.rating) + ",ms=" + std::to_string(s.response_ms) + ",down=" + std::to_string(s.marked_down) + ")";
    }
};

void feed_tests(Suite& t) {
    t.run("feed.https_and_double_slash_inside_strings", [] {
        std::string err;
        const auto sites = jy::parse_feed(R"({// comment
          "sites":[{"name":"https://name//literal","api":"https://example.test/api.php/provide/vod?token=a//b",},],})", err);
        expect(err.empty() && sites.size() == 1, "feed lost URL-containing strings");
        equal(sites[0].api, "https://example.test/api.php/provide/vod?token=a//b");
        equal(sites[0].name, "https://name//literal");
    });
    t.run("feed.quoted_comment_and_escaped_quote", [] {
        std::string err;
        const auto sites = jy::parse_feed(R"({"sites":[{"name":"a\"/* literal */ // b","api":"https://example.test/api.php",},]})", err);
        expect(err.empty() && sites.size() == 1, "quoted comment broke feed cleanup"); equal(sites[0].name, "a\"/* literal */ // b");
    });
    t.run("feed.unterminated_block_comment", [] {
        std::string err; const auto sites = jy::parse_feed("{/* unterminated", err);
        expect(sites.empty() && !err.empty(), "unterminated comment accepted");
    });
    t.run("feed.comments_and_trailing_commas", [] {
        std::string err; const auto sites = jy::parse_feed(R"(/* preface */ {"sites":[/* row */ {"name":"片源","api":"https://example.test/api.php",},],})", err);
        expect(err.empty() && sites.size() == 1, "TVBox trailing commas/comments rejected");
    });
    t.run("feed.reject_incomplete_after_comment", [] {
        std::string err; const auto sites = jy::parse_feed("{\"sites\":[// no closing array\n", err);
        expect(sites.empty() && !err.empty(), "incomplete feed accepted");
    });
    t.run("feed.merge_duplicates_metadata", [] {
        jy::FeedSite a{"example.test", "https://EXAMPLE.test/api.php", 60, 4, 900, true};
        jy::FeedSite b{"源", "https://example.test/api.php/provide/vod", 99, 8, 150, false};
        int dropped = -1; auto out = jy::merge_sites({a, b}, 10, &dropped);
        expect(out.size() == 1 && dropped == 1, "duplicate host not merged");
        expect(out[0].name == "源" && out[0].uptime == 99 && out[0].rating == 8 && out[0].response_ms == 150 && !out[0].marked_down, "merged metrics incorrect");
    });
    t.run("feed.merge_zero_limit_and_empty", [] {
        expect(jy::merge_sites({}, 100).empty(), "empty merge changed");
        expect(jy::merge_sites({{"s", "https://example.test/api.php"}}, 0).empty(), "zero limit ignored");
    });
    t.run("feed.sort.identical_record_idempotence", [] {
        jy::FeedSite a{"a", "https://a.example.test/api.php", -1, 3, 0, false};
        auto out = jy::merge_sites({a, a, a}, 3);
        expect(out.size() == 1 && out[0].api == a.api && out[0].uptime == a.uptime, "identical records changed");
    });
    const char* fuzz_names[] = {"feed.sort.pair_asymmetry_500", "feed.sort.transitivity_500",
        "feed.sort.equivalence_transitivity_500", "feed.sort.preserves_500_unique_hosts", "feed.sort.global_order_500"};
    if (!t.filter.empty() && std::none_of(std::begin(fuzz_names), std::end(fuzz_names), [&](const char* name) {
        return std::string(name).find(t.filter) != std::string::npos;
    })) return;
    // Construct once, only if the requested filter can select the fuzz family.
    const Ordering order;
    t.run("feed.sort.pair_asymmetry_500", [&] {
        for (size_t a = 0; a < order.n; ++a) for (size_t b = a + 1; b < order.n; ++b)
            expect(!(order.lt(a, b) && order.lt(b, a)), "both directions preferred: " + order.describe(a) + ", " + order.describe(b));
    });
    t.run("feed.sort.transitivity_500", [&] {
        for (size_t a = 0; a < order.n; ++a) for (size_t b = 0; b < order.n; ++b) if (order.lt(a, b))
            for (size_t c = 0; c < order.n; ++c) if (order.lt(b, c) && !order.lt(a, c))
                throw std::runtime_error("a<b and b<c but !(a<c): " + order.describe(a) + "; " + order.describe(b) + "; " + order.describe(c));
    });
    t.run("feed.sort.equivalence_transitivity_500", [&] {
        for (size_t a = 0; a < order.n; ++a) for (size_t b = 0; b < order.n; ++b) if (order.equivalent(a, b))
            for (size_t c = 0; c < order.n; ++c) if (order.equivalent(b, c) && !order.equivalent(a, c))
                throw std::runtime_error("a~b and b~c but !(a~c): " + order.describe(a) + "; " + order.describe(b) + "; " + order.describe(c));
    });
    t.run("feed.sort.preserves_500_unique_hosts", [&] {
        const auto out = jy::merge_sites(order.sites, 500);
        std::set<std::string> hosts;
        for (const auto& s : out) hosts.insert(jy::host_of(s.api));
        expect(out.size() == 500 && hosts.size() == 500, "sort lost or duplicated hosts");
    });
    t.run("feed.sort.global_order_500", [&] {
        const auto out = jy::merge_sites(order.sites, 500);
        expect(out.size() == 500, "missing sites");
        for (size_t i = 0; i < out.size(); ++i) for (size_t j = i + 1; j < out.size(); ++j) {
            const size_t a = std::stoul(out[i].name.substr(5)), b = std::stoul(out[j].name.substr(5));
            expect(!order.lt(b, a), "later item preferred to earlier item: " + order.describe(b) + " before " + order.describe(a));
        }
    });
}

void api_tests(Suite& t) {
    const char* clean[] = {"Avatar", "Marvel", "Brave", "Wave", "Java", "电影解说", "三体", "The Avengers", ""};
    for (const char* s : clean) t.run(std::string("adult.clean.") + s, [s] { expect(!jy::is_adult_text(s), "false positive: " + escaped(s)); });
    const char* adult[] = {"AV女优", "伦理片", "麻豆", "av 女优", "AV", "porn", "HENTAI", "无码AV", "情色"};
    for (const char* s : adult) t.run(std::string("adult.block.") + s, [s] { expect(jy::is_adult_text(s), "false negative: " + escaped(s)); });
    t.run("noise.enabled_all_fields", [] {
        jy::set_hide_commentary(true);
        expect(jy::is_noise_vod("三体电影解说", "剧情", "HD") && jy::is_noise_vod("三体", "预告片", "HD") && jy::is_noise_vod("三体", "剧情", "花絮"), "noise field missed");
        expect(!jy::is_noise_vod("三体", "科幻", "HD国语"), "clean title marked noise");
    });
    t.run("noise.disabled", [] {
        jy::set_hide_commentary(false);
        const bool result = jy::is_noise_vod("电影解说", "预告片", "花絮");
        jy::set_hide_commentary(true);
        expect(!result, "hide-commentary toggle ignored");
    });
}

struct Hls {
    std::string text = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:20\n#EXT-X-MEDIA-SEQUENCE:100\n";
    int serial = 0;
    void tag(const std::string& s) { text += s + '\n'; }
    void segment(const std::string& uri, double duration = 6) { text += "#EXTINF:" + std::to_string(duration) + ",\n" + uri + '\n'; }
    void block(int count, double duration = 6, const std::string& dir = "main/") {
        for (int i = 0; i < count; ++i) segment(dir + "seg" + std::to_string(serial++) + ".ts", duration);
    }
    std::string done() const { return text + "#EXT-X-ENDLIST\n"; }
};
const std::string base = "https://media.example.test/a/b/list.m3u8?old=1";
jy::M3u8FilterResult filter(const Hls& p, const std::string& source = {}) { return jy::filter_m3u8_playlist(p.done(), base, source); }
void preserved(const Hls& p, const char* reason) {
    const auto r = filter(p);
    expect(r.text == p.done() && r.removed_segments == 0 && r.removed_seconds == 0 && r.reason == reason, "expected preserve/" + std::string(reason) + ", got " + r.reason + " removed=" + std::to_string(r.removed_segments));
}
Hls cue_playlist(int before = 50, int ads = 2, int after = 50, double duration = 6) {
    Hls p; p.block(before, duration); p.tag("#EXT-X-CUE-OUT"); p.block(ads, duration); p.tag("#EXT-X-CUE-IN"); p.block(after, duration); return p;
}
size_t count(const std::string& text, const std::string& needle) {
    size_t result = 0;
    for (size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos; pos += needle.size()) ++result;
    return result;
}
void stream_tests(Suite& t) {
    t.run("stream.cue_out_in", [] {
        auto p = cue_playlist(); auto r = filter(p);
        expect(r.removed_segments == 2 && r.removed_seconds == 12 && r.evidence == "cue", "cue removal incorrect: " + r.reason);
        expect(count(r.text, "#EXTINF:") == 100 && count(r.text, "#EXT-X-ENDLIST") == 1 && r.text.find("seg50.ts") == std::string::npos, "wrong retained segments");
        expect(r.text.find("#EXT-X-CUE") == std::string::npos && r.text.find("#EXT-X-DISCONTINUITY") != std::string::npos, "cue tags or discontinuity incorrect");
    });
    t.run("stream.cue_out_cont", [] {
        Hls p; p.block(50); p.tag("#EXT-X-CUE-OUT:12"); p.block(1); p.tag("#EXT-X-CUE-OUT-CONT:6/12"); p.block(1); p.tag("#EXT-X-CUE-IN"); p.block(50);
        expect(filter(p).removed_segments == 2, "cue continuation mishandled");
    });
    t.run("stream.unclosed_cue", [] { Hls p; p.block(100); p.tag("#EXT-X-CUE-OUT:6"); p.block(1); preserved(p, "unclosed-ad-break"); });
    t.run("stream.safety_above_15_percent", [] { preserved(cue_playlist(8, 4, 8, 10), "safety-limit"); });
    t.run("stream.safety_exactly_15_percent", [] { expect(filter(cue_playlist(8, 3, 9, 10)).removed_segments == 3, "15% boundary should be permitted"); });
    t.run("stream.safety_above_90_seconds", [] { preserved(cue_playlist(100, 16, 100), "ad-block-too-long"); });
    t.run("stream.safety_exactly_90_seconds", [] { expect(filter(cue_playlist(100, 15, 100)).removed_segments == 15, "90s boundary should be permitted"); });
    t.run("stream.safety_all_ads", [] { preserved(cue_playlist(0, 10, 0), "safety-limit"); });
    t.run("stream.encrypted_implicit_iv", [] {
        Hls p; p.tag("#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\""); p.block(50); p.tag("#EXT-X-CUE-OUT"); p.block(2); p.tag("#EXT-X-CUE-IN"); p.block(50); preserved(p, "encrypted-implicit-iv");
    });
    t.run("stream.encrypted_explicit_iv", [] {
        Hls p; p.tag("#EXT-X-KEY:METHOD=AES-128,URI=\"../keys/key.bin\",IV=0x00000000000000000000000000000064");
        p.block(50); p.tag("#EXT-X-CUE-OUT"); p.block(2); p.tag("#EXT-X-CUE-IN"); p.block(50);
        const auto r = filter(p); expect(r.removed_segments == 2, "explicit IV incorrectly blocked");
        expect(r.text.find("URI=\"https://media.example.test/a/keys/key.bin\"") != std::string::npos, "key URI not resolved");
    });
    t.run("stream.implicit_iv_after_clear_ad", [] {
        Hls p; p.block(50); p.tag("#EXT-X-CUE-OUT"); p.block(2); p.tag("#EXT-X-CUE-IN");
        p.tag("#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\""); p.block(50);
        const auto r = filter(p);
        // Deleting clear segments also changes later implicit-IV sequence numbers.
        // Permit future correct per-segment explicit-IV rewriting, not broken output.
        if (r.removed_segments == 0) { equal(r.text, p.done()); return; }
        expect(r.removed_segments == 2, "unexpected removal count");
        std::istringstream lines(r.text);
        std::string line, key;
        uint64_t sequence = 0, segment_index = 0;
        int checked = 0;
        while (std::getline(lines, line)) {
            if (line.rfind("#EXT-X-MEDIA-SEQUENCE:", 0) == 0) sequence = std::stoull(line.substr(22));
            else if (line.rfind("#EXT-X-KEY:", 0) == 0) key = line;
            else if (!line.empty() && line[0] != '#') {
                if (key.find("METHOD=AES-128") != std::string::npos) {
                    const auto seg = line.rfind("seg");
                    expect(seg != std::string::npos, "missing segment identity");
                    const uint64_t original_iv = 100 + std::stoull(line.substr(seg + 3));
                    const auto iv = key.find("IV=0x");
                    const uint64_t emitted_iv = iv == std::string::npos ? sequence + segment_index
                                                                       : std::stoull(key.substr(iv + 5), nullptr, 16);
                    expect(emitted_iv == original_iv, "retained encrypted segment needs IV=" + std::to_string(original_iv) + " but gets IV=" + std::to_string(emitted_iv));
                    ++checked;
                }
                ++segment_index;
            }
        }
        expect(checked == 50, "missing encrypted retained segments");
    });
    t.run("stream.method_none", [] {
        Hls p; p.tag("#EXT-X-KEY:METHOD=NONE"); p.block(50); p.tag("#EXT-X-CUE-OUT"); p.block(2); p.tag("#EXT-X-CUE-IN"); p.block(50);
        expect(filter(p).removed_segments == 2, "METHOD=NONE treated as encryption");
    });
    t.run("stream.sample_aes_preserved", [] { Hls p = cue_playlist(); p.text.insert(p.text.find('\n') + 1, "#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"key\"\n"); preserved(p, "encrypted"); });
    t.run("stream.fingerprint_at_both_boundaries", [] {
        Hls p; p.block(50); p.tag("#EXT-X-DISCONTINUITY"); for (double d : {5.0, 5.0, 5.0, 2.567}) p.block(1, d); p.tag("#EXT-X-DISCONTINUITY"); p.block(50);
        const auto r = filter(p, "360zy"); expect(r.removed_segments == 4 && r.evidence == "fingerprint", "fingerprint missed: " + r.reason);
    });
    t.run("stream.fingerprint_without_boundary", [] {
        Hls p; p.block(50); for (double d : {5.0, 5.0, 5.0, 2.567}) p.block(1, d); p.block(50);
        expect(filter(p, "360zy").removed_segments == 0, "unbounded fingerprint removed content");
    });
    t.run("stream.fingerprint_missing_end_boundary", [] {
        Hls p; p.block(50); p.tag("#EXT-X-DISCONTINUITY"); for (double d : {5.0, 5.0, 5.0, 2.567}) p.block(1, d); p.block(50);
        expect(filter(p, "360zy").removed_segments == 0, "open-ended fingerprint removed content");
    });
    t.run("stream.fingerprint_tolerance_inside", [] {
        Hls p; p.block(50); p.tag("#EXT-X-DISCONTINUITY"); for (double d : {5.039, 5.0, 5.0, 2.567}) p.block(1, d); p.tag("#EXT-X-DISCONTINUITY"); p.block(50);
        expect(filter(p, "360zy").removed_segments == 4, "fingerprint tolerance too tight");
    });
    t.run("stream.fingerprint_tolerance_outside", [] {
        Hls p; p.block(50); p.tag("#EXT-X-DISCONTINUITY"); for (double d : {5.05, 5.0, 5.0, 2.567}) p.block(1, d); p.tag("#EXT-X-DISCONTINUITY"); p.block(50);
        expect(filter(p, "360zy").removed_segments == 0, "fingerprint tolerance too loose");
    });
    t.run("stream.foreign_short_block", [] {
        Hls p; p.block(50); p.tag("#EXT-X-DISCONTINUITY"); p.block(2, 6, "other/"); p.tag("#EXT-X-DISCONTINUITY"); p.block(50);
        auto r = filter(p); expect(r.removed_segments == 2 && r.evidence == "foreign", "foreign block missed");
    });
    t.run("stream.foreign_long_block_preserved", [] {
        Hls p; p.block(100); p.tag("#EXT-X-DISCONTINUITY"); p.block(11, 6, "other/"); p.tag("#EXT-X-DISCONTINUITY"); p.block(100);
        preserved(p, "clean-or-unverified");
    });
    t.run("stream.foreign_without_discontinuity", [] { Hls p; p.block(50); p.block(2, 6, "other/"); p.block(50); preserved(p, "clean-or-unverified"); });
    t.run("stream.marker", [] {
        Hls p; p.block(50); p.tag("# ppvod-ad-injected"); p.tag("#EXT-X-DISCONTINUITY"); p.block(2); p.tag("#EXT-X-DISCONTINUITY"); p.block(50);
        const auto r = filter(p); expect(r.removed_segments == 2 && r.evidence == "marker", "injection marker missed");
    });
    t.run("stream.known_ad_path", [] {
        Hls p; p.block(50); p.block(2, 6, "/video/adjump/"); p.block(50);
        const auto r = filter(p); expect(r.removed_segments == 2 && r.evidence == "path", "known ad path missed");
    });
    const std::pair<const char*, const char*> urls[] = {
        {"//other.example.test/path/seg.ts", "https://other.example.test/path/seg.ts"},
        {"/abs/seg.ts", "https://media.example.test/abs/seg.ts"},
        {"rel.ts", "https://media.example.test/a/b/rel.ts"},
        {"rel.ts?token=a%2Fb&x=1", "https://media.example.test/a/b/rel.ts?token=a%2Fb&x=1"},
        {"../rel.ts", "https://media.example.test/a/rel.ts"},
        {"?token=new", "https://media.example.test/a/b/list.m3u8?token=new"},
        {"./rel.ts", "https://media.example.test/a/b/rel.ts"},
    };
    const char* url_ids[] = {"scheme_relative", "absolute_path", "relative_path", "query_on_segment", "parent_path", "query_only", "dot_path"};
    for (size_t i = 0; i < sizeof(urls) / sizeof(urls[0]); ++i) t.run(std::string("stream.url.") + url_ids[i], [&, i] {
        Hls p = cue_playlist(); p.segment(urls[i].first); const auto r = filter(p);
        expect(r.removed_segments == 2, "URL test did not exercise rewrite path");
        // /./ has the same target on HTTP servers; don't report harmless lack
        // of canonical spelling as a playback regression.
        const std::string resolved = jy::replace_all(r.text, "/./", "/");
        expect(resolved.find(std::string("\n") + urls[i].second + '\n') != std::string::npos, "expected resolved URI " + std::string(urls[i].second));
    });
    t.run("stream.clean_preserved_exactly", [] { Hls p; p.block(100); preserved(p, "clean-or-unverified"); });
    t.run("stream.live_preserved", [] {
        Hls p = cue_playlist(); const auto r = jy::filter_m3u8_playlist(p.text, base);
        expect(r.text == p.text && r.reason == "live-or-master", "live playlist changed");
    });
    t.run("stream.master_preserved", [] { Hls p; p.tag("#EXT-X-STREAM-INF:BANDWIDTH=1000000"); p.tag("child.m3u8"); preserved(p, "master"); });
    t.run("stream.invalid_duration", [] { Hls p; p.block(20); p.segment("main/bad.ts", 0); preserved(p, "invalid-duration"); });
    t.run("stream.byte_range_preserved", [] { Hls p = cue_playlist(); p.tag("#EXT-X-BYTERANGE:1000@0"); preserved(p, "byte-range"); });
}

void version_tests(Suite& t) {
    struct C { const char* id; std::string next, current; bool expected; };
    const std::string umax = std::to_string((std::numeric_limits<unsigned>::max)());
    const C cases[] = {
        {"patch", "v0.2.5", "0.2.4", true}, {"minor_numeric", "0.10.0", "0.9.9", true},
        {"major", "1.0.0", "0.99.99", true}, {"uppercase_prefix", "V2.1.0", "v2.0.9", true},
        {"equal", "v1.2.3", "1.2.3", false}, {"older", "0.9.9", "0.10.0", false},
        {"empty", "", "1.2.3", false}, {"prefix_only", "v", "1.2.3", false},
        {"two_parts", "2.0", "1.2.3", false}, {"four_parts", "2.0.0.1", "1.2.3", false},
        {"prerelease", "2.0.0-beta.1", "1.2.3", false}, {"build_metadata_rejected", "2.0.0+build", "1.2.3", false},
        {"negative", "-2.0.0", "1.2.3", false}, {"leading_plus", "+2.0.0", "1.2.3", false},
        {"empty_component", "2..0", "1.2.3", false}, {"trailing_space", "2.0.0 ", "1.2.3", false},
        {"leading_space", " 2.0.0", "1.2.3", false}, {"bad_current", "2.0.0", "invalid", false},
        {"both_empty", "", "", false}, {"unsigned_max", umax + ".0.0", "1.0.0", true},
        {"overflow", umax + "0.0.0", "1.0.0", false}, {"overflow_current", "2.0.0", umax + "0.0.0", false},
        {"leading_zero_compatibility", "02.00.001", "2.0.0", true},
        {"embedded_nul", std::string("2.0.0\0junk", 10), "1.0.0", false},
    };
    for (const auto& c : cases) t.run(std::string("version.") + c.id, [&] {
        expect(jy::is_newer_release(c.next, c.current) == c.expected, "wrong comparison: " + escaped(c.next) + " vs " + escaped(c.current));
    });
}
} // namespace test

int main(int argc, char** argv) {
    try {
        std::locale::global(std::locale::classic());
        test::Suite t;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--json") t.json = true;
            else if (arg == "--filter" && i + 1 < argc) t.filter = argv[++i];
            else if (arg == "--help") { std::cout << "Usage: jyedgetests [--json] [--filter substring]\n"; return 0; }
            else throw std::runtime_error("invalid argument: " + arg);
        }
        test::text_tests(t);
        test::json_tests(t);
        test::feed_tests(t);
        test::api_tests(t);
        test::stream_tests(t);
        test::version_tests(t);
        return t.finish();
    } catch (const std::exception& e) {
        std::cerr << "edge_tests: " << e.what() << '\n'; return 2;
    }
}
