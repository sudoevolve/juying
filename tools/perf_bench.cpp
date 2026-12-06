// Offline baseline benchmarks. No downloads, UI, external fixtures or src edits.
// Build (MSYS2 UCRT64, Windows; do NOT also link net_win.cpp):
//   PATH="/c/msys64/ucrt64/bin:$PATH" g++ -std=c++17 -O2 -I. -Isrc tools/perf_bench.cpp src/api.cpp src/feed.cpp src/douban.cpp src/stream.cpp -o /tmp/jyperfbench.exe -luser32 -lgdi32 -lole32 -loleaut32 -lwindowscodecs -lwinhttp -lshell32 -ladvapi32 -luuid -ldwmapi
// Other platforms: same source list, omit the Windows libraries; no GUI dependencies.
// Keep /c/msys64/ucrt64/bin on PATH when running too (MinGW runtime DLLs).
// Run: jyperfbench --samples 9 --min-ms 40 --format table|csv|json [--filter substring]
// One operation is one response/playlist/image, or ONE title/HTML string for batches.
// Construction/validation is untimed. Allocation, destruction and output consumption
// are timed. Image transforms include a fresh source-buffer copy (no accumulated AA).
// Adult scanning uses prebuilt title/type/remarks text; noise scanning uses all fields.
// The app's anonymous resize helper and inline crop/AA loop are baseline snapshots
// below, NOT a claim to exercise future app.cpp changes: resync them when that code
// changes. Windows decode_image and aino's WIC loader are the actual source functions.

#include "api.h"
#include "douban.h"
#include "feed.h"
#include "json.h"
#include "platform.h"
#include "text.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iomanip>
#include <iostream>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
// Retain the actual Windows decode_image -> aino::Image::load -> WIC path.
// Rename the platform network/storage entry points before including the TU;
// api/douban/stream always bind to the fail-fast offline stubs below instead.
#define AINO_IMPLEMENTATION
#include "../aino.hpp"
#define http_get_text bench_unused_http_get_text
#define http_get_bytes bench_unused_http_get_bytes
#define probe_url bench_unused_probe_url
#define url_reachable bench_unused_url_reachable
#define data_dir bench_unused_data_dir
// net_win.cpp defines these itself; MinGW/aino may already have defined them.
#undef WIN32_LEAN_AND_MEAN
#undef NOMINMAX
#include "../src/net_win.cpp"
#undef http_get_text
#undef http_get_bytes
#undef probe_url
#undef url_reachable
#undef data_dir
#endif

namespace jy {
Resp http_get_text(const std::string&, int, const std::string&) {
    throw std::runtime_error("unexpected HTTP call in offline benchmark");
}
bool http_get_bytes(const std::string&, std::vector<uint8_t>&, int, const std::string&) {
    throw std::runtime_error("unexpected binary HTTP call in offline benchmark");
}
int probe_url(const std::string&, int, const std::string&) {
    throw std::runtime_error("unexpected probe in offline benchmark");
}
bool url_reachable(const std::string&, int, const std::string&) {
    throw std::runtime_error("unexpected reachability call in offline benchmark");
}
std::string data_dir() { throw std::runtime_error("unexpected data_dir in offline benchmark"); }
#ifndef _WIN32
std::string url_encode(const std::string&) {
    throw std::runtime_error("unexpected URL encoding in offline benchmark");
}
#endif
} // namespace jy

namespace bench {
using Clock = std::chrono::steady_clock;
volatile uint64_t sink = 0;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

uint64_t observe(const void* p, size_t size) {
#if defined(__GNUC__) || defined(__clang__)
    asm volatile("" : : "g"(p), "g"(size) : "memory");
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
    const auto* bytes = static_cast<const uint8_t*>(p);
    return size ? uint64_t(size) * 131 + bytes[0] * 17 + bytes[size / 2] * 7 + bytes[size - 1] : 0;
}
uint64_t observe(const std::string& s) { return observe(s.data(), s.size()); }
uint64_t observe(const jy::RawImage& img) { return observe(img.rgba.data(), img.rgba.size()); }

std::string quote(const std::string& s) {
    std::string out = "\"";
    static const char hex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '\\' || c == '"') { out += '\\'; out += char(c); }
        else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += char(c);
    }
    return out + '"';
}

