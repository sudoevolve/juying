#include "app.h"
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <list>
#include <map>
#include <random>
#include <thread>
#include "feed.h"
#include "json.h"
#include "text.h"
#include "version.h"
#include "quality.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace jy {
using Clock = std::chrono::steady_clock;
using Lock = std::lock_guard<std::recursive_mutex>;
namespace fs = std::filesystem;
// Timers only arbitrate races; they never run network work or wait for losing jobs.
class WorkerPool {
    std::mutex mu_, join_mu_;
    std::condition_variable cv_, timer_cv_;
    std::deque<std::function<void()>> jobs_;
    std::multimap<Clock::time_point, std::function<void()>> timers_;
    std::vector<std::thread> threads_;
    bool stop_ = false;
    void run(bool timer) {
        std::unique_lock<std::mutex> lk(mu_);
        for (;;) {
            std::function<void()> job;
            if (timer) {
                if (stop_) return;
                if (timers_.empty()) { timer_cv_.wait(lk); continue; }
                auto it = timers_.begin();
                auto deadline = it->first;
                if (Clock::now() < deadline) { timer_cv_.wait_until(lk, deadline); continue; }
                job = std::move(it->second); timers_.erase(it);
            } else {
                cv_.wait(lk, [&] { return stop_ || !jobs_.empty(); });
                if (jobs_.empty()) return;
                job = std::move(jobs_.front()); jobs_.pop_front();
            }
            lk.unlock();
            try { job(); } catch (...) { std::fputs("JuYing worker task failed\n", stderr); }
            lk.lock();
        }
    }
public:
    explicit WorkerPool(int n, bool timers = false) {
        try {
            for (int i = 0; i < n+int(timers); ++i) threads_.emplace_back([this, timer = i == n] { run(timer); });
        } catch (...) { shutdown(); throw; }
    }
    ~WorkerPool() { shutdown(); }
    bool post(std::function<void()> job, bool priority = false) {
        std::lock_guard<std::mutex> lk(mu_);
        if (stop_) return false;
        if (priority) jobs_.push_front(std::move(job)); else jobs_.push_back(std::move(job));
        cv_.notify_one(); return true;
    }
    void at(Clock::time_point when, std::function<void()> job) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!stop_) { timers_.emplace(when, std::move(job)); timer_cv_.notify_one(); }
    }
    void stop(bool drain = false) {
        { std::lock_guard<std::mutex> lk(mu_); stop_ = true; timers_.clear(); if (!drain) jobs_.clear(); }
        cv_.notify_all(); timer_cv_.notify_all();
    }
    void shutdown(bool drain = false) {
        std::lock_guard<std::mutex> join(join_mu_); stop(drain);
        for (auto& t : threads_) if (t.joinable()) t.join();
    }
};
namespace {
FILE* open_file(const std::string& name, bool write, bool append = false) {
#ifdef _WIN32
    return _wfopen(fs::u8path(name).c_str(), write ? (append ? L"ab" : L"wb") : L"rb");
#else
    return std::fopen(name.c_str(), write ? (append ? "ab" : "wb") : "rb");
#endif
}
std::string read_file(const std::string& name) {
    std::string out;
    if (FILE* f = open_file(name, false)) {
        char buf[8192]; size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) != 0) out.append(buf, n);
        std::fclose(f);
    }
    return out;
}
bool valid_json(const std::string& text, JVal& root) {
    return json_parse_strict(text, root) && (root.is_obj() || root.is_arr());
}
bool atomic_write(const std::string& name, const std::string& text, bool json = false) {
    std::error_code ec;
    if (json && fs::exists(fs::u8path(name), ec)) {
        JVal old;
        if (!valid_json(read_file(name), old) || (text.front() == '{' ? !old.is_obj() : !old.is_arr())) {
            auto backup = fs::u8path(name + ".bak");
            for (int i = 1; fs::exists(backup, ec); ++i) backup = fs::u8path(name + ".bak." + std::to_string(i));
            if (!fs::copy_file(fs::u8path(name), backup, fs::copy_options::none, ec)) return false;
        }
    }
    const std::string tmp = name + ".tmp";
    FILE* f = open_file(tmp, true);
    if (!f) return false;
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fflush(f) != 0) ok = false;
    if (std::fclose(f) != 0) ok = false;
#ifdef _WIN32
    if (ok) ok = MoveFileExW(fs::u8path(tmp).c_str(), fs::u8path(name).c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    if (ok) { fs::rename(fs::u8path(tmp), fs::u8path(name), ec); ok = !ec; }
#endif
    if (!ok) fs::remove(fs::u8path(tmp), ec);
    return ok;
}
std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c < 32) { char b[7]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += char(c);
    }
    return out + '"';
}
std::string object(std::initializer_list<std::pair<const char*, std::string>> fields) {
    std::string out = "{";
    for (const auto& f : fields) { if (out.size() > 1) out += ','; out += json_string(f.first) + ':' + f.second; }
    return out + '}';
}
template<class T, class F> std::string array(const T& rows, F encode) {
    std::string out = "[";
    for (const auto& row : rows) { if (out.size() > 1) out += ','; out += encode(row); }
    return out + ']';
}
long long timestamp() { return static_cast<long long>(std::time(nullptr)); }
std::string year4(const std::string& s) {
    std::string digits;
    for (char c : s) { if (c >= '0' && c <= '9') digits += c; else if (!digits.empty()) break; }
    return digits.size() >= 4 && digits.substr(0, 4) >= "1900" && digits.substr(0, 4) <= "2100" ? digits.substr(0, 4) : "";
}
std::string identity(const Vod& v) { return !v.id.empty() ? v.id : !v.douban_id.empty() ? "douban:" + v.douban_id : "title:" + name_key(v.name); }
bool remote(const std::string& url) { return is_safe_http_url(url); }
const char* kDefaultCatalog = "https://tvbox.clbug.com/user.php";
const char* kShelfCollections[] = {"tv_hot", "movie_latest", "tv_animation", "tv_variety_show", "tv_documentary"};
struct Seed { const char* key; const char* name; const char* api; };
const Seed kSeeds[] = {
    {"lzi", "量子资源", "https://cj.lzcaiji.com/api.php/provide/vod"},
    {"ffzy", "非凡资源", "https://api.ffzyapi.com/api.php/provide/vod"},
    {"ukzy", "U酷资源", "https://api.ukuapi88.com/api.php/provide/vod"},
    {"ikun", "爱坤资源", "https://ikunzyapi.com/api.php/provide/vod"},
    {"guangsu", "光速资源", "https://api.guangsuapi.com/api.php/provide/vod"},
    {"360zy", "360资源", "https://360zy.com/api.php/provide/vod"},
    {"modu", "魔都资源", "https://www.mdzyapi.com/api.php/provide/vod"},
    {"hongniu", "红牛资源", "https://www.hongniuzy2.com/api.php/provide/vod"},
    {"wujin", "无尽资源", "https://api.wujinapi.com/api.php/provide/vod"}
};
// Provider errors may contain echoed credentials or signed URLs. Only expose known categories.
std::string cloud_error(const std::string& err) {
    const auto s = lower_ascii(err);
    if (s.find("401") != std::string::npos || s.find("403") != std::string::npos || s.find("授权") != std::string::npos)
        return "授权失效或无权访问，请检查账号凭据";
    if (s.find("404") != std::string::npos) return "目录或文件不存在";
    if (s.find("timeout") != std::string::npos || s.find("超时") != std::string::npos) return "连接超时，请稍后重试";
    if (s.find("unsupported") != std::string::npos || s.find("不支持") != std::string::npos) return "当前接入方式暂不可用，请使用 WebDAV";
    return "连接失败，请检查网络、地址和账号授权";
}
std::string account_id() {
    std::random_device random;
    std::string out = "drive-";
    for (int i = 0; i < 4; ++i) { char b[9]; std::snprintf(b, sizeof b, "%08x", unsigned(random())); out += b; }
    return out;
}
Source source_of(const std::string& key, const std::string& name, const std::string& api) { Source s; s.key = key; s.name = name; s.api = api; return s; }
Vod chart_item_to_vod(const ChartItem& c, const std::string& src) {
    Vod v; v.src = src; v.douban_id = c.douban_id; v.name = c.name; v.sub = c.alias;
    v.pic = c.pic; v.backdrop = c.backdrop; v.year = c.year; v.type_name = c.extra;
    v.remarks = c.badge; v.area = c.remark; v.score = c.rate; v.id = identity(v);
    if (src != "douban" && c.rate > 0) { char b[16]; std::snprintf(b, sizeof b, "%.1f", c.rate); v.remarks = b; }
    return v;
}
int append_unique(std::vector<Vod>& dst, std::vector<Vod> rows, bool by_name = true) {
    std::unordered_set<std::string> seen;
    auto key = [by_name](const Vod& v) { return by_name ? v.name : v.src + '/' + v.id; };
    for (const auto& v : dst) seen.insert(key(v));
    int added = 0;
    for (auto& v : rows) if (seen.insert(key(v)).second) { dst.push_back(std::move(v)); ++added; }
    return added;
}
// Preserve floating point operation order for byte-identical resampling.
void resize_poster(RawImage& img, int w, int h) {
    if (!img.ok() || w <= 0 || h <= 0) return;
    double ratio = double(w) / h; int cw = img.w, ch = img.h;
    if (double(cw) / ch > ratio) cw = int(std::lround(ch * ratio)); else ch = int(std::lround(cw / ratio));
    cw = std::clamp(cw, 1, img.w); ch = std::clamp(ch, 1, img.h);
    int ox = (img.w - cw) / 2, oy = (img.h - ch) / (ratio > 1.05 ? 4 : 2);
    struct Weight { int a, b; float t; };
    auto weights = [](int src, int dst, int offset) {
        std::vector<Weight> out(dst);
        for (int i = 0; i < dst; ++i) {
            double f = std::max(0.0, (i + 0.5) * (double(src) / dst) - 0.5); int a = int(f);
            out[i] = {a + offset, std::min(src - 1, a + 1) + offset, float(f - a)};
        }
        return out;
    };
    auto xs = weights(cw, w, ox), ys = weights(ch, h, oy);
    std::vector<uint8_t> out(size_t(w) * h * 4);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        auto a = xs[x], b = ys[y]; float wx = a.t, wy = b.t;
        const auto* p00 = &img.rgba[(size_t(b.a) * img.w + a.a) * 4];
        const auto* p10 = &img.rgba[(size_t(b.a) * img.w + a.b) * 4];
        const auto* p01 = &img.rgba[(size_t(b.b) * img.w + a.a) * 4];
        const auto* p11 = &img.rgba[(size_t(b.b) * img.w + a.b) * 4];
        for (int c = 0; c < 4; ++c) {
            float v = p00[c]*(1-wx)*(1-wy) + p10[c]*wx*(1-wy) + p01[c]*(1-wx)*wy + p11[c]*wx*wy;
            out[(size_t(y) * w + x) * 4 + c] = uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f));
        }
    }
    img.w = w; img.h = h; img.rgba.swap(out);
}
void round_corners(RawImage& img, float radius_px) {
    float rad = radius_px >= 0.f ? radius_px : (img.w >= 640 ? 0.f : std::clamp(float(std::min(img.w, img.h)) * 0.052f, 6.0f, 14.0f));
    if (rad <= 0.35f || !img.ok()) return;
    const float w = float(img.w), h = float(img.h), r = std::min(rad + 1.25f, std::min(w, h) * 0.5f);
    if (r <= 0.35f) return;
    // Match aino::Theme::corner_smoothing (0.6) Apple continuous squircle with 4x supersampling.
    float s = std::min(0.6f, std::max(0.f, std::min(w, h) * 0.5f / r - 1.f));
    const float d2r = 3.14159265f / 180.f, p = (1.f + s) * r;
    const float am = 90.f * (1.f - s) * d2r, alpha = 45.f * s * d2r;
    const float c = r * std::tan(alpha * 0.5f) * std::cos(alpha), d = c * std::tan(alpha);
    const float b = (p - std::sin(am * 0.5f) * r * 1.41421356f - c - d) / 3.f, a = 2.f * b;
    const bool smooth = s > 0.001f && b >= 0.f && c >= 0.f && d >= 0.f;
    const float th1 = -(45.f + 45.f * (1.f - s)) * d2r, th2 = -(45.f - 45.f * (1.f - s)) * d2r;
    const float v1 = r + r * std::sin(th1), v2 = r + r * std::sin(th2);
    const float p1x = -r + r * std::cos(th1), p2x = -r + r * std::cos(th2);
    auto corner_dx = [&](float v) -> float {
        if (v <= 0.f) return smooth ? p : r;
        if (!smooth) return v >= r ? 0.f : r - std::sqrt(std::max(0.f, r * r - (r - v) * (r - v)));
        if (v >= p) return 0.f;
        if (v <= v1) {
            float t = std::cbrt(std::max(v / std::max(v1, 1e-6f), 0.f)), m = 1.f - t;
            return -(m*m*m*(-p) + 3*m*m*t*(-p+a) + 3*m*t*t*(-p+a+b) + t*t*t*p1x);
        }
        if (v <= v2) return r - std::sqrt(std::max(0.f, r * r - (v - r) * (v - r)));
        float lo = 0.f, hi = 1.f;
        for (int i = 0; i < 14; ++i) {
            float t = (lo + hi) * 0.5f, m = 1.f - t;
            if (m*m*m*v2 + 3*m*m*t*(v2+c) + 3*m*t*t*(v2+c+b) + t*t*t*p < v) lo = t; else hi = t;
        }
        float t = (lo + hi) * 0.5f, m = 1.f - t;
        return -(m*m*m*p2x + 3*m*m*t*(p2x+d) + 3*m*t*t*(p2x+d));
    };
    const int band = std::min(img.h, int(std::ceil(smooth ? p : r)) + 2);
    auto mask_row = [&](int y) {
        float ls[4], rs[4], max_l = 0.f, min_r = w;
        for (int k = 0; k < 4; ++k) {
            float sy = float(y) + (float(k) + 0.5f) * 0.25f, v = std::min(sy, h - sy), dx = corner_dx(v);
            ls[k] = dx; rs[k] = w - dx; max_l = std::max(max_l, ls[k]); min_r = std::min(min_r, rs[k]);
        }
        int xl = std::min(img.w, int(std::ceil(max_l))), xr = std::max(xl, int(std::floor(min_r)));
        auto apply = [&](int x) {
            float cov = 0.f;
            for (int k = 0; k < 4; ++k) if (rs[k] > ls[k]) cov += std::clamp(std::min(float(x + 1), rs[k]) - std::max(float(x), ls[k]), 0.f, 1.f);
            auto& alpha_px = img.rgba[(size_t(y) * img.w + x) * 4 + 3];
            alpha_px = uint8_t(std::clamp(float(alpha_px) * (cov * 0.25f) + 0.5f, 0.f, 255.f));
        };
        for (int x = 0; x < xl; ++x) apply(x);
        for (int x = xr; x < img.w; ++x) apply(x);
    };
    for (int y = 0; y < band; ++y) mask_row(y);
    for (int y = std::max(band, img.h - band); y < img.h; ++y) mask_row(y);
}
template<class T> struct Lru {
    struct Entry { T value; size_t bytes; };
    using List = std::list<std::pair<std::string, Entry>>;
    List order;
    std::unordered_map<std::string, typename List::iterator> index;
    size_t bytes = 0, limit = 140, budget = size_t(-1);
    std::function<void(const std::string&)> on_evict;
    T* get(const std::string& key) {
        auto it = index.find(key); if (it == index.end()) return nullptr;
        order.splice(order.begin(), order, it->second); return &it->second->second.value;
    }
    void erase(const std::string& key) {
        auto it = index.find(key); if (it == index.end()) return;
        bytes -= it->second->second.bytes; order.erase(it->second); index.erase(it);
    }
    void trim() {
        while (index.size() > limit || bytes > budget) { const auto& key = order.back().first; if (on_evict) on_evict(key); erase(key); }
    }
    void put(const std::string& key, T value, size_t size = 0) {
        erase(key); order.push_front({key, {std::move(value), size}}); index[key] = order.begin(); bytes += size; trim();
    }
    void clear() { order.clear(); index.clear(); bytes = 0; }
};
struct Query {
    std::string key, alias, year, short_name, short_key;
    std::vector<std::string> words;
    explicit Query(const Vod& v) : key(name_key(v.name)), alias(name_key(v.sub)), year(year4(v.year)), short_name(v.name) {
        for (const char* sep : {"：", ":", " ", "（", "("}) {
            auto pos = short_name.find(sep); if (pos != std::string::npos && pos >= 6) { short_name = trim(short_name.substr(0, pos)); break; }
        }
        short_key = name_key(short_name); words.push_back(v.name);
        if (short_name != v.name) words.push_back(short_name);
        if (!v.sub.empty() && v.sub != v.name && v.sub != short_name) words.push_back(v.sub);
    }
    int score(const Vod& v) const {
        std::string k = name_key(v.name), y = year4(v.year);
        bool exact = k == key || (!alias.empty() && k == alias);
        if (!exact && (k.size() > key.size()+14 || (k.find(key) == std::string::npos && (short_key.size() < 4 || k.find(short_key) == std::string::npos)))) return -1;
        bool qualified = exact && (year.empty() || y.empty() || y == year);
        int bonus = year.empty() || y.empty() ? 0 : year == y ? 4 : std::abs(std::atoi(year.c_str())-std::atoi(y.c_str())) <= 1 ? 1 : -3;
        return (qualified ? 100 : exact ? 6 : 2) + bonus + (v.has_pic() ? 1 : 0);
    }
};
void merge_detail(Vod& full, const Vod& seed, bool editorial) {
    if (editorial || full.pic.empty()) full.pic = seed.pic.empty() ? full.pic : seed.pic;
    if (full.backdrop.empty()) full.backdrop = seed.backdrop;
    if (full.douban_id.empty()) full.douban_id = seed.douban_id;
    if (full.content.empty()) full.content = seed.content;
    if (full.type_name.empty()) full.type_name = seed.type_name;
    if (full.year.empty()) full.year = seed.year;
    if (editorial) full.name = seed.name;
    if ((editorial || full.score <= 0.05) && seed.score > 0.05) full.score = seed.score;
    full.alt_sources = seed.alt_sources;
}
struct Cand { std::string route, ep, url; int rank; };
std::vector<Cand> build_cands(const Vod& v, int route, int ep, std::string wanted) {
    std::vector<Cand> out; if (v.routes.empty()) return out;
    route = std::clamp(route, 0, int(v.routes.size())-1); ep = std::max(ep, 0);
    const auto& first = v.routes[route].eps;
    if (wanted.empty() && !first.empty()) wanted = first[std::min(ep, int(first.size())-1)].name;
    for (size_t n = 0; n < v.routes.size(); ++n) {
        const auto& r = v.routes[(route+n)%v.routes.size()]; int index = ep;
        for (size_t j = 0; j < r.eps.size(); ++j) if (r.eps[j].name == wanted) { index = int(j); break; }
        if (index >= int(r.eps.size())) continue;
        const auto& e = r.eps[index]; auto name = lower_ascii(r.name);
        int rank = (e.url.find(".m3u8") != std::string::npos ? 4 : 0) + (name.find("m3u8") != std::string::npos ? 2 : 0) - (name.find("yun") != std::string::npos ? 1 : 0);
        out.push_back({r.name, e.name, e.url, rank});
    }
    std::stable_sort(out.begin(), out.end(), [](const Cand& a, const Cand& b) { return a.rank > b.rank; }); return out;
}
} // namespace

struct PosterCache::State {
    using Bytes = std::shared_ptr<std::vector<uint8_t>>;
    template<class T> struct Cached { T value; Clock::time_point time = Clock::now(); };
    struct Pending { std::string url, key; int w, h; float radius; unsigned epoch; };
    std::mutex mu, disk_mu;
    WorkerPool pool{5};
    std::atomic<bool> stopping{false};
    std::once_flag shutdown_once;
    unsigned epoch = 0;
    Lru<Cached<std::shared_ptr<aino::Image>>> images;
    Lru<Cached<Bytes>> raw;
    Lru<size_t> disk;
    std::unordered_map<std::string, std::vector<Pending>> flights;
    std::unordered_set<std::string> pending;
    std::function<void()> waker;
    std::string directory;
    PosterCache::Metrics metrics;
    State() {
        raw.limit = 96; raw.budget = 24*1024*1024; disk.limit = 4096; disk.budget = 64*1024*1024;
        disk.on_evict = [this](const std::string& key) { std::error_code ec; fs::remove(fs::u8path(directory+'/'+key), ec); };
    }
    std::string disk_name(const std::string& url) {
        uint64_t hash = 14695981039346656037ull;
        for (unsigned char c : url) { hash ^= c; hash *= 1099511628211ull; }
        char b[32]; std::snprintf(b, sizeof b, "%016llx.bin", static_cast<unsigned long long>(hash)); return b;
    }
    Bytes disk_io(const std::string& url, Bytes bytes = {}) {
        std::lock_guard<std::mutex> lk(disk_mu); std::error_code ec;
        if (directory.empty()) {
            directory = data_dir() + "/poster_cache"; fs::create_directories(fs::u8path(directory), ec);
            std::map<fs::file_time_type, std::vector<std::pair<std::string, size_t>>> entries;
            for (fs::directory_iterator it(fs::u8path(directory), ec), end; !ec && it != end; it.increment(ec)) {
                if (it->path().extension() != ".bin") continue;
                auto size = it->file_size(ec); if (ec) break;
                entries[it->last_write_time(ec)].push_back({it->path().filename().u8string(), size});
            }
            for (auto& group : entries) for (auto& e : group.second) disk.put(e.first, e.second, e.second);
        }
        const std::string key = disk_name(url), name = directory + '/' + key, prefix = url + '\n';
        Bytes result;
        if (bytes) {
            if (bytes->size()+prefix.size() <= disk.budget && atomic_write(name, prefix + std::string(bytes->begin(), bytes->end())))
                disk.put(key, bytes->size()+prefix.size(), bytes->size()+prefix.size());
        } else if (disk.get(key)) {
            std::string text = read_file(name);
            if (text.compare(0, prefix.size(), prefix) == 0 && text.size() > prefix.size())
                result = std::make_shared<std::vector<uint8_t>>(text.begin() + prefix.size(), text.end());
            fs::last_write_time(fs::u8path(name), fs::file_time_type::clock::now(), ec);
        }
        return result;
    }
    void render(Pending p, Bytes bytes) {
        if (stopping) return;
        RawImage raw_image; std::shared_ptr<aino::Image> image;
        const auto decode_start = Clock::now();
        const bool decoded = bytes && decode_image(*bytes, p.w, raw_image) && raw_image.ok();
        const auto transform_start = Clock::now();
        const uint64_t decoded_pixels = uint64_t(raw_image.w) * raw_image.h;
        if (decoded) {
            resize_poster(raw_image, p.w, p.h); round_corners(raw_image, p.radius);
            image = std::make_shared<aino::Image>(); image->width = p.w; image->height = p.h;
            image->pixels = std::move(raw_image.rgba);
        }
        const auto transform_end = Clock::now();
        std::function<void()> notify; bool invalid = false;
        { std::lock_guard<std::mutex> lk(mu);
          if (stopping || p.epoch != epoch) return;
          ++metrics.completed;
          metrics.decode_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(transform_start-decode_start).count());
          metrics.transform_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(transform_end-transform_start).count());
          metrics.decoded_pixels += decoded_pixels;
          auto* encoded = raw.get(p.url); if (bytes && !image && encoded && encoded->value == bytes) { raw.put(p.url, {nullptr}); invalid = true; }
          pending.erase(p.key); images.put(p.key, {image}); notify = waker; }
        if (invalid) {
            std::lock_guard<std::mutex> lk(disk_mu); std::error_code ec; auto key = disk_name(p.url);
            disk.erase(key); fs::remove(fs::u8path(directory+'/'+key), ec);
        }
        if (notify) notify();
    }
    void download(std::string url) {
        if (stopping) return;
        Bytes bytes = disk_io(url);
        if (!bytes) {
            auto fetched = std::make_shared<std::vector<uint8_t>>();
            std::vector<std::string> refs;
            if (url.find("doubanio.com") != std::string::npos) refs = {"https://movie.douban.com/", "https://m.douban.com/"};
            auto scheme = url.find("://"), end = url.find('/', scheme == std::string::npos ? 0 : scheme+3);
            if (scheme != std::string::npos) refs.push_back(url.substr(0, end) + '/');
            refs.emplace_back();
            for (const auto& ref : refs) {
                if (stopping) return;
                fetched->clear();
                if (http_get_bytes(url, *fetched, 12000, ref)) { bytes = fetched; break; }
            }
            if (bytes && !stopping) disk_io(url, bytes);
        }
        std::lock_guard<std::mutex> lk(mu);
        if (stopping) return;
        raw.put(url, {bytes}, bytes ? bytes->size() : 0);
        auto waiters = std::move(flights[url]); flights.erase(url);
        for (auto& p : waiters) if (p.epoch == epoch) pool.post([this, p, bytes] { render(p, bytes); });
    }
};
PosterCache::PosterCache() : state_(std::make_unique<State>()) {}
PosterCache::~PosterCache() { shutdown(); }
void PosterCache::shutdown() {
    auto& s = *state_;
    std::call_once(s.shutdown_once, [&] { s.stopping = true; s.pool.shutdown(); std::lock_guard<std::mutex> lk(s.mu); s.waker = {}; });
}
std::shared_ptr<aino::Image> PosterCache::get(const std::string& url, int w, int h, float radius_px) {
    auto& s = *state_; if (url.empty() || w <= 0 || h <= 0 || w > 8192 || h > 8192 || s.stopping) return {};
    const int rkey = radius_px < 0.f ? -1 : int(std::lround(radius_px * 2.f));
    std::string key = url + '#' + std::to_string(w) + 'x' + std::to_string(h) + '@' + std::to_string(rkey);
    std::lock_guard<std::mutex> lk(s.mu);
    ++s.metrics.requests;
    if (auto* hit = s.images.get(key)) {
        if (hit->value || Clock::now() - hit->time < std::chrono::seconds(45)) { ++s.metrics.hits; return hit->value; }
        s.images.erase(key);
    }
    if (s.pending.size() >= 256 || !s.pending.insert(key).second) return {};
    ++s.metrics.submitted;
    State::Pending p{url, key, w, h, radius_px, s.epoch};
    if (auto* hit = s.raw.get(url)) {
        if (hit->value || Clock::now() - hit->time < std::chrono::seconds(45)) {
            auto bytes = hit->value; s.pool.post([&s, p, bytes] { s.render(p, bytes); }); return {};
        }
        s.raw.erase(url);
    }
    auto& waiters = s.flights[url]; waiters.push_back(p);
    if (waiters.size() == 1) s.pool.post([&s, url] { s.download(url); });
    return {};
}
void PosterCache::clear() { auto& s = *state_; std::lock_guard<std::mutex> lk(s.mu);
    ++s.epoch; s.images.clear(); s.raw.clear(); s.pending.clear();
}
int PosterCache::count() const { std::lock_guard<std::mutex> lk(state_->mu); return int(state_->images.index.size()); }
PosterCache::Metrics PosterCache::metrics() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    auto result = state_->metrics;
    result.pending = state_->pending.size();
    // Count decoded buffers; compressed cache storage is tracked separately.
    for (const auto& row : state_->images.order) if (row.second.value.value)
        result.resident_bytes += row.second.value.value->pixels.size();
    return result;
}
void PosterCache::set_waker(std::function<void()> w) { std::lock_guard<std::mutex> lk(state_->mu); state_->waker = std::move(w); }
void PosterCache::set_limit(int n) { std::lock_guard<std::mutex> lk(state_->mu); state_->images.limit = size_t(std::max(1, n)); state_->images.trim(); }
App::App() : pool_(std::make_unique<WorkerPool>(9, true)), saves_(std::make_unique<WorkerPool>(1)), quality_pool_(std::make_unique<WorkerPool>(2)) {}
App::~App() { shutdown(); }
void App::shutdown() {
    std::call_once(shutdown_once_, [this] {
        stopping_ = true;
        platform_set_io_cancelled(true);
        { Lock lk(mu); waker = {}; ++detail_gen_; ++search_gen_; ++play_gen_; ++cloud_gen_; ++cloud_test_gen_; ++cloud_qr_gen_; ++kazumi_gen_; }
        { std::lock_guard<std::mutex> lk(proxy_mu_); proxy_.shutdown(); }
        pool_->stop(); quality_pool_->stop(); posters.shutdown(); quality_pool_->shutdown(); pool_->shutdown(); saves_->shutdown(true);
    });
}
void App::async(std::function<void()> job, bool priority) {
    if (!is_stopping()) pool_->post([this, job = std::move(job)] { if (!is_stopping()) job(); }, priority);
}
void App::persist(const char* name, std::string text) {
    saves_->post([this, name = std::string(name), text = std::move(text)] {
        if (!atomic_write(path(name.c_str()), text, true)) { Lock lk(mu); toast_now("保存失败，原文件已保留"); wake(); }
    });
}
void App::boot() {
    platform_set_io_cancelled(false);
    JVal cfg, fv, hv, cv, kv;
    if (!valid_json(read_file(path("config.json")), cfg)) cfg = {};
    if (!valid_json(read_file(path("favs.json")), fv)) fv = {};
    if (!valid_json(read_file(path("hist.json")), hv)) hv = {};
    if (!valid_json(read_file(path("cloud.json")), cv)) cv = {};
    if (!valid_json(read_file(path("kazumi.json")), kv)) kv = {};
    Lock lk(mu); if (is_stopping()) return;
    theme_mode = cfg.i("ui_v") >= 4 ? cfg.i("theme", 1) : 1;
    ad_filter = cfg.i("ad_filter", 1) != 0; hide_commentary = cfg.i("hide_commentary", 1) != 0;
    auto_online_feeds = cfg.i("auto_online_feeds") != 0; play_speed = float(cfg.n("play_speed", 1));
    if (!std::isfinite(play_speed) || play_speed < 0.5f || play_speed > 3) play_speed = 1;
    player_path = cfg.s("player"); source_idx = cfg.i("source_idx");
    feed_time = static_cast<long long>(cfg.n("feed_time")); source_catalog_version = cfg.i("source_catalog_version");
    feed_count = cfg.i("feed_count"); feed_dup = cfg.i("feed_dup"); feeds.clear(); sources.clear();
    if (const auto* a = cfg.find("feeds")) for (const auto& f : a->list())
        if (f.t == JVal::T::Str && remote(trim(f.str))) feeds.push_back({trim(f.str), {}, 0, false});
    if (feeds.empty() && remote(cfg.s("feed"))) feeds.push_back({cfg.s("feed"), {}, 0, false});
    if (const auto* a = cfg.find("sources")) for (const auto& row : a->list()) {
        Source s = source_of(row.s("key"), row.s("name"), row.s("api"));
        s.enabled = row.i("enabled", 1) != 0; s.play_ok = row.i("play_ok"); s.play_fail = row.i("play_fail");
        if (!s.key.empty() && !s.api.empty() && !is_adult_source(s.name, s.api)) sources.push_back(std::move(s));
    }
    bool migrate = source_catalog_version < 1;
    if (migrate) { source_idx = 0; feed_time = feed_count = feed_dup = 0; feeds.clear(); auto_online_feeds = true; }
    if (!auto_online_feeds && sources.size() > 14)
        sources.erase(std::remove_if(sources.begin(), sources.end(), [](const Source& s) { return !starts_with(s.key, "u"); }), sources.end());
    if (sources.empty() || (!auto_online_feeds && cfg.find("sources") && cfg.find("sources")->list().size() > 14))
        for (const auto& s : kSeeds) sources.push_back(source_of(s.key, s.name, s.api));
    source_idx = sources.empty() ? 0 : std::clamp(source_idx, 0, int(sources.size())-1);
    if (feeds.empty()) feeds.push_back({kDefaultCatalog, {}, 0, false});
    set_ad_filter_enabled(ad_filter); set_hide_commentary(hide_commentary); set_playback_speed(play_speed);
    std::time_t t = std::time(nullptr); std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    anime_day = (tm.tm_wday + 6) % 7; favs.clear(); hist.clear();
    for (const auto& v : fv.list()) {
        Fav f{v.s("name"), v.s("pic"), v.s("src"), v.s("id"), v.s("year"), v.s("remarks")};
        if (f.id.empty() && !f.name.empty()) f.id = "title:" + name_key(f.name);
        if (!f.id.empty()) favs.push_back(std::move(f));
    }
    for (const auto& v : hv.list()) {
        Hist h{v.s("name"), v.s("src"), v.s("id"), v.s("pic"), v.s("route"), v.s("ep"), v.s("url"), static_cast<long long>(v.n("ts"))};
        if (starts_with(h.src, "cloud:")) h.url.clear();
        if (!h.id.empty()) hist.push_back(std::move(h));
    }
    cloud_accounts.clear(); cloud_crumbs.clear(); cloud_entries.clear(); ++cloud_revision;
    for (const auto& row : cv.list()) {
        CloudAccount acc; acc.id = row.s("id"); acc.name = row.s("name"); acc.kind = drive_kind_from_id(row.s("kind"));
        acc.url = row.s("url"); acc.user = row.s("user"); acc.secret = row.s("secret"); acc.extra = row.s("extra"); acc.root_id = row.s("root_id");
        if (!acc.id.empty() && std::none_of(cloud_accounts.begin(), cloud_accounts.end(), [&](const CloudAccount& a) { return a.id == acc.id; }))
            cloud_accounts.push_back(std::move(acc));
    }
    cloud_idx = 0; kazumi_rules = kazumi_builtin_rules();
    for (const auto& row : kv.list()) {
        auto it = std::find_if(kazumi_rules.begin(), kazumi_rules.end(), [&](const KazumiRule& r) { return r.key == row.s("key"); });
        if (it != kazumi_rules.end()) { it->enabled = row.i("enabled", 1) != 0; continue; }
        KazumiRule rule; std::string err;
        if (kazumi_parse_rule(row.s("raw_json"), rule, err) && !rule.key.empty() &&
            std::none_of(kazumi_rules.begin(), kazumi_rules.end(), [&](const KazumiRule& r) { return r.key == rule.key; })) {
            rule.builtin = false; rule.enabled = row.i("enabled", 1) != 0; kazumi_rules.push_back(std::move(rule));
        }
    }
    posters.set_waker([this] { wake(); }); posters.set_limit(140); refresh_detected_player(); check_sources(false);
    for (int i = 0; i < kShelfCount; ++i) load_shelf(i, true);
    load_anime_calendar(false);
    if (migrate || (auto_online_feeds && timestamp() - feed_time > 12*3600)) update_source_catalog(true);
}
void App::save_config() {
    Lock lk(mu);
    persist("config.json", object({{"ui_v", "4"}, {"theme", std::to_string(theme_mode)},
        {"ad_filter", ad_filter ? "1" : "0"}, {"hide_commentary", hide_commentary ? "1" : "0"},
        {"auto_online_feeds", auto_online_feeds ? "1" : "0"}, {"play_speed", JVal::num_to_str(play_speed)},
        {"player", json_string(player_path)}, {"source_idx", std::to_string(source_idx)}, {"feed_time", std::to_string(feed_time)},
        {"feed_count", std::to_string(feed_count)}, {"feed_dup", std::to_string(feed_dup)},
        {"source_catalog_version", std::to_string(source_catalog_version)}, {"feeds", array(feeds, [](const Feed& f) { return json_string(f.url); })},
        {"sources", array(sources, [](const Source& s) { return object({{"key", json_string(s.key)}, {"name", json_string(s.name)},
            {"api", json_string(s.api)}, {"enabled", s.enabled ? "1" : "0"}, {"play_ok", std::to_string(s.play_ok)}, {"play_fail", std::to_string(s.play_fail)}}); })}}));
}
void App::save_library() {
    Lock lk(mu);
    persist("favs.json", array(favs, [](const Fav& v) { return object({{"name", json_string(v.name)}, {"pic", json_string(v.pic)},
        {"src", json_string(v.src)}, {"id", json_string(v.id)}, {"year", json_string(v.year)}, {"remarks", json_string(v.remarks)}}); }));
    persist("hist.json", array(hist, [](const Hist& v) { return object({{"name", json_string(v.name)}, {"src", json_string(v.src)},
        {"id", json_string(v.id)}, {"pic", json_string(v.pic)}, {"route", json_string(v.route)}, {"ep", json_string(v.ep)},
        {"url", json_string(starts_with(v.src, "cloud:") ? "" : v.url)}, {"ts", std::to_string(v.ts)}}); }));
}
void App::save_cloud() {
    persist("cloud.json", array(cloud_accounts, [](const CloudAccount& a) {
        return object({{"id", json_string(a.id)}, {"name", json_string(a.name)}, {"kind", json_string(drive_meta(a.kind).id)},
            {"url", json_string(a.url)}, {"user", json_string(a.user)}, {"secret", json_string(a.secret)},
            {"extra", json_string(a.extra)}, {"root_id", json_string(a.root_id)}});
    }));
}
void App::cloud_select(int idx) {
    Lock lk(mu); if (is_stopping() || idx < 0 || idx >= int(cloud_accounts.size())) return;
    cloud_idx = idx; cloud_crumbs = {{cloud_accounts[idx].root_id, "根目录"}};
    cloud_entries.clear(); ++cloud_revision; cloud_load(false);
}
void App::cloud_open_folder(const std::string& folder_id, const std::string& name, int crumb_idx) {
    Lock lk(mu); if (is_stopping() || cloud_idx < 0 || cloud_idx >= int(cloud_accounts.size())) return;
    const CloudCrumb crumb{folder_id, name}; // Arguments may refer into the breadcrumb vector.
    if (crumb_idx >= 0) {
        if (crumb_idx >= int(cloud_crumbs.size())) return;
        cloud_crumbs.resize(size_t(crumb_idx)+1);
    } else cloud_crumbs.push_back(crumb);
    cloud_entries.clear(); ++cloud_revision; cloud_load(false);
}
void App::cloud_refresh() { Lock lk(mu); cloud_load(true); }
void App::cloud_load(bool force) {
    if (is_stopping() || cloud_idx < 0 || cloud_idx >= int(cloud_accounts.size())) return;
    const auto acc = cloud_accounts[cloud_idx];
    if (cloud_crumbs.empty()) cloud_crumbs.push_back({acc.root_id, "根目录"});
    const auto folder = cloud_crumbs.back().id; const int gen = ++cloud_gen_;
    cloud_busy = true; cloud_note = "正在读取目录…";
    async([this, acc, folder, force, gen] {
        auto result = cloud_list(acc, folder, force);
        Lock g(mu); if (is_stopping() || gen != cloud_gen_) return;
        cloud_busy = false;
        if (result.ok()) {
            cloud_entries = std::move(result.entries); ++cloud_revision;
            if (!result.folder_id.empty()) cloud_crumbs.back().id = result.folder_id;
            cloud_note.clear();
        } else cloud_note = cloud_error(result.err);
        wake();
    }, true); wake();
}
void App::cloud_reset_test() {
    Lock lk(mu); ++cloud_test_gen_; cloud_testing = cloud_test_ok = false; cloud_test_note.clear();
}
void App::cloud_test_draft(CloudAccount draft) {
    Lock lk(mu); if (is_stopping()) return;
    cloud_reset_test(); const int gen = cloud_test_gen_; cloud_testing = true; cloud_test_note = "正在测试连接…";
    draft.id = account_id();
    async([this, draft, gen] {
        int count = 0; std::string err; const bool ok = cloud_test(draft, count, err); cloud_clear_cache(draft.id);
        Lock g(mu); if (is_stopping() || gen != cloud_test_gen_) return;
        cloud_testing = false; cloud_test_ok = ok;
        cloud_test_note = ok ? "连接成功 · 已读取 "+std::to_string(count)+" 项" : cloud_error(err); wake();
    }, true); wake();
}
void App::cloud_quick_connect(CloudAccount draft) {
    Lock lk(mu); if (is_stopping()) return;
    cloud_normalize_account(draft); cloud_qr_cancel(); cloud_reset_test();
    const int gen = cloud_test_gen_; cloud_testing = true; cloud_test_note = "正在连接…";
    if (draft.id.empty()) draft.id = account_id();
    async([this, draft = std::move(draft), gen]() mutable {
        auto active = [&] { Lock g(mu); return !is_stopping() && gen == cloud_test_gen_; };
        if (!active()) return;
        auto r = cloud_list(draft, draft.root_id, true);
        int count = r.ok() ? int(r.entries.size()) : 0; std::string err = r.err; bool ok = r.ok();
        // Append common endpoints before a query, preserving explicit /dav or /webdav URLs.
        const auto suffix = draft.url.find_first_of("?#");
        std::string base = draft.url.substr(0, suffix);
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (!ok && draft.kind == DriveKind::WebDav && !base.empty() &&
            !ends_with(lower_ascii(base), "/dav") && !ends_with(lower_ascii(base), "/webdav")) {
            const auto query = suffix == std::string::npos ? "" : draft.url.substr(suffix);
            for (const char* path : {"/dav/", "/webdav/"}) {
                if (!active()) return;
                draft.url = base + path + query; draft.root_id.clear();
                r = cloud_list(draft, "", true);
                if (r.ok()) { ok = true; count = int(r.entries.size()); err.clear(); break; }
            }
        }
        Lock g(mu); if (!active()) return;
        cloud_testing = false; cloud_test_ok = ok;
        if (ok) {
            const auto saved = cloud_connected_seq;
            cloud_save_account(std::move(draft));
            if (saved != cloud_connected_seq) {
                cloud_test_ok = true; toast_now("已连接 · 读取到 " + std::to_string(count) + " 项");
            }
        } else cloud_test_note = cloud_error(err);
        wake();
    }, true); wake();
}
void App::cloud_scan_local() {
    Lock lk(mu); if (is_stopping() || cloud_scanning) return;
    cloud_scanning = true;
    async([this] {
        auto hits = cloud_discover_local_webdav();
        Lock g(mu); if (is_stopping()) return;
        cloud_local_hits = std::move(hits); cloud_scanning = false; wake();
    }); wake();
}
void App::cloud_qr_cancel() {
    Lock lk(mu); ++cloud_qr_gen_;
    cloud_qr_active = cloud_qr_loading = false; cloud_qr_matrix = {}; cloud_qr_note.clear();
}
void App::cloud_qr_begin(DriveKind kind) {
    Lock lk(mu); if (is_stopping() || !cloud_qr_supported(kind)) return;
    cloud_reset_test(); const int gen = ++cloud_qr_gen_;
    cloud_qr_active = cloud_qr_loading = true; cloud_qr_kind = kind; cloud_qr_matrix = {};
    cloud_qr_note = "正在生成二维码…";
    const auto deadline = Clock::now() + std::chrono::seconds(180);
    // Expiry also invalidates a slow in-flight request; timer threads never perform HTTP.
    pool_->at(deadline, [this, gen] {
        Lock g(mu); if (is_stopping() || gen != cloud_qr_gen_) return;
        ++cloud_qr_gen_; cloud_qr_loading = false; cloud_qr_matrix = {};
        cloud_qr_note = "二维码已过期，请刷新二维码"; wake();
    });
    async([this, kind, gen, deadline] {
        { Lock g(mu); if (is_stopping() || gen != cloud_qr_gen_) return; }
        auto session = std::make_shared<CloudQrSession>(); std::string err;
        const bool ok = cloud_qr_start(kind, *session, err);
        Lock g(mu); if (is_stopping() || gen != cloud_qr_gen_) return;
        cloud_qr_loading = false;
        if (!ok || !session->qr.ok()) {
            ++cloud_qr_gen_; cloud_qr_note = "二维码获取失败，请改用粘贴登录";
        } else {
            cloud_qr_matrix = session->qr;
            cloud_qr_note = "请用" + std::string(drive_meta(kind).name) + " App 扫码登录";
            cloud_qr_schedule(std::move(session), gen, deadline);
        }
        wake();
    }, true); wake();
}
void App::cloud_qr_schedule(std::shared_ptr<CloudQrSession> session, int gen, Clock::time_point deadline) {
    const auto next = Clock::now() + std::chrono::milliseconds(std::max(250, session->poll_interval_ms));
    if (next >= deadline) return;
    pool_->at(next, [this, session, gen, deadline] {
        Lock lk(mu); if (is_stopping() || gen != cloud_qr_gen_ || Clock::now() >= deadline) return;
        async([this, session, gen, deadline] {
            { Lock g(mu); if (is_stopping() || gen != cloud_qr_gen_ || Clock::now() >= deadline) return; }
            CloudAccount account; std::string note;
            const auto state = cloud_qr_poll(*session, account, note);
            Lock g(mu); if (is_stopping() || gen != cloud_qr_gen_ || Clock::now() >= deadline) return;
            if (state == QrPollState::Confirmed) {
                const auto saved = cloud_connected_seq;
                cloud_qr_cancel(); cloud_save_account(std::move(account));
                if (saved != cloud_connected_seq) toast_now("扫码登录成功！");
                else { cloud_qr_active = true; cloud_qr_note = "扫码凭据无效，请刷新二维码或改用粘贴登录"; }
                wake();
            } else if (state == QrPollState::Waiting || state == QrPollState::Scanned) {
                if (state == QrPollState::Scanned && cloud_qr_note != "已扫码，请在手机上点击确认…") {
                    cloud_qr_note = "已扫码，请在手机上点击确认…"; wake();
                }
                cloud_qr_schedule(session, gen, deadline);
            } else {
                ++cloud_qr_gen_; cloud_qr_matrix = {};
                cloud_qr_note = state == QrPollState::Expired ? "二维码已过期，请刷新二维码" : "扫码登录失败，请刷新二维码或改用粘贴登录";
                wake();
            }
        }, true);
    });
}
void App::cloud_save_account(CloudAccount acc) {
    Lock lk(mu); if (is_stopping()) return;
    cloud_normalize_account(acc);
    const auto& meta = drive_meta(acc.kind);
    const bool app_credentials = acc.kind == DriveKind::Pan123 && !trim(acc.user).empty() && !trim(acc.extra).empty();
    if ((acc.kind == DriveKind::WebDav && acc.url.empty()) ||
        (acc.kind != DriveKind::WebDav && trim(acc.secret).empty() && !app_credentials)) {
        cloud_reset_test(); cloud_test_note = "请填写地址或授权凭据后再保存"; wake(); return;
    }
    if (acc.id.empty()) acc.id = account_id();
    if (acc.name.empty()) acc.name = meta.name;
    auto it = std::find_if(cloud_accounts.begin(), cloud_accounts.end(), [&](const CloudAccount& a) { return a.id == acc.id; });
    int idx = int(it-cloud_accounts.begin());
    if (it == cloud_accounts.end()) cloud_accounts.push_back(std::move(acc));
    else { cloud_clear_cache(acc.id); *it = std::move(acc); }
    cloud_qr_cancel(); cloud_reset_test(); save_cloud(); cloud_select(idx); ++cloud_connected_seq;
}
void App::cloud_remove_account(int idx) {
    Lock lk(mu); if (is_stopping() || idx < 0 || idx >= int(cloud_accounts.size())) return;
    const auto removed = cloud_accounts[idx].id; cloud_clear_cache(removed);
    if (cloud_play_account_ == removed && play_busy) { ++play_gen_; play_busy = false; play_note.clear(); }
    cloud_accounts.erase(cloud_accounts.begin()+idx); save_cloud();
    if (idx == cloud_idx || cloud_accounts.empty()) {
        ++cloud_gen_; cloud_busy = false; cloud_note.clear(); cloud_entries.clear(); cloud_crumbs.clear(); ++cloud_revision;
        cloud_idx = std::min(idx, std::max(0, int(cloud_accounts.size())-1));
        if (!cloud_accounts.empty()) cloud_select(cloud_idx);
    } else if (idx < cloud_idx) --cloud_idx;
    wake();
}
void App::cloud_play(const CloudEntry& entry) {
    Lock lk(mu); if (is_stopping() || entry.is_dir || cloud_idx < 0 || cloud_idx >= int(cloud_accounts.size())) return;
    if (play_busy) { toast_now("上一条还在解析，稍等一下"); return; }
    const auto acc = cloud_accounts[cloud_idx]; const auto player = player_path;
    const bool same_folder = !cloud_crumbs.empty() && entry.parent_id == cloud_crumbs.back().id && !cloud_busy && cloud_note.empty();
    auto siblings = same_folder ? cloud_entries : std::vector<CloudEntry>{};
    const int gen = ++play_gen_; cloud_play_account_ = acc.id; play_busy = true; play_note = "正在准备网盘影片…";
    async([this, acc, entry, player, siblings = std::move(siblings), same_folder, gen]() mutable {
        auto fail = [&](const std::string& note) {
            Lock g(mu); if (is_stopping() || gen != play_gen_) return;
            play_busy = false; play_note = note; toast_now(note); wake();
        };
        CloudEntry file = entry;
        if (!same_folder) { auto list = cloud_list(acc, entry.parent_id); if (list.ok()) siblings = std::move(list.entries); }
        for (const auto& e : siblings) if (e.id == file.id) { file = e; break; }
        ProxyTarget target; std::string err;
        if (!cloud_resolve(acc, file, target, err)) { fail(cloud_error(err)); return; }
        if (is_stopping()) return;
        std::string sub_path;
        if (const auto* sub = cloud_find_subtitle(file, siblings)) sub_path = cloud_fetch_subtitle_file(acc, *sub);
        if (!target.refresh) target.refresh = [acc, file](ProxyTarget& next, std::string& error) { return cloud_resolve(acc, file, next, error); };
        if (target.filename.empty()) target.filename = file.name;
        { Lock g(mu); if (is_stopping() || gen != play_gen_) return; }
        std::string url;
        {
            std::lock_guard<std::mutex> guard(proxy_mu_); if (is_stopping()) return;
            if (proxy_.running() || proxy_.start(&err)) url = proxy_.register_target(std::move(target));
        }
        if (url.empty()) { fail("本地播放服务启动失败，请重试"); return; }
        { Lock g(mu); if (is_stopping() || gen != play_gen_) return; }
        const auto used = launch_player(url, player, {}, sub_path);
        Lock g(mu); if (is_stopping() || gen != play_gen_) return;
        play_busy = false;
        if (used.empty()) { play_note = "未找到可用播放器，请在设置中指定"; toast_now(play_note); wake(); return; }
        Hist h{file.name, "cloud:"+acc.id, file.id, {}, file.parent_id, file.quality.empty() ? drive_meta(acc.kind).name : file.quality, "", timestamp()};
        hist.erase(std::remove_if(hist.begin(), hist.end(), [&](const Hist& old) { return old.src == h.src && old.id == h.id; }), hist.end());
        hist.insert(hist.begin(), std::move(h)); if (hist.size() > 200) hist.resize(200); save_library();
        last_ads_removed = 0; last_ads_seconds = 0;
        play_note = "已打开播放器"; toast_now(play_note); wake();
    }, true); wake();
}
void App::cloud_play_hist(const Hist& h) {
    Lock lk(mu); if (!starts_with(h.src, "cloud:")) return;
    const auto history = h; const auto id = history.src.substr(6);
    auto it = std::find_if(cloud_accounts.begin(), cloud_accounts.end(), [&](const CloudAccount& a) { return a.id == id; });
    if (it == cloud_accounts.end()) { toast_now("此网盘账号已移除，请重新添加"); wake(); return; }
    if (play_busy) { toast_now("上一条还在解析，稍等一下"); return; }
    int idx = int(it-cloud_accounts.begin()); if (idx != cloud_idx || cloud_crumbs.empty()) cloud_select(idx);
    CloudEntry entry; entry.id = history.id; entry.parent_id = history.route; entry.name = history.name; entry.is_video = true;
    cloud_play(entry);
}
void App::save_kazumi() {
    persist("kazumi.json", array(kazumi_rules, [](const KazumiRule& r) {
        return object({{"key", json_string(r.key)}, {"enabled", r.enabled ? "1" : "0"}, {"raw_json", json_string(r.builtin ? "" : r.raw_json)}});
    }));
}
void App::kazumi_toggle(int idx) {
    Lock lk(mu); if (idx < 0 || idx >= int(kazumi_rules.size()) || is_stopping()) return;
    kazumi_rules[idx].enabled = !kazumi_rules[idx].enabled; save_kazumi(); wake();
}
void App::kazumi_remove(int idx) {
    Lock lk(mu); if (idx < 0 || idx >= int(kazumi_rules.size()) || kazumi_rules[idx].builtin || is_stopping()) return;
    ++kazumi_gen_; kazumi_busy = false; kazumi_note.clear(); kazumi_rules.erase(kazumi_rules.begin()+idx); save_kazumi(); wake();
}
void App::kazumi_import(const std::string& json_or_url) {
    Lock lk(mu); if (is_stopping() || kazumi_busy || trim(json_or_url).empty()) return;
    const auto input = trim(json_or_url); const int gen = ++kazumi_gen_; kazumi_busy = true; kazumi_note = "正在导入规则…";
    async([this, input, gen] {
        std::string raw = input, err; bool fetched = true;
        if (starts_with(input, "http://") || starts_with(input, "https://")) { auto r = http_get_text(input, 12000); fetched = r.ok(); raw = std::move(r.body); }
        KazumiRule rule; bool ok = fetched && kazumi_parse_rule(raw, rule, err) && !rule.key.empty();
        Lock g(mu); if (is_stopping() || gen != kazumi_gen_) return;
        kazumi_busy = false;
        auto it = std::find_if(kazumi_rules.begin(), kazumi_rules.end(), [&](const KazumiRule& r) { return r.key == rule.key; });
        if (ok && it != kazumi_rules.end() && it->builtin) { ok = false; kazumi_note = "内置规则已存在，请使用不同的自定义规则"; }
        else if (ok) {
            rule.builtin = false; rule.raw_json = raw;
            if (it == kazumi_rules.end()) kazumi_rules.push_back(std::move(rule));
            else { rule.enabled = it->enabled; *it = std::move(rule); }
            save_kazumi(); kazumi_note = "规则已导入";
        } else kazumi_note = fetched ? "规则格式无效或 API 版本不受支持" : "规则下载失败，请检查链接和网络";
        toast_now(kazumi_note); wake();
    }, true); wake();
}
void App::kazumi_test(int idx) {
    Lock lk(mu); if (is_stopping() || kazumi_busy || idx < 0 || idx >= int(kazumi_rules.size())) return;
    const auto rule = kazumi_rules[idx]; const int gen = ++kazumi_gen_; kazumi_busy = true; kazumi_note = "正在测试 · 葬送的芙莉莲…";
    async([this, rule, gen] {
        const auto result = kazumi_search(rule, "葬送的芙莉莲"); Vod full;
        bool detail_ok = false;
        if (result.ok && !result.items.empty() && !is_stopping()) {
            auto best = result.items.begin();
            for (auto it = result.items.begin(); it != result.items.end(); ++it) if (name_key(it->name) == name_key("葬送的芙莉莲")) { best = it; break; }
            detail_ok = kazumi_detail(rule, best->id, full);
        }
        Lock g(mu); if (is_stopping() || gen != kazumi_gen_) return;
        kazumi_busy = false;
        kazumi_note = !result.ok ? "测试失败：搜索不可用" : "测试完成 · "+std::to_string(result.items.size())+" 部命中 · "+std::to_string(full.ep_count())+" 集";
        if (result.ok && !result.items.empty() && !detail_ok) kazumi_note += "（详情不可用）";
        toast_now(kazumi_note); wake();
    }, true); wake();
}
void App::go(Page p) {
    Lock lk(mu); if (p != page) { if(page==Page::Detail)reset_quality();stack.push_back(page); page = p; if (p == Page::Search && keyword.empty()) search(""); }
    if (p == Page::Cloud && cloud_crumbs.empty() && !cloud_accounts.empty()) cloud_select(cloud_idx);
}
void App::back() {
    Lock lk(mu);
    if (page == Page::Cloud && cloud_crumbs.size() > 1) {
        const int idx = int(cloud_crumbs.size())-2; const auto crumb = cloud_crumbs[idx]; cloud_open_folder(crumb.id, crumb.name, idx); return;
    }
    page = stack.empty() ? Page::Home : stack.back(); if (!stack.empty()) stack.pop_back();
    ++detail_gen_; reset_quality(); finding = detail_loading = false;
}
Source* App::current_source() {
    sources.erase(std::remove_if(sources.begin(), sources.end(), [](const Source& s) { return is_adult_source(s.name, s.api); }), sources.end());
    if (sources.empty()) return nullptr;
    source_idx = std::clamp(source_idx, 0, int(sources.size())-1); return &sources[source_idx];
}
const Source* App::current_source() const { return sources.empty() ? nullptr : &sources[std::clamp(source_idx, 0, int(sources.size())-1)]; }
std::string App::source_label(const std::string& key) const {
    Lock lk(mu);
    if (starts_with(key, "kz:")) for (const auto& r : kazumi_rules) if (r.key == key.substr(3)) return r.name;
    for (const auto& s : sources) if (s.key == key) return s.name;
    return key;
}
void App::refresh_detected_player() {
    Lock lk(mu); std::string player = player_path;
    async([this, player] { auto label = detect_player_label(player); Lock g(mu); if (player == player_path) detected_player = label; wake(); });
}
void App::load_home(bool reset) {
    Lock lk(mu); if (is_stopping() || (list_loading && !reset) || !current_source()) return;
    if (!sources[source_idx].enabled) for (size_t i = 0; i < sources.size(); ++i)
        if (sources[i].enabled) { source_idx = int(i); break; }
    Source s = sources[source_idx]; int cat = category, pg = reset ? 1 : list_page+1;
    if (!reset && ((list_pages > 0 && pg > list_pages) || now < next_more_at)) return;
    int gen = ++list_gen_; list_loading = true; status = "正在从 " + s.name + " 取数据…";
    async([this, s, cat, pg, gen, reset]() mutable {
        { Lock g(mu); if (gen != list_gen_) return; }
        VodPage p = api_list(s, cat, pg);
        if (!p.ok && reset && !is_stopping()) {
            std::vector<Source> alts;
            { Lock g(mu); if (gen != list_gen_) return;
              for (const auto& x : sources) if (x.enabled && x.alive && x.key != s.key && !x.cats.empty()) alts.push_back(x); }
            for (size_t i = 0; i < std::min<size_t>(3, alts.size()) && !is_stopping(); ++i) {
                VodPage q = api_list(alts[i], 0, 1);
                if (q.ok && !q.items.empty()) { p = std::move(q); s = alts[i]; cat = 0; break; }
            }
        }
        Lock g(mu); if (is_stopping() || gen != list_gen_) return;
        list_loading = false;
        if (!p.ok) { status = s.name + " · " + (p.err.empty() ? "无返回" : p.err); next_more_at = now+4; if (reset) items.clear(); wake(); return; }
        if (reset) items.clear();
        int added = append_unique(items, std::move(p.items), false); list_page = pg;
        list_pages = !reset && !added ? pg : std::max(1, p.pages); next_more_at = 0;
        for (size_t i = 0; i < sources.size(); ++i) if (sources[i].key == s.key) { source_idx = int(i); category = cat; break; }
        status = s.name + " · " + std::to_string(items.size()) + " 部"; wake();
    }); wake();
}
void App::load_shelf(int idx, bool reset) {
    Lock lk(mu); if (is_stopping() || idx < 0 || idx >= kShelfCount) return;
    if (!reset && (shelf_busy[idx] || !shelf_more[idx] || Clock::now() < shelf_retry_[idx])) return;
    int pg = reset ? 0 : shelf_page[idx]+1, gen = ++shelf_gen_[idx]; shelf_busy[idx] = true; shelf_note[idx].clear();
    if (reset) { shelf_page[idx] = -1; shelf_more[idx] = false; }
    async([this, idx, pg, gen] {
        { Lock g(mu); if (gen != shelf_gen_[idx]) return; }
        std::string err; auto p = douban_fetch_collection(kShelfCollections[idx], pg*21, 21, err); std::vector<Vod> rows;
        for (auto& c : p.items) rows.push_back(chart_item_to_vod(c, "douban"));
        Lock g(mu); if (is_stopping() || gen != shelf_gen_[idx]) return;
        shelf_busy[idx] = false;
        if (!err.empty()) { shelf_more[idx] = true; shelf_retry_[idx] = Clock::now()+std::chrono::seconds(4); shelf_note[idx] = "加载失败："+err; wake(); return; }
        if (pg == 0) shelves[idx].clear();
        int added = append_unique(shelves[idx], std::move(rows)); shelf_page[idx] = pg;
        shelf_more[idx] = p.more && (pg == 0 || added > 0); shelf_retry_[idx] = {};
        if (shelves[idx].empty()) shelf_note[idx] = "暂时没有影片";
        if (pg == 0 && idx <= 2) {
            std::vector<Vod> slides;
            auto take = [&](int from, int count) {
                for (const auto& v : shelves[from]) {
                    if (count <= 0 || slides.size() >= 5) break;
                    if (std::any_of(slides.begin(), slides.end(), [&](const Vod& old) { return old.name == v.name; })) continue;
                    Vod copy = v;
                    auto it = stills_.find(v.douban_id); if (it != stills_.end()) copy.backdrop = it->second;
                    slides.push_back(std::move(copy)); --count;
                }
            };
            take(0, 3); take(1, 1); take(2, 1); take(0, 5);
            hero_slides = std::move(slides); if (hero_idx >= int(hero_slides.size())) hero_idx = 0; ensure_hero_stills();
        }
        wake();
    });
}
void App::request_still(const std::string& id) {
    Lock lk(mu); if (id.empty()) return;
    auto entry = stills_.emplace(id, "");
    if (!entry.second) { if (cur.douban_id == id && cur.backdrop.empty()) cur.backdrop = entry.first->second; return; }
    async([this, id] {
        std::string url = douban_fetch_still(id); Lock g(mu); if (is_stopping()) return;
        stills_[id] = url;
        for (auto& v : hero_slides) if (v.douban_id == id) v.backdrop = url;
        for (auto& shelf : shelves) for (auto& v : shelf) if (v.douban_id == id) v.backdrop = url;
        if (cur.douban_id == id && cur.backdrop.empty()) cur.backdrop = url;
        wake();
    });
}
void App::ensure_hero_stills() { Lock lk(mu); hero_stills_started = true; for (const auto& v : hero_slides) request_still(v.douban_id); }
void App::search(const std::string& kw) {
    Lock lk(mu); keyword = trim(kw);
    if (!keyword.empty() && search_busy && keyword == search_active_) return;
    int gen = ++search_gen_; results.clear(); search_done = 0; search_busy = false; search_active_ = keyword; search_note.clear();
    if (keyword.empty() || is_stopping()) { search_total = 0; wake(); return; }
    std::vector<Source> use; for (const auto& s : sources) if (s.enabled) use.push_back(s);
    std::vector<KazumiRule> rules;
    if (channel == 3 || page == Page::Anime || cur.src == "bangumi")
        for (const auto& r : kazumi_rules) if (r.enabled) rules.push_back(r);
    search_total = int(use.size()+rules.size()); if (!search_total) { status = search_note = "没有启用的源"; wake(); return; }
    search_busy = true; std::string word = keyword; search_note = "正在 " + std::to_string(search_total) + " 个源里搜「"+word+"」…";
    for (const auto& s : use) async([this, s, gen, word] {
        { Lock g(mu); if (gen != search_gen_) return; }
        finish_search(gen, word, api_search(s, word, 1));
    }, true);
    for (const auto& r : rules) async([this, r, gen, word] {
        { Lock g(mu); if (gen != search_gen_) return; }
        finish_search(gen, word, kazumi_search(r, word));
    }, true);
    wake();
}
void App::finish_search(int gen, const std::string& word, VodPage p) {
    std::vector<Vod> snapshot;
    { Lock g(mu); if (is_stopping() || gen != search_gen_) return;
      if (p.ok) results.insert(results.end(), p.items.begin(), p.items.end());
      if (++search_done < search_total) { wake(); return; } snapshot = results; }
    struct Row { Vod v; std::string year; bool exact; };
    std::vector<Row> merged; std::unordered_map<std::string, std::vector<size_t>> groups; const std::string wanted = name_key(word);
    for (auto& v : snapshot) {
        std::string key = name_key(v.name), year = year4(v.year); size_t hit = merged.size();
        for (size_t i : groups[key]) if (year.empty() || merged[i].year.empty() || std::abs(std::atoi(year.c_str())-std::atoi(merged[i].year.c_str())) <= 1) { hit = i; break; }
        if (hit == merged.size()) { groups[key].push_back(hit); merged.push_back({std::move(v), year, key == wanted}); continue; }
        auto& row = merged[hit]; auto& dst = row.v;
        if (row.exact && starts_with(v.src, "kz:") && !starts_with(dst.src, "kz:")) std::swap(dst, v);
        dst.alt_sources += v.alt_sources;
        if (dst.pic.empty()) dst.pic = v.pic;
        if (dst.remarks.empty()) dst.remarks = v.remarks;
        dst.score = std::max(dst.score, v.score); if (dst.content.size() < v.content.size()) dst.content = v.content;
        if (row.year.empty() && !year.empty()) { row.year = year; if (dst.year.empty() || dst.year == "0") dst.year = v.year; }
    }
    std::stable_sort(merged.begin(), merged.end(), [](const Row& a, const Row& b) {
        return std::make_tuple(a.exact, a.exact && starts_with(a.v.src, "kz:"), a.v.has_pic(), a.v.alt_sources, a.v.year, a.v.score) >
               std::make_tuple(b.exact, b.exact && starts_with(b.v.src, "kz:"), b.v.has_pic(), b.v.alt_sources, b.v.year, b.v.score);
    });
    std::vector<Vod> sorted; for (auto& row : merged) sorted.push_back(std::move(row.v));
    Lock g(mu); if (is_stopping() || gen != search_gen_) return;
    results.swap(sorted); search_busy = false;
    search_note = results.empty() ? "换个关键词试试" : "找到 "+std::to_string(results.size())+" 部作品，来自 "+std::to_string(search_total)+" 个源"; wake();
}
struct App::Match {
    Vod seed, best; Source source; KazumiRule rule; Query query;
    int gen = 0, remaining = 0, kazumi_remaining = 0, score = -1;
    bool selected = false, grace = false, auto_play = false, from_find = false;
    Clock::time_point deadline = Clock::now()+std::chrono::seconds(15);
    explicit Match(Vod v) : seed(std::move(v)), query(seed) {}
};
void App::match_sources(Vod seed, bool auto_play, bool from_find) {
    Lock lk(mu); if (seed.name.empty() || is_stopping()) return;
    reset_quality();
    auto race = std::make_shared<Match>(seed); race->auto_play = auto_play; race->from_find = from_find;
    std::vector<Source> use;
    const bool anime=seed.src=="bangumi" || starts_with(seed.src,"kz:") || channel==3 || page==Page::Anime
        || seed.type_name.find("动漫")!=std::string::npos || seed.type_name.find("动画")!=std::string::npos;
    // CMS sources remain available as fallbacks; Kazumi gets first refusal below.
    if (anime) for (const auto& s : sources) if (s.enabled && s.key == seed.src) use.push_back(s);
    for (const auto& s : sources) if (s.enabled && s.key != seed.src && use.size() < 9) use.push_back(s);
    std::vector<KazumiRule> rules;
    if (anime)
        for (const auto& r : kazumi_rules) if (r.enabled && (r.builtin || "kz:"+r.key == seed.src)) rules.push_back(r);
    Page from = page == Page::Detail ? (stack.empty() ? Page::Home : stack.back()) : page;
    cur = std::move(seed); cur.id = identity(cur); cur.routes.clear(); cur_route = detail_route = 0;
    if (cur.douban_id.empty() && starts_with(cur.id, "douban:")) cur.douban_id = cur.id.substr(7);
    stack = {from}; page = Page::Detail; play_note.clear(); detail_loading = true;
    finding = from_find; finding_name = from_find ? cur.name : ""; race->gen = ++detail_gen_;
    race->remaining = int(use.size()+rules.size()); race->kazumi_remaining = int(rules.size());
    if (cur.backdrop.empty()) request_still(cur.douban_id);
    pool_->at(race->deadline, [this, race] { select_match(race, true, true); });
    for (const auto& s : use) async([this, race, s] {
        for (const auto& word : race->query.words) {
            { Lock g(mu); if (is_stopping() || race->selected || race->gen != detail_gen_ || Clock::now() >= race->deadline) return; }
            auto p = api_search(s, word, 1); bool exact = false, found = false;
            { Lock g(mu); if (is_stopping() || race->selected || race->gen != detail_gen_) return;
              for (auto& v : p.items) {
                  int score = race->query.score(v); if (score < 0) continue; found = true; exact |= score >= 100;
                  if (score > race->score) { race->score = score; race->best = v; race->source = s; race->rule = {}; }
              }
              if (found && !race->grace) { race->grace = true; pool_->at(Clock::now()+std::chrono::milliseconds(350), [this, race] { select_match(race, true, true); }); } }
            if (exact) {
                bool ready; { Lock g(mu); ready = !race->kazumi_remaining; }
                if (ready) { select_match(race, true); return; }
                break;
            }
            if (found) break;
        }
        bool last; { Lock g(mu); last = --race->remaining == 0; } select_match(race, last);
    }, true);
    for (const auto& rule : rules) async([this, race, rule] {
        for (const auto& word : race->query.words) {
            { Lock g(mu); if (is_stopping() || race->selected || race->gen != detail_gen_ || Clock::now() >= race->deadline) return; }
            VodPage result;
            if ("kz:"+rule.key == race->seed.src && !race->seed.id.empty()) result.items.push_back(race->seed);
            else result = kazumi_search(rule, word, 4500);
            bool found = false, exact = false;
            // A search hit is not enough: broken/empty detail pages must not
            // suppress a working CMS result or the other built-in anime rule.
            for (const auto& v : result.items) {
                int score = race->query.score(v); if (score < 0) continue;
                { Lock g(mu); if (is_stopping() || race->selected || race->gen != detail_gen_ || Clock::now() >= race->deadline) return; }
                Vod full;
                if (!kazumi_detail(rule, v.id, full, 4500) || full.ep_count() == 0) continue;
                full.src = v.src; full.id = v.id;
                found = true; exact |= score >= 100; if (score >= 100) score += 30;
                Lock g(mu); if (is_stopping() || race->selected || race->gen != detail_gen_) return;
                if (score > race->score) { race->score = score; race->best = std::move(full); race->rule = rule; }
                if (exact) break;
            }
            if (exact) { select_match(race, true); return; }
            if (found) break;
        }
        bool ready; { Lock g(mu); --race->kazumi_remaining; ready = --race->remaining == 0 || (!race->kazumi_remaining && race->score >= 100); }
        select_match(race, ready);
    }, true);
    if (!race->remaining) select_match(race, true, true);
    wake();
}
void App::select_match(const std::shared_ptr<Match>& race, bool ready, bool timer) {
    { Lock lk(mu); if (!ready || is_stopping() || race->selected || race->gen != detail_gen_) return;
      if (race->kazumi_remaining && race->score < 130 && Clock::now() < race->deadline) return;
      race->selected = true;
      if (race->score < 0) {
          detail_loading = finding = false; finding_name.clear(); play_note = "暂未匹配到可播线路";
          if (race->from_find) { go(Page::Search); search(race->query.short_name); toast_now("没找到，已切到搜索页，可以手动挑"); }
          wake(); return;
      } }
    auto fetch = [this, race] {
        { Lock g(mu); if (is_stopping() || race->gen != detail_gen_) return; }
        Vod full = race->best;
        bool ok = full.ep_count() > 0 || (race->rule.key.empty() ? api_detail(race->source, race->best.id, full) : kazumi_detail(race->rule, race->best.id, full));
        Lock g(mu); if (is_stopping() || race->gen != detail_gen_) return;
        detail_loading = finding = false; finding_name.clear();
        if (ok) { full.src = race->best.src; full.id = race->best.id; merge_detail(full, cur, true); cur = std::move(full); }
        else play_note = "详情拉取失败，请重试或换源";
        if(ok && !cur.routes.empty()) {
            if(starts_with(cur.src,"kz:")){if(race->auto_play)play(0,0);}
            else refresh_quality(race->auto_play);
        }
        wake();
    };
    if (timer) async(fetch, true); else fetch();
}
void App::find_and_open(const std::string& name, const std::string& year, const std::string& alias) {
    Vod v; v.name = name; v.year = year; v.sub = alias; v.src = "chart"; match_sources(v, false, true);
}
void App::switch_detail_source() {
    Lock lk(mu); if (detail_loading) { toast_now("影片线路正在加载"); return; } refresh_quality();
}
void App::open_detail(const Vod& v) {
    Lock lk(mu);
    if (is_stopping()) return;
    if (v.id.empty() || v.src == "douban" || v.src == "chart" || v.src == "bangumi") { open_editorial(v); return; }
    if(starts_with(v.src,"kz:") || channel==3 || page==Page::Anime || v.type_name.find("动漫")!=std::string::npos || v.type_name.find("动画")!=std::string::npos) {open_editorial(v);return;}
    auto it = std::find_if(sources.begin(), sources.end(), [&](const Source& s) { return s.key == v.src; });
    auto kr = std::find_if(kazumi_rules.begin(), kazumi_rules.end(), [&](const KazumiRule& r) { return "kz:"+r.key == v.src; });
    const bool kz = starts_with(v.src, "kz:");
    if (kz ? kr == kazumi_rules.end() : it == sources.end()) { status = "片源或规则已移除"; toast_now(status); return; }
    reset_quality();
    Source source = kz ? Source{} : *it; KazumiRule rule = kz ? *kr : KazumiRule{}; Vod seed = v; int gen = ++detail_gen_;
    Page from = page == Page::Detail ? (stack.empty() ? Page::Home : stack.back()) : page;
    cur = seed; cur.routes.clear(); stack = {from}; page = Page::Detail; cur_route = detail_route = 0; detail_loading = true; finding = false;
    async([this, source, rule, seed, gen, kz] {
        { Lock g(mu); if (gen != detail_gen_) return; }
        Vod full; bool ok = kz ? kazumi_detail(rule, seed.id, full) : api_detail(source, seed.id, full); Lock g(mu);
        if (is_stopping() || gen != detail_gen_) return;
        detail_loading = false;
        if (ok) { full.src = seed.src; full.id = seed.id; merge_detail(full, cur, false); cur = std::move(full); if(!kz)refresh_quality(); } else status = "详情拉取失败："+seed.name;
        wake();
    }, true); wake();
}
struct App::QualityScan {
    Vod seed;
    int gen = 0, remaining = 0;
    bool done = false, auto_play = false;
    Clock::time_point deadline = Clock::now()+std::chrono::seconds(45);
};
void App::reset_quality() {
    ++quality_gen_;source_options.clear();selected_option=-1;
    quality_done=quality_total=0;quality_busy=quality_manual=quality_play_locked_=false;quality_note.clear();
}
void App::choose_quality() {
    if(quality_manual || quality_play_locked_ || play_busy)return;
    int best=-1;
    for(size_t i=0;i<source_options.size();++i) if(source_options[i].quality.playable &&
        (best<0 || quality_better(source_options[i].quality,source_options[size_t(best)].quality)))best=int(i);
    if(best<0)return;
    selected_option=best;
    const auto& option=source_options[size_t(best)];
    cur=option.vod;cur_route=detail_route=option.route;
}
void App::select_quality_source(int option) {
    Lock lk(mu);if(is_stopping() || page!=Page::Detail || play_busy)return;
    quality_play_locked_=false;
    if(option<0){quality_manual=false;choose_quality();wake();return;}
    if(option>=int(source_options.size()))return;
    quality_manual=true;selected_option=option;
    cur=source_options[size_t(option)].vod;cur_route=detail_route=source_options[size_t(option)].route;
    play_note.clear();wake();
}
void App::finish_quality(const std::shared_ptr<QualityScan>& scan,bool timeout) {
    Lock lk(mu);
    if(is_stopping() || scan->gen!=quality_gen_ || scan->done)return;
    if(!timeout){++quality_done;if(--scan->remaining>0){wake();return;}}
    scan->done=true;quality_busy=false;choose_quality();
    quality_note=timeout ? "本轮探测已到时限，可重新测速" : "探测完成 · 流畅优先，同等条件优选画质和速度";
    if(selected_option<0)quality_note="尚无通过测速的源，可手动尝试或重新测速";
    wake();
    if(scan->auto_play && !quality_manual && !play_busy && selected_option>=0)play(detail_route,0);
}
void App::refresh_quality(bool auto_play) {
    Lock lk(mu);if(is_stopping() || page!=Page::Detail || cur.routes.empty() || starts_with(cur.src,"kz:"))return;
    reset_quality();quality_busy=true;
    auto scan=std::make_shared<QualityScan>();scan->seed=cur;scan->gen=quality_gen_;scan->auto_play=auto_play;
    struct Job {Source source;KazumiRule rule;bool own=false;};
    std::vector<Job> jobs;
    Job own;own.own=true;
    for(const auto& s:sources)if(s.key==cur.src)own.source=s;
    for(const auto& r:kazumi_rules)if("kz:"+r.key==cur.src)own.rule=r;
    jobs.push_back(own);
    for(int pass=0;pass<2;++pass)for(const auto& s:sources)
        if(s.enabled && s.key!=cur.src && s.alive==(pass==0))jobs.push_back({s,{},false});
    if(cur.src=="bangumi" || starts_with(cur.src,"kz:") || channel==3)
        for(const auto& rule:kazumi_rules)if(rule.enabled && "kz:"+rule.key!=cur.src)jobs.push_back({{},rule,false});
    scan->remaining=quality_total=int(jobs.size());
    quality_note="后台探测中 · 每源最多 3 条线路，单线路采样最多 1MB";
    pool_->at(scan->deadline,[this,scan]{finish_quality(scan,true);});
    for(const auto& job:jobs)quality_pool_->post([this,scan,job]{
        auto active=[&]{Lock g(mu);return !is_stopping() && scan->gen==quality_gen_ && !scan->done && page==Page::Detail && Clock::now()<scan->deadline;};
        auto work=[&]{
            if(!active())return;
            Vod full=scan->seed;
            if(!job.own){
                const auto found=job.rule.key.empty()?api_search(job.source,full.name,1):kazumi_search(job.rule,full.name,6500);
                Query query(full);int best=-1;Vod pick;
                for(const auto& row:found.items){int score=query.score(row);if(score>=100 && score>best){best=score;pick=row;}}
                if(best<0 || !active())return;
                const bool ok=job.rule.key.empty()?api_detail(job.source,pick.id,full):kazumi_detail(job.rule,pick.id,full,6500);
                if(!ok || !active())return;
                full.src=pick.src;full.id=pick.id;merge_detail(full,scan->seed,true);
            }
            const std::string label=job.rule.key.empty()?(job.source.name.empty()?full.src:job.source.name):job.rule.name;
            for(size_t route=0;route<std::min<size_t>(3,full.routes.size()) && active();++route){
                if(full.routes[route].eps.empty())continue;
                SourceOption option;option.vod=full;option.route=int(route);option.label=label;
                option.episode=full.routes[route].eps[0].name;
                const auto& url=full.routes[route].eps[0].url;
                const auto started=Clock::now();
                option.stream=job.rule.key.empty()?resolve_stream(url,"",4500,full.src):kazumi_resolve(job.rule,url,4500);
                if(!active())return;
                option.quality=measure_stream_quality(option.stream,3000);
                option.quality.latency_ms=int(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count());
                option.checked_at=timestamp();
                Lock g(mu);if(!active())return;
                source_options.push_back(std::move(option));choose_quality();wake();
            }
        };
        try{work();}catch(...){ /* One broken source cannot strand the scan. */ }
        finish_quality(scan);
    });
    wake();
}
struct App::PlayHit { Stream stream; Vod vod; std::string source_name, route, ep; };
struct App::Playback {
    Vod seed; std::string player, cache_key, label; int gen = 0, remaining = 0;
    std::atomic<bool> done{false}; bool direct = false;
    Clock::time_point deadline = Clock::now()+std::chrono::seconds(30);
};
void App::finish_playback(const std::shared_ptr<Playback>& race, PlayHit hit) {
    { Lock lk(mu); if (is_stopping() || race->gen != play_gen_ || race->done.exchange(true)) return;
      if (Clock::now() >= race->deadline) hit.stream = {}; }
    const auto& st = hit.stream;
    std::string used = st.ok() ? launch_player(st.url, race->player, st.referer) : "";
    bool copied = st.ok() && used.empty() && set_clipboard(remote(st.raw_url) ? st.raw_url : st.url);
    if (std::getenv("JUYING_DEBUG")) saves_->post([this, line = "[play] source="+hit.vod.src+" id="+hit.vod.id+" player="+used+'\n'] {
        if (FILE* log = open_file(path("play.log"), true, true)) { std::fwrite(line.data(), 1, line.size(), log); std::fclose(log); }
    });
    Lock lk(mu); if (is_stopping() || race->gen != play_gen_) return;
    play_busy = false;
    if (!st.ok()) {
        play_note = race->direct ? "这条历史地址已经失效，回详情页重新点一集" : "这个片暂时放不出来（线路已过期）";
        for (auto& s : sources) if (!race->direct && s.key == race->seed.src) {
            ++s.play_fail;
            if (s.play_fail >= 3 && s.play_ok == 0 && source_idx >= 0 && source_idx < int(sources.size()) && sources[source_idx].key == s.key) for (size_t i = 0; i < sources.size(); ++i)
                if (sources[i].enabled && sources[i].alive && sources[i].key != s.key) { source_idx = int(i); category = 0; load_home(true); break; }
        }
        toast_now(play_note); status = play_note; if (!race->direct) save_config(); wake(); return;
    }
    last_ads_removed = st.ads_removed; last_ads_seconds = st.ads_seconds;
    if (!race->direct) {
        CachedPlay cp{st.url, st.referer, hit.route, hit.ep, st.ads_removed, st.ads_seconds, timestamp(), st.raw_url, hit.vod.src, hit.vod.id, hit.source_name};
        play_cache[race->cache_key] = cp; if (play_cache.size() > 120) play_cache.erase(play_cache.begin());
        for (auto& s : sources) if (s.key == hit.vod.src) ++s.play_ok;
        if (cur.id == race->seed.id && cur.src == race->seed.src) for (size_t i = 0; i < cur.routes.size(); ++i)
            if (cur.routes[i].name == hit.route) cur_route = int(i);
        Hist h{race->seed.name, hit.vod.src, hit.vod.id, race->seed.pic, hit.route, hit.ep,
               starts_with(hit.vod.src, "kz:") ? "" : remote(st.raw_url) ? st.raw_url : st.url, timestamp()};
        hist.erase(std::remove_if(hist.begin(), hist.end(), [&](const Hist& old) { return old.name == h.name && old.src == h.src; }), hist.end());
        hist.insert(hist.begin(), std::move(h)); if (hist.size() > 200) hist.resize(200); save_library(); save_config();
    }
    std::string suffix = race->direct ? race->label : hit.route+" · "+hit.ep;
    if (!race->direct && hit.vod.src != race->seed.src) suffix += "（换到"+hit.source_name+"源）";
    if (st.ads_removed > 0) suffix += " · 已切除 "+std::to_string(st.ads_removed)+" 段贴片("+std::to_string(int(st.ads_seconds))+"s)";
    play_note = used.empty() ? "播放地址："+st.url : "正在用 "+used+" 播放 · "+suffix;
    toast_now(used.empty() ? (copied ? "没找到本机播放器，链接已复制" : "没有可用的播放器") : "已用 "+used+" 播放 · "+suffix);
    status = play_note; wake();
}
void App::play(int route, int ep) {
    Lock lk(mu); if (is_stopping() || cur.id.empty()) return;
    if (play_busy) { toast_now("上一条还在解析，稍等一下"); return; }
    cloud_play_account_.clear();
    auto race = std::make_shared<Playback>(); race->seed = cur; race->player = player_path; race->gen = ++play_gen_;
    if (route < 0 || route >= int(cur.routes.size())) route = 0;
    std::string wanted;
    if (!cur.routes.empty() && ep >= 0 && ep < int(cur.routes[route].eps.size())) wanted = cur.routes[route].eps[ep].name;
    auto cands = build_cands(cur, route, ep, wanted);
    const bool pinned=quality_manual;
    const std::string route_name=cur.routes.empty()?std::string():cur.routes[size_t(route)].name;
    if(pinned)cands.erase(std::remove_if(cands.begin(),cands.end(),[&](const Cand& c){return c.route!=route_name;}),cands.end());
    quality_play_locked_=true;
    race->cache_key = cur.src+'|'+cur.id+'|'+route_name+'|'+wanted; cur_route = route; play_busy = true; play_note = status = "正在解析播放线路…";
    pool_->at(race->deadline, [this, race] { finish_playback(race, {}); });
    for(const auto& option:source_options)if(option.vod.src==cur.src && option.vod.id==cur.id && option.route==route
        && option.episode==wanted && option.quality.playable && timestamp()-option.checked_at<120){
        const auto ready=option;
        async([this,race,ready]{if(!race->done)finish_playback(race,{ready.stream,ready.vod,ready.label,
            ready.vod.routes[size_t(ready.route)].name,ready.episode});},true);
        wake();return;
    }
    auto cached = play_cache.find(race->cache_key);
    if (cached != play_cache.end() && timestamp()-cached->second.ts < 1800 && (!pinned || cached->second.src==cur.src)) {
        auto cp = cached->second;
        async([this, race, cp] {
            PlayHit hit; hit.stream = {cp.url, cp.raw_url, cp.referer, 1, cp.ads_removed, cp.ads_seconds, {}};
            hit.vod = race->seed; if (!cp.src.empty()) hit.vod.src = cp.src; if (!cp.id.empty()) hit.vod.id = cp.id;
            hit.source_name = cp.source_name; hit.route = cp.route; hit.ep = cp.ep; finish_playback(race, std::move(hit));
        }, true); wake(); return;
    }
    if (starts_with(cur.src, "kz:")) {
        const auto it = std::find_if(kazumi_rules.begin(), kazumi_rules.end(), [&](const KazumiRule& r) { return "kz:"+r.key == cur.src; });
        std::vector<KazumiRule> rules;
        if (it != kazumi_rules.end() && it->enabled) rules.push_back(*it);
        for (const auto& rule : kazumi_rules)
            if (rule.builtin && rule.enabled && "kz:"+rule.key != cur.src) rules.push_back(rule);
        async([this, race, rules, cands, ep, wanted]() mutable {
            // Reserve half of the playback deadline for CMS fallbacks.
            const auto preferred_deadline = std::min(race->deadline, Clock::now()+std::chrono::seconds(15));
            auto active = [&] { return !is_stopping() && !race->done && Clock::now() < preferred_deadline; };
            auto budget = [&] { return std::max(1, std::min(3000, int(std::chrono::duration_cast<std::chrono::milliseconds>(preferred_deadline-Clock::now()).count()))); };
            for (const auto& rule : rules) {
                if (!active()) break;
                Vod full = race->seed; auto own = cands;
                if ("kz:"+rule.key != race->seed.src) {
                    auto result = kazumi_search(rule, full.name, budget()); Query q(full); int score = -1; Vod pick;
                    for (const auto& v : result.items) { int rank = q.score(v); if (rank > score) { score = rank; pick = v; } }
                    if (score < 0 || !active() || !kazumi_detail(rule, pick.id, full, budget())) continue;
                    full.src = "kz:"+rule.key; full.id = pick.id; own = build_cands(full, 0, ep, wanted);
                } else if (own.empty() && active() && kazumi_detail(rule, full.id, full, budget())) {
                    full.src = race->seed.src; full.id = race->seed.id; own = build_cands(full, 0, ep, wanted);
                }
                for (size_t i = 0; i < std::min<size_t>(2, own.size()) && active(); ++i) {
                    auto stream = kazumi_resolve(rule, own[i].url, budget());
                    if (stream.ok() && active()) {
                        stream.raw_url = own[i].url;
                        finish_playback(race, {stream, full, rule.name, own[i].route, own[i].ep}); return;
                    }
                }
            }
            if (!is_stopping() && !race->done) play_fallback_sources(race, 0, ep, wanted, false);
        }, true); wake(); return;
    }
    play_fallback_sources(race, route, ep, wanted, pinned);
    wake();
}
void App::play_fallback_sources(const std::shared_ptr<Playback>& race, int route, int ep, const std::string& wanted, bool pinned) {
    Lock lk(mu); if (is_stopping() || race->done || race->gen != play_gen_) return;
    auto cands = build_cands(race->seed, route, ep, wanted);
    route = std::clamp(route, 0, std::max(0, int(race->seed.routes.size())-1));
    const std::string route_name = race->seed.routes.empty() ? std::string() : race->seed.routes[size_t(route)].name;
    if (pinned) cands.erase(std::remove_if(cands.begin(), cands.end(), [&](const Cand& c) { return c.route != route_name; }), cands.end());
    Source home; std::vector<Source> alts;
    for (const auto& s : sources) if (s.key == race->seed.src) home = s;
    for (int pass = 0; pass < 2; ++pass) for (const auto& s : sources)
        if (!pinned && s.enabled && s.key != race->seed.src && s.alive == (pass == 0) && alts.size() < 6) alts.push_back(s);
    if (!home.key.empty()) alts.insert(alts.begin(), home);
    race->remaining = int(alts.size());
    if (alts.empty()) { async([this,race]{finish_playback(race,{});},true); return; }
    if (starts_with(race->seed.src,"kz:")) play_note = status = "番剧源不可用，正在尝试其他片源…";
    for (size_t index = 0; index < alts.size(); ++index) {
        Source s = alts[index];
        auto work = [this, race, s, index, cands, wanted, ep] {
            auto active = [&] { return !is_stopping() && !race->done && Clock::now() < race->deadline; };
            if (!active()) return;
            Vod full = race->seed; auto own = cands;
            const bool own_source = s.key == race->seed.src;
            if (!own_source) {
                auto p = api_search(s, full.name, 1); Query q(full); int score = -1; Vod pick;
                for (const auto& v : p.items) { int rank = q.score(v); if (rank > score) { score = rank; pick = v; } }
                own.clear();
                if (score >= 0 && active() && api_detail(s, pick.id, full)) { full.src = s.key; full.id = pick.id; own = build_cands(full, 0, ep, wanted); }
            } else if (own.empty() && active() && api_detail(s, full.id, full)) own = build_cands(full, 0, ep, wanted);
            for (size_t i = 0; i < std::min<size_t>(own_source ? 6 : 3, own.size()) && active(); ++i) {
                int remaining = int(std::chrono::duration_cast<std::chrono::milliseconds>(race->deadline-Clock::now()).count());
                Stream stream = resolve_stream(own[i].url, "", std::max(1, std::min(9000, remaining)), s.key);
                if (stream.ok() && active()) {
                    if (!remote(stream.raw_url)) stream.raw_url = own[i].url;
                    finish_playback(race, {stream, full, s.name, own[i].route, own[i].ep}); return;
                }
            }
            bool last; { Lock g(mu); last = --race->remaining == 0; } if (last) finish_playback(race, {});
        };
        if (!index) async(work, true);
        else pool_->at(Clock::now()+std::chrono::milliseconds(650+int((index-1)/2)*350), [this, race, work] { if (!race->done) async(work, true); });
    }
    wake();
}
void App::play_url_direct(const std::string& url, const std::string& label) {
    Lock lk(mu); if (url.empty() || is_stopping()) return;
    if (play_busy) { toast_now("上一条还在解析，稍等一下"); return; }
    cloud_play_account_.clear();
    auto race = std::make_shared<Playback>(); race->direct = true; race->label = label; race->player = player_path; race->gen = ++play_gen_;
    play_busy = true; play_note = status = "正在解析历史记录里的地址…";
    pool_->at(race->deadline, [this, race] { finish_playback(race, {}); });
    async([this, race, url] { if (!race->done && Clock::now() < race->deadline)
        finish_playback(race, {resolve_stream(url, "", 8000), {}, {}, {}, {}}); }, true); wake();
}
void App::toggle_fav(const Vod& v) {
    Lock lk(mu); std::string id = identity(v);
    auto it = std::find_if(favs.begin(), favs.end(), [&](const Fav& f) { return f.src == v.src && f.id == id; });
    if (it != favs.end()) { favs.erase(it); toast_now("已取消收藏"); }
    else { favs.push_back({v.name, v.pic, v.src, id, v.year, v.remarks}); toast_now("已加入收藏"); }
    save_library(); wake();
}
void App::remove_fav(int index) {
    Lock lk(mu); if (index < 0 || index >= int(favs.size())) return;
    favs.erase(favs.begin()+index); save_library(); toast_now("已从收藏移除"); wake();
}
void App::remove_hist(int index) {
    Lock lk(mu); if (index < 0 || index >= int(hist.size())) return;
    hist.erase(hist.begin()+index); save_library(); toast_now("已删除这条记录"); wake();
}
bool App::is_fav(const std::string& src, const std::string& id) const {
    Lock lk(mu); std::string key = id;
    if (key.empty() && cur.src == src && !cur.name.empty()) key = identity(cur);
    return !key.empty() && std::any_of(favs.begin(), favs.end(), [&](const Fav& f) { return f.src == src && f.id == key; });
}
void App::load_chart(int tab, bool force) {
    Lock lk(mu); if (is_stopping() || tab < 0 || tab >= kChartTabs || chart_busy[tab]) return;
    if (!force && chart_time[tab] && timestamp()-chart_time[tab] < 600) return;
    chart_page[tab] = -1; chart_busy[tab] = true; chart_note[tab] = "正在获取 "+std::string(chart_title(tab))+"…"; fetch_chart(tab, 0); wake();
}
void App::load_chart_more(int tab) {
    Lock lk(mu); if (is_stopping() || tab < 0 || tab >= kChartTabs || chart_busy[tab] || !chart_more[tab] || now < next_more_at) return;
    chart_busy[tab] = true; chart_note[tab] = "正在加载更多…"; fetch_chart(tab, chart_page[tab]+1); wake();
}
void App::fetch_chart(int tab, int pg) {
    async([this, tab, pg] {
        std::string err; auto p = chart_fetch_page(tab, pg, err); std::vector<Vod> rows;
        for (const auto& c : p.items) rows.push_back(chart_item_to_vod(c, "chart"));
        Lock g(mu); if (is_stopping()) return;
        chart_busy[tab] = false; chart_time[tab] = timestamp();
        if (!err.empty()) { chart_note[tab] = "加载失败："+err; chart_more[tab] = true; next_more_at = now+4; wake(); return; }
        if (!pg) charts[tab].clear();
        int added = append_unique(charts[tab], std::move(rows)); chart_page[tab] = pg; chart_more[tab] = p.more && (!pg || added);
        chart_note[tab] = std::to_string(charts[tab].size())+" 部"+(chart_more[tab] ? " · 下滑加载更多" : " · 已经到底");
        next_more_at = 0; wake();
    });
}
void App::load_anime_calendar(bool force) {
    Lock lk(mu); if (is_stopping() || anime_busy || (!force && anime_time && timestamp()-anime_time < 1800)) return;
    anime_busy = true; anime_note = "正在同步 Bangumi 每日新番放送表…";
    async([this] {
        std::vector<BangumiDay> days; std::string err; bool ok = bangumi_fetch_calendar(days, err);
        std::vector<Vod> rows[7]; int total = 0;
        if (ok) for (const auto& day : days) if (day.weekday >= 1 && day.weekday <= 7)
            for (const auto& c : day.items) { rows[day.weekday-1].push_back(chart_item_to_vod(c, "bangumi")); ++total; }
        Lock g(mu); if (is_stopping()) return;
        anime_busy = false; anime_time = timestamp();
        if (ok) { for (int d = 0; d < 7; ++d) anime_days[d].swap(rows[d]); anime_note = "Bangumi 本季连载 · 共 "+std::to_string(total)+" 部新番（点任意番剧自动跨源搜播）"; }
        else anime_note = "新番放送表获取失败："+err;
        wake();
    }); wake();
}
struct App::FeedBatch {
    bool catalog = false; int remaining = 0;
    std::vector<FeedLink> links; std::vector<std::vector<FeedSite>> rows; std::vector<std::string> notes;
};
void App::refresh_feeds(bool catalog, bool force) {
    Lock lk(mu); if (is_stopping() || feed_busy || (!force && feed_time && timestamp()-feed_time <= 12*3600)) return;
    std::vector<std::string> urls; for (auto& f : feeds) if (remote(f.url)) { urls.push_back(f.url); f.note = "拉取中…"; f.ok = false; f.count = 0; }
    if (catalog && std::find(urls.begin(), urls.end(), kDefaultCatalog) == urls.end()) urls.insert(urls.begin(), kDefaultCatalog);
    feed_busy = true; feed_note = catalog ? "正在检测影视源目录…" : "正在并行拉取源清单…";
    async([this, urls, catalog] {
        auto batch = std::make_shared<FeedBatch>(); batch->catalog = catalog;
        if (catalog) {
            for (const auto& url : urls) {
                if (is_stopping()) return;
                auto r = http_get_text(url, 12000); if (r.ok()) batch->links = parse_feed_catalog(r.body);
                if (!batch->links.empty()) break;
            }
            auto rank = [](const FeedLink& link) { auto p = lower_ascii(link.url.substr(0, link.url.find_first_of("?#")));
                return ends_with(p, ".json") ? 0 : ends_with(p, ".txt") || ends_with(p, ".m3u") || ends_with(p, ".m3u8") ? 2 : 1; };
            std::stable_sort(batch->links.begin(), batch->links.end(), [&](const FeedLink& a, const FeedLink& b) { return rank(a) < rank(b); });
            if (batch->links.size() > 20) batch->links.resize(20);
        } else for (const auto& url : urls) batch->links.push_back({"", url});
        batch->remaining = int(batch->links.size()); batch->rows.resize(batch->links.size()); batch->notes.resize(batch->links.size());
        if (batch->links.empty()) { apply_feeds(batch); return; }
        for (size_t i = 0; i < batch->links.size(); ++i) async([this, batch, i] {
            auto link = batch->links[i]; Resp r = http_get_text(link.url, batch->catalog ? 9000 : 12000);
            if (!r.ok() && !is_stopping() && starts_with(link.url, "https://raw.githubusercontent.com/")) {
                auto parts = split(link.url.substr(34), "/");
                if (parts.size() >= 4) { std::string url = "https://cdn.jsdelivr.net/gh/"+parts[0]+'/'+parts[1]+'@'+parts[2];
                    for (size_t k = 3; k < parts.size(); ++k) url += '/'+parts[k];
                    r = http_get_text(url, 12000); }
            }
            std::string note; std::vector<FeedSite> rows;
            if (r.ok()) rows = parse_feed(r.body, note); else note = r.err.empty() ? "HTTP "+std::to_string(r.status) : r.err;
            for (auto& site : rows) if (!link.name.empty() && site.name == host_of(site.api)) site.name = link.name;
            bool last;
            { Lock g(mu); if (is_stopping()) return; batch->rows[i] = std::move(rows); batch->notes[i] = note; last = --batch->remaining == 0; }
            if (last) apply_feeds(batch);
        });
    }); wake();
}
void App::apply_feeds(const std::shared_ptr<FeedBatch>& batch) {
    std::vector<FeedSite> all;
    for (const auto& rows : batch->rows) for (const auto& row : rows) if (!is_adult_source(row.name, row.api)) all.push_back(row);
    int dup = 0; auto merged = merge_sites(std::move(all), 32, &dup);
    Lock lk(mu); if (is_stopping()) return; feed_busy = false;
    if (!batch->catalog) for (auto& f : feeds) for (size_t i = 0; i < batch->links.size(); ++i) if (f.url == batch->links[i].url) {
        f.count = int(batch->rows[i].size()); f.ok = f.count > 0; f.note = f.ok ? std::to_string(f.count)+" 条" : batch->notes[i];
        if (f.note.empty()) f.note = "没有条目";
    }
    if (merged.empty()) { feed_note = "目录暂时不可用或没有苹果 CMS 源，保留当前源并启动时重试"; status = feed_note; wake(); return; }
    std::vector<Source> next; std::unordered_map<std::string, Source> prior;
    for (const auto& s : sources) { prior[s.key] = s; if (starts_with(s.key, "u")) next.push_back(s); }
    for (const auto& site : merged) {
        auto s = source_of("f:"+host_of(site.api), site.name.empty() ? host_of(site.api) : site.name, site.api);
        auto it = prior.find(s.key); if (it != prior.end()) { s.enabled = it->second.enabled; s.play_ok = it->second.play_ok; s.play_fail = it->second.play_fail; }
        next.push_back(std::move(s));
    }
    sources.swap(next); source_idx = 0; feed_time = timestamp(); feed_count = int(merged.size()); feed_dup = dup;
    if (batch->catalog) source_catalog_version = 1;
    feed_note = "目录检测完成："+std::to_string(feed_count)+" 个安全的苹果 CMS 源（去重 "+std::to_string(dup)+"）";
    status = feed_note; save_config(); check_sources(true); load_home(true); wake();
}
void App::check_sources(bool all) {
    Lock lk(mu); if (is_stopping()) return;
    if (probe_pending_) { probe_again_ |= all; return; }
    std::vector<Source> todo; for (const auto& s : sources) if (s.enabled && (all || s.cats.empty())) todo.push_back(s);
    probe_pending_ = int(todo.size()); if (all && probe_pending_) status = "正在重新探测 "+std::to_string(todo.size())+" 个源…";
    for (const auto& s : todo) async([this, s = Source(s)]() mutable {
        int latency = -1; bool ok = api_classes(s, &latency); Lock g(mu); if (is_stopping()) return;
        for (auto& current : sources) if (current.key == s.key && current.api == s.api) {
            current.alive = ok; current.latency_ms = ok ? latency : -1; if (ok) current.cats = s.cats; break;
        }
        if (--probe_pending_ == 0) { reorder_by_health(); save_config(); if (probe_again_) { probe_again_ = false; check_sources(true); } }
        wake();
    });
}
void App::reorder_by_health() {
    std::string keep = current_source() ? current_source()->key : "";
    auto rank = [](const Source& s) { return std::make_tuple(starts_with(s.key, "u"), s.enabled, s.alive,
        !(s.play_fail >= 2 && s.play_ok == 0), s.alive ? -s.latency_ms : 0); };
    std::stable_sort(sources.begin(), sources.end(), [&](const Source& a, const Source& b) { return rank(a) > rank(b); });
    source_idx = 0; for (size_t i = 0; i < sources.size(); ++i) if (sources[i].key == keep) { source_idx = int(i); break; }
    if (current_source() && !current_source()->alive) for (size_t i = 0; i < sources.size(); ++i)
        if (sources[i].enabled && sources[i].alive) { source_idx = int(i); category = 0; load_home(true); break; }
}
void App::check_update() {
    Lock lk(mu); if (is_stopping() || update_busy) return;
    update_busy = true; update_note = "正在检查更新…";
    async([this] {
        auto r = http_get_text(JY_RELEASES_API, 12000); JVal root; std::string tag, html = JY_RELEASES_URL;
        if (r.ok() && json_parse(r.body, root)) { tag = trim(root.s("tag_name")); auto url = root.s("html_url");
            const std::string prefix = "https://github.com/" JY_REPO "/releases";
            if (url.compare(0, prefix.size(), prefix) == 0 && (url.size() == prefix.size() || url[prefix.size()] == '/')) html = url; }
        bool newer = is_newer_release(tag, JY_VERSION), open = r.ok() && (newer || tag.empty());
        { Lock g(mu); if (is_stopping()) return; update_busy = false;
          update_note = !r.ok() ? "检查失败（"+(r.err.empty() ? "HTTP "+std::to_string(r.status) : r.err)+"）" :
              newer ? "发现新版本 "+tag+"，正在打开发布页" : tag.empty() ? "还没有发布版本，先去仓库看看" : "已是最新版本 v" JY_VERSION;
          toast_now(update_note); wake(); }
        if (open && !is_stopping()) open_external(html);
    }); wake();
}
void App::toast_now(const std::string& text) { Lock lk(mu); toast = text; toast_until = now+2.6f; }
void App::set_clock(float t) { Lock lk(mu); now = t; if (!toast.empty() && toast_until > 0 && t > toast_until) toast.clear(); }
} // namespace jy