std::string html_content(int index) {
    std::string s = "<div class=\"vod_content\"><h3>剧情简介 " + std::to_string(index) + "</h3>";
    for (int i = 0; i < 5; ++i)
        s += "<p>一位青年与朋友们跨越山海，寻找失落的记忆。&nbsp;"
             "<strong>真相与勇气</strong>交织：&ldquo;每个人都有自己的故事&rdquo;。"
             "<br/>Director &amp; cast — &quot;A New Journey&quot; &#39;2024&#39; "
             "&lt;幕后访谈&gt;\n\t</p>";
    return s + "</div>";
}

struct Title { std::string name, type, remarks, adult_scan; };

struct Fixtures {
    std::string maccms, douban, feed, playlist;
    std::vector<std::string> html;
    std::vector<Title> titles;
    jy::RawImage image;
    jy::JVal mac_tree, douban_tree;
    std::vector<jy::FeedSite> sites;

    Fixtures() {
        maccms = R"({"code":1,"msg":"数据列表","page":1,"pagecount":46,"limit":50,"total":2300,"list":[)";
        const std::vector<std::string> names = {
            "三体", "一代宗师", "我的世界", "大明王朝", "流浪地球", "Avatar", "Marvel",
            "Brave", "Wave", "Java", "The Last of Us", "重启 Restart", "生活大爆炸"};
        for (int i = 0; i < 50; ++i) {
            if (i) maccms += ',';
            maccms += "{\"vod_id\":" + std::to_string(1000 + i) + ",\"vod_name\":" + quote(names[i % names.size()]) +
                ",\"vod_pic\":\"https://img.example.test/posters/" + std::to_string(i) + ".jpg\","
                "\"vod_remarks\":\"更新至24集\",\"vod_year\":\"2024\",\"vod_area\":\"中国大陆\","
                "\"vod_lang\":\"国语\",\"type_name\":\"国产剧\",\"vod_actor\":\"张三,李四,王五\","
                "\"vod_director\":\"陈导演\",\"vod_score\":\"8.7\",\"vod_total\":36,"
                "\"vod_sub\":\"The Story / 故事\",\"vod_time\":\"2026-12-01 12:00:00\","
                "\"vod_play_from\":\"线路一$$$线路二\",\"vod_play_url\":\"第01集$https://cdn.example.test/1.m3u8#第02集$https://cdn.example.test/2.m3u8\","
                "\"vod_content\":" + quote(html_content(i)) + '}';
        }
        maccms += "]}";
        douban = R"({"total":240,"start":0,"count":40,"subject_collection":{"id":"tv_hot","name":"热门剧集"},"subject_collection_items":[)";
        for (int i = 0; i < 40; ++i) {
            if (i) douban += ',';
            const std::string cover = "https://img.example.test/view/photo/s_ratio_poster/p" + std::to_string(i) + ".jpg";
            douban += "{\"id\":\"" + std::to_string(30000000 + i) + "\",\"title\":" + quote(names[i % names.size()] + " " + std::to_string(i)) +
                ",\"cover\":" + (i % 2 ? quote(cover) : "{\"url\":" + quote(cover) + ",\"width\":600,\"height\":900}") +
                ",\"rating\":{\"count\":35688,\"max\":10,\"value\":8.4},\"year\":\"2024\","
                "\"card_subtitle\":\"2024 / 中国大陆 / 剧情 科幻 / 张三 李四\",\"type\":\"tv\","
                "\"episodes_info\":\"更新至24集\",\"url\":\"https://movie.example.test/subject/" + std::to_string(30000000 + i) + "/\","
                "\"description\":\"关于记忆、未来和选择的故事\",\"is_new\":false,\"actions\":[\"wish\",\"collect\"]}";
        }
        douban += "]}";
        feed = "{ // TVBox community subscription\n \"sites\": [\n";
        for (int i = 0; i < 200; ++i) {
            // All entries have known metrics: benchmark stable_sort only on a valid
            // ordering domain. edge_tests separately diagnoses the mixed-missing bug.
            feed += "/* site " + std::to_string(i) + " */ {\"key\":\"source" + std::to_string(i) +
                "\",\"name\":\"影视资源 " + std::to_string(i) + "\",\"type\":1,\"api\":\"https://s" +
                std::to_string(i % 180) + ".example.test/api.php/provide/vod?token=a//b\",\"uptime\":\"" +
                std::to_string(90 + i % 11) + "%\",\"rating\":" + std::to_string(i % 10) +
                ",\"response_ms\":" + std::to_string(80 + i * 13) + ",\"status\":\"up\",},\n";
        }
        feed += "], /* trailing comma is intentional */ }";
        playlist = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:0\n";
        const double fp[] = {5, 5, 5, 2.567};
        for (int i = 0; i < 600; ++i) {
            if (i == 50) playlist += "#EXT-X-CUE-OUT:12\n";
            if (i == 52) playlist += "#EXT-X-CUE-IN\n";
            if (i == 150) playlist += "# ppvod-ad-injected\n#EXT-X-DISCONTINUITY\n";
            if (i == 152 || i == 350 || i == 354 || i == 450 || i == 452)
                playlist += "#EXT-X-DISCONTINUITY\n";
            const double duration = i >= 350 && i < 354 ? fp[i - 350] : 6;
            playlist += "#EXTINF:" + std::to_string(duration) + ",\n";
            if (i == 250 || i == 251) playlist += "https://cdn.example.test/video/adjump/";
            else if (i == 450 || i == 451) playlist += "https://ads.example.test/promos/";
            else playlist += "https://cdn.example.test/series/main/";
            playlist += "segment-" + std::to_string(i) + ".ts?token=fixed\n";
        }
        playlist += "#EXT-X-ENDLIST\n";
        for (int i = 0; i < 32; ++i) html.push_back(html_content(i));
        for (int i = 0; i < 1000; ++i) {
            Title t{names[i % names.size()], i % 3 ? "剧情" : "科幻", i % 2 ? "HD中字" : "更新至12集", {}};
            if (i % 17 == 0) t.name = "AV女优精选";
            else if (i % 19 == 0) t.name = "伦理片";
            else if (i % 23 == 0) t.remarks = "麻豆传媒";
            else if (i % 11 == 0) t.remarks = "电影解说";
            else if (i % 13 == 0) t.type = "预告片";
            t.name += i % 4 == 0 ? "【HD】" : i % 4 == 1 ? "(2024)" : i % 4 == 2 ? "[国语]" : "2023";
            t.adult_scan = t.name + " | " + t.type + " | " + t.remarks;
            titles.push_back(std::move(t));
        }
        image.w = 600; image.h = 900;
        image.rgba.resize(size_t(image.w) * image.h * 4);
        for (int y = 0; y < image.h; ++y) for (int x = 0; x < image.w; ++x) {
            auto* p = image.rgba.data() + (size_t(y) * image.w + x) * 4;
            p[0] = uint8_t(x * 7 + y * 3); p[1] = uint8_t(x * 3 + y * 11);
            p[2] = uint8_t(x * 13 + y * 5); p[3] = 255;
        }
        require(jy::json_parse(maccms, mac_tree) && mac_tree.find("list") && mac_tree.find("list")->arr.size() == 50, "MacCMS fixture invalid");
        require(maccms.size() >= 90000 && maccms.size() <= 125000, "MacCMS fixture must remain approximately 100KB");
        require(jy::json_parse(douban, douban_tree), "Rexxar fixture invalid");
        std::string err;
        auto chart = jy::parse_douban_collection(douban, "tv_hot", 0, 40, err);
        require(err.empty() && chart.items.size() == 40 && chart.more && !chart.items[0].pic.empty(), "Rexxar parser preflight failed");
        sites = jy::parse_feed(feed, err);
        require(err.empty() && sites.size() == 200, "TVBox parser preflight failed");
        int duplicates = 0;
        require(jy::merge_sites(sites, 200, &duplicates).size() == 180 && duplicates == 20, "feed merge preflight failed");
        const auto filtered = jy::filter_m3u8_playlist(playlist, "https://cdn.example.test/series/index.m3u8", "360zy");
        require(filtered.removed_segments == 12 && filtered.evidence == "cue,fingerprint,foreign,marker,path", "playlist must exercise all five ad evidence paths");
    }
};

uint64_t lookups(const jy::JVal& tree, bool mac) {
    const auto* list = tree.find(mac ? "list" : "subject_collection_items");
    uint64_t sum = 0;
    const char* mac_keys[] = {"vod_id", "vod_name", "vod_pic", "vod_remarks", "vod_year", "vod_score", "vod_content", "missing_key"};
    const char* db_keys[] = {"id", "title", "cover", "rating", "year", "card_subtitle", "episodes_info", "missing_key"};
    for (int repeat = 0; repeat < 8; ++repeat) for (const auto& item : list->list()) {
        for (const char* key : mac ? mac_keys : db_keys) {
            const auto* v = item.find(key);
            if (v) sum += observe(v->str) + v->obj.size() + unsigned(v->t);
        }
    }
    return sum;
}

// Snapshot of src/app.cpp::resize_bilinear at baseline 2696dd1.
void resize_bilinear(jy::RawImage& img, int w, int h) {
    if (w <= 0 || h <= 0 || img.w <= 0 || img.h <= 0) return;
    if (img.w == w && img.h == h) return;
    std::vector<uint8_t> dst(size_t(w) * size_t(h) * 4u);
    const double sx = double(img.w) / w, sy = double(img.h) / h;
    for (int y = 0; y < h; ++y) {
        const double fy = std::max(0.0, (y + 0.5) * sy - 0.5);
        const int y0 = int(fy), y1 = std::min(img.h - 1, y0 + 1);
        const float wy = float(fy - y0);
        for (int x = 0; x < w; ++x) {
            const double fx = std::max(0.0, (x + 0.5) * sx - 0.5);
            const int x0 = int(fx), x1 = std::min(img.w - 1, x0 + 1);
            const float wx = float(fx - x0);
            const uint8_t* p00 = &img.rgba[(size_t(y0) * img.w + x0) * 4u];
            const uint8_t* p10 = &img.rgba[(size_t(y0) * img.w + x1) * 4u];
            const uint8_t* p01 = &img.rgba[(size_t(y1) * img.w + x0) * 4u];
            const uint8_t* p11 = &img.rgba[(size_t(y1) * img.w + x1) * 4u];
            uint8_t* d = &dst[(size_t(y) * w + x) * 4u];
            for (int c = 0; c < 4; ++c) {
                const float v = p00[c] * (1 - wx) * (1 - wy) + p10[c] * wx * (1 - wy) +
                                p01[c] * (1 - wx) * wy + p11[c] * wx * wy;
                d[c] = uint8_t(std::max(0.0f, std::min(255.0f, v + 0.5f)));
            }
        }
    }
    img.w = w; img.h = h; img.rgba.swap(dst);
}

// Snapshots of the crop and AA stages in src/app.cpp::PosterCache::pump.
void crop(jy::RawImage& raw, int px_w, int px_h) {
    const double want = double(std::max(1, px_w)) / std::max(1, px_h);
    int cw = raw.w, ch = raw.h;
    if (double(raw.w) / raw.h > want) cw = int(std::lround(raw.h * want));
    else ch = int(std::lround(raw.w / want));
    cw = std::max(1, std::min(raw.w, cw)); ch = std::max(1, std::min(raw.h, ch));
    if (cw == raw.w && ch == raw.h) return;
    const int x0 = (raw.w - cw) / 2;
    const int y0 = want > 1.05 && raw.h > ch ? (raw.h - ch) / 4 : (raw.h - ch) / 2;
    std::vector<uint8_t> cropped(size_t(cw) * ch * 4u);
    for (int y = 0; y < ch; ++y)
        std::memcpy(cropped.data() + size_t(y) * cw * 4u,
                    raw.rgba.data() + (size_t(y + y0) * raw.w + x0) * 4u, size_t(cw) * 4u);
    raw.w = cw; raw.h = ch; raw.rgba.swap(cropped);
}
void corner_aa(jy::RawImage& raw) {
    if (raw.w >= 640) return;
    const float r = std::max(6.0f, std::min(14.0f, float(std::min(raw.w, raw.h)) * 0.052f));
    for (int y = 0; y < raw.h; ++y) for (int x = 0; x < raw.w; ++x) {
        const float dx = std::max(0.0f, std::max(r - (x + 0.5f), (x + 0.5f) - (raw.w - r)));
        const float dy = std::max(0.0f, std::max(r - (y + 0.5f), (y + 0.5f) - (raw.h - r)));
        if (dx <= 0.0f || dy <= 0.0f) continue;
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d <= r - 0.5f) continue;
        const float cov = std::max(0.0f, std::min(1.0f, r - d + 0.5f));
        auto& a = raw.rgba[(size_t(y) * raw.w + x) * 4u + 3u];
        a = uint8_t(float(a) * cov);
    }
}

#ifdef _WIN32
std::vector<uint8_t> bmp(const jy::RawImage& image) {
    // Deterministic uncompressed 24-bit, bottom-up BMP, generated entirely in RAM.
    const size_t stride = (size_t(image.w) * 3 + 3) & ~size_t(3);
    std::vector<uint8_t> bytes(54 + stride * image.h);
    auto le = [&](size_t offset, uint32_t value, int n) {
        for (int i = 0; i < n; ++i) bytes[offset + i] = uint8_t(value >> (i * 8));
    };
    bytes[0] = 'B'; bytes[1] = 'M'; le(2, uint32_t(bytes.size()), 4); le(10, 54, 4);
    le(14, 40, 4); le(18, image.w, 4); le(22, image.h, 4); le(26, 1, 2); le(28, 24, 2);
    le(34, uint32_t(stride * image.h), 4);
    for (int y = 0; y < image.h; ++y) for (int x = 0; x < image.w; ++x) {
        const auto* p = image.rgba.data() + (size_t(y) * image.w + x) * 4;
        auto* d = bytes.data() + 54 + size_t(image.h - 1 - y) * stride + x * 3;
        d[0] = p[2]; d[1] = p[1]; d[2] = p[0];
    }
    return bytes;
}
#endif

struct Case {
    std::string name, unit;
    size_t bytes, ops_per_iteration;
    std::function<uint64_t()> fn;
};
struct Result {
    std::string name, unit;
    size_t bytes, ops_per_iteration, iterations;
    double median, minimum, maximum;
    std::vector<double> samples;
};
struct Options { int samples = 9; double min_ms = 40; std::string format = "table", filter; };

double timed(const Case& c, size_t iterations) {
    uint64_t sum = 0;
    const auto begin = Clock::now();
    for (size_t i = 0; i < iterations; ++i) sum += c.fn();
    const auto end = Clock::now();
    sink = sink + sum;
    return std::chrono::duration<double, std::nano>(end - begin).count();
}
Result run(const Case& c, const Options& options) {
    // Untimed warm-up then deterministic power-of-two calibration; no sleeps.
    sink = sink + c.fn();
    size_t iterations = 1;
    while (timed(c, iterations) < options.min_ms * 1e6 && iterations < (size_t(1) << 24)) iterations *= 2;
    Result r{c.name, c.unit, c.bytes, c.ops_per_iteration, iterations, 0, 0, 0, {}};
    for (int i = 0; i < options.samples; ++i)
        r.samples.push_back(timed(c, iterations) / (double(iterations) * c.ops_per_iteration));
    auto sorted = r.samples;
    std::sort(sorted.begin(), sorted.end());
    r.median = sorted[sorted.size() / 2]; r.minimum = sorted.front(); r.maximum = sorted.back();
    return r;
}

Options options(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--help") {
            std::cout << "Usage: jyperfbench [--samples odd:3..99] [--min-ms 1..2000] [--format table|csv|json] [--filter substring]\n";
            std::exit(0);
        }
        require(i + 1 < argc, "missing option value");
        const std::string value = argv[++i];
        size_t used = 0;
        if (key == "--samples") {
            o.samples = std::stoi(value, &used);
            require(used == value.size() && o.samples >= 3 && o.samples <= 99 && o.samples % 2, "samples must be an odd integer in 3..99");
        } else if (key == "--min-ms") {
            o.min_ms = std::stod(value, &used);
            require(used == value.size() && std::isfinite(o.min_ms) && o.min_ms >= 1 && o.min_ms <= 2000, "min-ms must be in 1..2000");
        } else if (key == "--format") o.format = value;
        else if (key == "--filter") o.filter = value;
        else throw std::runtime_error("unknown option: " + key);
    }
    require(o.format == "table" || o.format == "csv" || o.format == "json", "format must be table, csv or json");
    return o;
}

std::string compiler() {
#ifdef __VERSION__
    return __VERSION__;
#else
    return "C++17 compiler";
#endif
}
void print(const std::vector<Result>& results, const Fixtures& f, const Options& o) {
    std::cout << std::fixed << std::setprecision(2);
    if (o.format == "csv") {
        std::cout << "name,unit,input_bytes,ops_per_iteration,iterations,samples,median_ns_per_op,ops_per_sec,min_ns_per_op,max_ns_per_op\n";
        for (const auto& r : results)
            std::cout << r.name << ',' << r.unit << ',' << r.bytes << ',' << r.ops_per_iteration << ',' << r.iterations << ',' << o.samples << ',' << r.median << ',' << 1e9 / r.median << ',' << r.minimum << ',' << r.maximum << '\n';
    } else if (o.format == "json") {
        std::cout << "{\"suite\":\"juying_offline_perf_v1\",\"compiler\":" << quote(compiler())
                  << ",\"clock\":\"steady_clock\",\"samples\":" << o.samples << ",\"min_ms\":" << o.min_ms
                  << ",\"maccms_bytes\":" << f.maccms.size() << ",\"douban_bytes\":" << f.douban.size()
                  << ",\"feed_bytes\":" << f.feed.size() << ",\"playlist_bytes\":" << f.playlist.size()
                  << ",\"image_transforms\":\"app.cpp baseline 2696dd1 snapshots; source copy included\",\"results\":[";
        bool first = true;
        for (const auto& r : results) {
            if (!first) std::cout << ',';
            first = false;
            std::cout << "{\"name\":" << quote(r.name) << ",\"unit\":" << quote(r.unit) << ",\"input_bytes\":" << r.bytes
                      << ",\"ops_per_iteration\":" << r.ops_per_iteration << ",\"iterations\":" << r.iterations
                      << ",\"median_ns_per_op\":" << r.median << ",\"ops_per_sec\":" << 1e9 / r.median
                      << ",\"min_ns_per_op\":" << r.minimum << ",\"max_ns_per_op\":" << r.maximum << ",\"samples_ns_per_op\":[";
            for (size_t i = 0; i < r.samples.size(); ++i) std::cout << (i ? "," : "") << r.samples[i];
            std::cout << "]}";
        }
        std::cout << "],\"sink\":" << sink << "}\n";
    } else {
        std::cout << "juying offline perf v1 | compiler " << compiler() << " | " << o.samples << " samples >= " << o.min_ms << " ms/calibrated batch\n"
                  << "Fixtures: MacCMS " << f.maccms.size() << " B / 50 items, Rexxar " << f.douban.size()
                  << " B / 40 items, TVBox " << f.feed.size() << " B / 200 sites, HLS " << f.playlist.size() << " B / 600 segments\n"
                  << "Units: title = two function calls; response lookups = 8 passes x 8 fields/item; image transforms include source copy.\n"
                  << "Image transforms: app.cpp baseline 2696dd1 snapshots; Windows decode: real net_win.cpp/WIC, including temp-file I/O.\n\n"
                  << std::left << std::setw(39) << "Benchmark" << std::setw(10) << "Unit" << std::right << std::setw(16) << "Median ns/op" << std::setw(16) << "Ops/sec" << std::setw(16) << "Min ns/op" << std::setw(16) << "Max ns/op" << '\n';
        for (const auto& r : results)
            std::cout << std::left << std::setw(39) << r.name << std::setw(10) << r.unit << std::right << std::setw(16) << r.median << std::setw(16) << 1e9 / r.median << std::setw(16) << r.minimum << std::setw(16) << r.maximum << '\n';
        std::cout << "\nsink=" << sink << " (consumed outputs); --format csv/json emits only machine-readable data.\n";
    }
}
} // namespace bench

int main(int argc, char** argv) {
    try {
        std::locale::global(std::locale::classic());
        const auto options = bench::options(argc, argv);
        const bench::Fixtures f;
        jy::set_hide_commentary(true);
        std::vector<bench::Case> cases;
        auto add = [&](const char* name, const char* unit, size_t bytes, size_t ops, std::function<uint64_t()> fn) {
            cases.push_back({name, unit, bytes, ops, std::move(fn)});
        };
        add("json_parse_maccms_50", "response", f.maccms.size(), 1, [&] {
            jy::JVal tree; bench::require(jy::json_parse(f.maccms, tree), "MacCMS parse failed");
            return tree.find("list")->arr.size() + bench::observe(tree.find("list")->arr.back().s("vod_name"));
        });
        add("json_lookup_maccms_50_x8", "response", f.maccms.size(), 1, [&] { return bench::lookups(f.mac_tree, true); });
        add("json_parse_lookup_maccms_50", "response", f.maccms.size(), 1, [&] {
            jy::JVal tree; bench::require(jy::json_parse(f.maccms, tree), "MacCMS parse failed"); return bench::lookups(tree, true);
        });
        add("json_parse_rexxar_40", "response", f.douban.size(), 1, [&] {
            jy::JVal tree; bench::require(jy::json_parse(f.douban, tree), "Rexxar parse failed"); return tree.find("subject_collection_items")->arr.size();
        });
        add("json_lookup_rexxar_40_x8", "response", f.douban.size(), 1, [&] { return bench::lookups(f.douban_tree, false); });
        add("json_parse_lookup_rexxar_40", "response", f.douban.size(), 1, [&] {
            jy::JVal tree; bench::require(jy::json_parse(f.douban, tree), "Rexxar parse failed"); return bench::lookups(tree, false);
        });
        size_t html_bytes = 0, title_bytes = 0;
        for (const auto& s : f.html) html_bytes += s.size();
        for (const auto& t : f.titles) title_bytes += t.name.size() + t.type.size() + t.remarks.size();
        add("strip_html_batch_32", "string", html_bytes, f.html.size(), [&] {
            uint64_t sum = 0; for (const auto& s : f.html) sum += bench::observe(jy::strip_html(s)); return sum;
        });
        add("name_key_normalize_batch_1000", "title", title_bytes, f.titles.size(), [&] {
            uint64_t sum = 0; for (const auto& t : f.titles) sum += bench::observe(jy::name_key(t.name)) + bench::observe(jy::normalize_name(t.name)); return sum;
        });
        add("adult_noise_batch_1000", "title", title_bytes, f.titles.size(), [&] {
            uint64_t sum = 0; for (const auto& t : f.titles) sum += jy::is_adult_text(t.adult_scan) + jy::is_noise_vod(t.name, t.type, t.remarks) * 2; return sum;
        });
        add("filter_m3u8_600_five_evidence", "playlist", f.playlist.size(), 1, [&] {
            auto r = jy::filter_m3u8_playlist(f.playlist, "https://cdn.example.test/series/index.m3u8", "360zy"); return bench::observe(r.text) + r.removed_segments;
        });
        add("parse_feed_tvbox_200", "feed", f.feed.size(), 1, [&] {
            std::string err; auto sites = jy::parse_feed(f.feed, err); bench::require(err.empty(), "feed parse failed"); return sites.size() + bench::observe(sites.back().api);
        });
        add("merge_sites_200_to_180", "feed", f.feed.size(), 1, [&] {
            auto sites = jy::merge_sites(f.sites, 200); return sites.size() + bench::observe(sites.front().api);
        });
        add("parse_feed_merge_sites_200", "feed", f.feed.size(), 1, [&] {
            std::string err; auto sites = jy::merge_sites(jy::parse_feed(f.feed, err), 200); bench::require(err.empty(), "feed parse failed"); return sites.size() + bench::observe(sites.front().api);
        });
        add("parse_douban_collection_40", "response", f.douban.size(), 1, [&] {
            std::string err; auto page = jy::parse_douban_collection(f.douban, "tv_hot", 0, 40, err); bench::require(err.empty(), "collection parse failed"); return page.items.size() + bench::observe(page.items.back().pic);
        });
        auto small = f.image;
        bench::resize_bilinear(small, 200, 300);
        auto checked = small;
        bench::corner_aa(checked);
        bench::require(small.ok() && checked.rgba[3] == 0 && checked.rgba[(150 * 200 + 100) * 4 + 3] == 255, "resize/AA preflight failed");
        auto landscape = f.image;
        bench::crop(landscape, 320, 180);
        bench::require(landscape.w == 600 && landscape.h == 338 && landscape.ok(), "crop preflight failed");
        add("image_crop_600x900_to_16x9", "image", f.image.rgba.size(), 1, [&] {
            auto img = f.image; bench::crop(img, 320, 180); return bench::observe(img);
        });
        add("image_resize_600x900_to_200x300", "image", f.image.rgba.size(), 1, [&] {
            auto img = f.image; bench::resize_bilinear(img, 200, 300); return bench::observe(img);
        });
        add("image_corner_aa_200x300", "image", small.rgba.size(), 1, [&] {
            auto img = small; bench::corner_aa(img); return bench::observe(img);
        });
        add("image_resize_corner_aa", "image", f.image.rgba.size(), 1, [&] {
            auto img = f.image; bench::resize_bilinear(img, 200, 300); bench::corner_aa(img); return bench::observe(img);
        });
        add("image_crop_resize_corner_aa", "image", f.image.rgba.size(), 1, [&] {
            auto img = f.image; bench::crop(img, 320, 180); bench::resize_bilinear(img, 320, 180); bench::corner_aa(img); return bench::observe(img);
        });
#ifdef _WIN32
        const auto bytes = bench::bmp(f.image);
        jy::RawImage decoded;
        bench::require(jy::decode_image(bytes, 0, decoded) && decoded.w == 600 && decoded.h == 900 && decoded.rgba == f.image.rgba, "native WIC BMP decode preflight failed");
        bench::require(jy::decode_image(bytes, 200, decoded) && decoded.w == 200 && decoded.h == 300 && decoded.ok(), "native WIC downscale preflight failed");
        add("windows_decode_image_bmp_600x900", "image", bytes.size(), 1, [&] {
            jy::RawImage img; bench::require(jy::decode_image(bytes, 0, img), "native WIC decode failed"); return bench::observe(img);
        });
        add("windows_decode_image_downscale_200", "image", bytes.size(), 1, [&] {
            jy::RawImage img; bench::require(jy::decode_image(bytes, 200, img), "native WIC decode failed"); return bench::observe(img);
        });
        add("windows_decode_crop_resize_corner", "image", bytes.size(), 1, [&] {
            jy::RawImage img; bench::require(jy::decode_image(bytes, 320, img), "native WIC decode failed");
            bench::crop(img, 320, 180); bench::resize_bilinear(img, 320, 180); bench::corner_aa(img); return bench::observe(img);
        });
#endif
        std::vector<bench::Result> results;
        for (const auto& c : cases) if (options.filter.empty() || c.name.find(options.filter) != std::string::npos) results.push_back(bench::run(c, options));
        bench::require(!results.empty(), "filter matched no benchmarks");
        bench::print(results, f, options);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "perf_bench: " << e.what() << '\n'; return 2;
    }
}
