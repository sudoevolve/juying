#include "douban.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <unordered_set>
#include "json.h"
#include "platform.h"

namespace jy {
namespace {
constexpr const char* movie = "https://movie.douban.com/";
constexpr const char* mobile = "https://m.douban.com/";
bool response_ok(const Resp& r, std::string& err) {
    if (!r.ok()) err = r.err.empty() ? "HTTP " + std::to_string(r.status) : r.err;
    return r.ok();
}
bool parse_json(const std::string& body, JVal& root, std::string& err) {
    if (json_parse(body, root)) return true;
    err = "榜单返回的不是 JSON";
    return false;
}
bool fetch_json(const std::string& url, JVal& root, std::string& err, const char* referer, int timeout = 15000) {
    const Resp r = http_get_text(url_percent_encode(url, false), timeout, referer);
    return response_ok(r, err) && parse_json(r.body, root, err);
}
std::string attr(const std::string& text, size_t from, const char* key, size_t limit) {
    const std::string pattern = std::string(key) + "=\"";
    const size_t p = text.find(pattern, from);
    if (p == text.npos || p - from > limit) return {};
    const size_t begin = p + pattern.size(), end = text.find('"', begin);
    return end == text.npos ? "" : html_unescape(text.substr(begin, end - begin));
}
std::string image_url(const JVal* image, std::initializer_list<const char*> keys = {"url", "large", "normal", "medium"}) {
    if (!image) return {};
    if (image->t == JVal::T::Str) return image->str;
    for (const char* key : keys) {
        std::string value = image->s(key);
        if (!value.empty()) return value;
    }
    return {};
}
std::string https(std::string url) {
    if (starts_with(url, "http://")) url.replace(0, 7, "https://");
    return url;
}
std::string year_of(const std::string& text) {
    for (size_t i = 0; i + 3 < text.size(); ++i)
        if (text[i] >= '1' && text[i] <= '2' && text[i + 1] >= '0' && text[i + 1] <= '9' &&
            text[i + 2] >= '0' && text[i + 2] <= '9' && text[i + 3] >= '0' && text[i + 3] <= '9') return text.substr(i, 4);
    return {};
}
ChartPage items_page(const JVal& root, const char* key, const std::string& collection, int start, int count, std::string& err) {
    ChartPage out;
    const JVal* items = root.find(key);
    if (!items || !items->is_arr()) { err = "榜单里没有条目"; return out; }
    out.items.reserve(items->arr.size());
    for (const auto& it : items->arr) {
        ChartItem c;
        c.name = trim(it.s("title"));
        if (c.name.empty()) continue;
        c.douban_id = trim(it.s("id"));
        for (const char* field : {"cover", "pic", "cover_url"}) {
            c.pic = image_url(it.find(field));
            if (!c.pic.empty()) break;
        }
        const JVal* rating = it.find("rating");
        c.rate = rating ? rating->n("value") : it.n("rate");
        if (!rating && (c.rate <= 0.05 || c.rate > 10)) c.rate = 0;
        c.year = trim(it.s("year"));
        const std::string sub = it.s("card_subtitle");
        if (c.year.empty()) c.year = year_of(sub);
        c.remark = trim(it.s("episodes_info"));
        c.badge = collection == "tv_animation" ? "动漫" : collection == "tv_variety_show" ? "综艺" :
                  collection == "tv_documentary" ? "纪录片" : collection == "movie_latest" || it.s("type") == "movie" ? "电影" : "剧集";
        int part = 0;
        for (const auto& text : split(sub, "/")) {
            const std::string value = trim(text);
            if (value.empty()) continue;
            if (++part > 1) c.extra += (c.extra.empty() ? "" : " · ") + value;
            if (part == 3) break;
        }
        out.items.push_back(std::move(c));
    }
    const int total = root.i("total");
    out.more = total > 0 ? int64_t(start) + int64_t(out.items.size()) < total : int64_t(out.items.size()) >= count;
    return out;
}
ChartPage search_subjects(const char* type, const std::string& tag, const char* sort, int start, int count, std::string& err) {
    JVal root;
    const std::string url = std::string(movie) + "j/search_subjects?type=" + type + "&tag=" + url_percent_encode(tag, true) +
        "&sort=" + sort + "&page_limit=" + std::to_string(count) + "&page_start=" + std::to_string(start);
    if (!fetch_json(url, root, err, movie)) return {};
    return items_page(root, "subjects", std::string(type) == "movie" ? "movie_latest" : "", start, count, err);
}
ChartPage nowplaying(std::string& err) {
    ChartPage out;
    const Resp r = http_get_text(std::string(movie) + "cinema/nowplaying/beijing/", 18000, movie);
    if (!response_ok(r, err)) return out;
    const std::string& text = r.body;
    size_t p = 0;
    while ((p = text.find("data-title=\"", p)) != text.npos) {
        ChartItem c;
        c.name = attr(text, p, "data-title", 0);
        const size_t end = text.find('"', p + 12);
        if (end == text.npos) break;
        p = end + 1;
        const std::string rate = attr(text, end, "data-score", 600);
        if (!parse_double(rate.data(), rate.data() + rate.size(), c.rate, false)) c.rate = 0;
        if (c.rate <= 0.05 || c.rate > 10 || !std::isfinite(c.rate)) c.rate = 0;
        c.year = attr(text, end, "data-release", 600);
        c.extra = attr(text, end, "data-region", 600);
        const std::string actors = attr(text, end, "data-actors", 900);
        if (!actors.empty() && actors != "未知") c.extra += (c.extra.empty() ? "" : " · ") + actors;
        c.badge = "院线";
        const size_t img = text.find("<img", end);
        if (img != text.npos && img - end < 2000) {
            c.pic = attr(text, img, "src", 1200);
            const size_t photo = c.pic.find("/view/photo/");
            if (photo != c.pic.npos && c.pic.find("s_ratio") == c.pic.npos && c.pic.compare(photo + 12, 1, "p") == 0) c.pic.insert(photo + 12, "s_ratio_poster/");
        }
        if (!c.name.empty()) out.items.push_back(std::move(c));
    }
    if (out.items.empty()) err = "没解析到正在上映的条目";
    return out;
}
} // namespace

ChartPage parse_douban_collection(const std::string& body, const std::string& collection, int start, int count, std::string& err) {
    err.clear();
    JVal root;
    return parse_json(body, root, err) ? items_page(root, "subject_collection_items", collection, start, count, err) : ChartPage{};
}
ChartPage douban_fetch_collection(const std::string& collection, int start, int count, std::string& err) {
    err.clear();
    JVal root;
    const std::string url = std::string(mobile) + "rexxar/api/v2/subject_collection/" + url_percent_encode(collection, true) +
        "/items?start=" + std::to_string(start) + "&count=" + std::to_string(count) + "&loc_id=108288";
    return fetch_json(url, root, err, mobile) ? items_page(root, "subject_collection_items", collection, start, count, err) : ChartPage{};
}
const char* chart_title(int tab) {
    static constexpr const char* titles[] = {"热播推荐", "院线热播", "豆瓣高分", "热门动漫"};
    return titles[tab >= 0 && tab < 3 ? tab : 3];
}
int chart_page_size(int tab) { return tab == 1 ? 0 : tab == 3 ? 16 : tab == 2 ? 20 : 12; }
ChartPage chart_fetch_page(int tab, int page, std::string& err) {
    err.clear();
    if (tab == 1) return nowplaying(err);
    const int count = chart_page_size(tab == 0 || tab == 3 ? tab : 2);
    const int start = int((std::min)(int64_t((std::max)(0, page)) * count, int64_t((std::numeric_limits<int>::max)())));
    if (tab != 0 && tab != 3) return search_subjects("movie", "豆瓣高分", "rank", start, count, err);
    std::string first_error, second_error;
    ChartPage out = douban_fetch_collection(tab == 0 ? "tv_hot" : "tv_animation", start, count, first_error);
    if (tab == 3 && out.items.empty()) out = search_subjects("tv", "日本动画", "recommend", start, count, second_error);
    for (auto& c : out.items) {
        if (tab == 3) c.badge = "番剧";
        if (!c.remark.empty() && (tab == 3 || c.badge == "剧集")) c.badge += " · " + c.remark;
    }
    if (tab == 0) {
        ChartPage films = search_subjects("movie", "Netflix", "recommend", start, count, second_error);
        out.more = out.more || films.more;
        out.items.insert(out.items.end(), std::make_move_iterator(films.items.begin()), std::make_move_iterator(films.items.end()));
    }
    if (out.items.empty()) err = first_error.empty() ? second_error : first_error;
    return out;
}
std::string douban_fetch_still(const std::string& douban_id) {
    if (douban_id.empty()) return {};
    JVal root;
    std::string err, best;
    if (!fetch_json(std::string(mobile) + "rexxar/api/v2/movie/" + url_percent_encode(douban_id, true) + "/photos?count=12", root, err, mobile, 12000)) return {};
    const JVal* photos = root.find("photos");
    if (!photos) return {};
    double best_score = 1e9;
    for (const auto& ph : photos->list()) {
        const JVal* image = ph.find("image");
        if (!image) continue;
        const JVal* pick = image->find("large");
        if (!pick || pick->s("url").empty()) pick = image->find("normal");
        if (!pick) continue;
        const int w = pick->i("width"), h = pick->i("height");
        if (w < 600 || h <= 0 || w <= h) continue;
        const double ratio = double(w) / h, score = std::fabs(ratio - 16.0 / 9) - (w >= 1200 ? 0.08 : 0);
        if (ratio < 1.35 || ratio > 2.55 || score >= best_score) continue;
        best_score = score;
        best = pick->s("url");
    }
    return https(best);
}
void reset_calendar(std::vector<BangumiDay>& out) {
    out.assign(7, BangumiDay{});
    static constexpr const char* labels[] = {"周一", "周二", "周三", "周四", "周五", "周六", "周日"};
    for (int i = 0; i < 7; ++i) {
        out[size_t(i)].weekday = i + 1;
        out[size_t(i)].label = labels[i];
    }
}
size_t parse_bgm_calendar(const JVal& root, std::vector<BangumiDay>& out) {
    if (!root.is_arr()) return 0;
    size_t total = 0;
    for (const auto& day : root.arr) {
        const JVal* weekday = day.find("weekday"), *items = day.find("items");
        const int id = weekday ? weekday->i("id") : 0;
        if (id < 1 || id > 7 || !items) continue;
        BangumiDay& bucket = out[size_t(id - 1)];
        bucket.items.reserve(items->list().size());
        for (const auto& it : items->list()) {
            ChartItem c;
            const std::string cn = trim(it.s("name_cn")), jp = trim(it.s("name"));
            c.name = cn.empty() ? jp : cn;
            if (c.name.empty()) continue;
            if (!cn.empty() && jp != cn) c.alias = jp;
            c.pic = https(image_url(it.find("images"), {"large", "common", "medium"}));
            if (const JVal* rating = it.find("rating")) c.rate = rating->n("score");
            const std::string air = trim(it.s("air_date"));
            if (air.size() >= 4) c.year = air.substr(0, 4);
            c.badge = bucket.label + "更新";
            c.extra = air.empty() ? "连载新番" : "首播 " + air;
            bucket.items.push_back(std::move(c));
            ++total;
        }
    }
    return total;
}
std::string mikan_jpeg_url(std::string src) {
    if (src.empty()) return {};
    if (starts_with(src, "//")) src = "https:" + src;
    else if (!starts_with(src, "http://") && !starts_with(src, "https://"))
        src = "https://mikanime.tv" + (src[0] == '/' ? src : "/" + src);
    const size_t webp = src.find("format=webp");
    if (webp != src.npos) src.replace(webp, 11, "format=jpg");
    return https(std::move(src));
}
size_t parse_mikan_calendar(const std::string& html, std::vector<BangumiDay>& out) {
    static constexpr const char* kBlock = "data-dayofweek=\"";
    size_t total = 0, pos = 0;
    while ((pos = html.find(kBlock, pos)) != html.npos) {
        const size_t vstart = pos + 16, vend = html.find('"', vstart);
        if (vend == html.npos) break;
        const int dow = std::atoi(html.substr(vstart, vend - vstart).c_str());
        const size_t next = html.find(kBlock, vend);
        const size_t end = next == html.npos ? html.size() : next;
        pos = end;
        if (dow < 0 || dow > 6) continue;
        BangumiDay& bucket = out[size_t(dow == 0 ? 6 : dow - 1)];
        std::unordered_set<std::string> seen;
        for (const auto& existing : bucket.items) seen.insert(existing.name);
        size_t cur = vend;
        while ((cur = html.find("<li", cur)) != html.npos && cur < end) {
            const size_t li_end = html.find("</li>", cur);
            if (li_end == html.npos || li_end > end) break;
            const size_t span = li_end - cur;
            const std::string src = attr(html, cur, "data-src", span);
            const size_t an = html.find("an-text", cur);
            std::string title;
            if (an != html.npos && an < li_end) title = trim(attr(html, an, "title", li_end - an));
            std::string date_text;
            const size_t dt = html.find("date-text", cur);
            if (dt != html.npos && dt < li_end) {
                const size_t gt = html.find('>', dt), close = gt == html.npos ? html.npos : html.find('<', gt + 1);
                if (close != html.npos && close <= li_end) date_text = trim(html_unescape(html.substr(gt + 1, close - gt - 1)));
            }
            cur = li_end + 5;
            if (title.empty() || !seen.insert(title).second) continue;
            ChartItem c;
            c.name = std::move(title);
            c.pic = mikan_jpeg_url(src);
            c.year = year_of(date_text);
            c.badge = bucket.label + "更新";
            c.extra = date_text.empty() ? "连载新番" : date_text;
            bucket.items.push_back(std::move(c));
            ++total;
        }
    }
    return total;
}
size_t parse_bilibili_timeline(const JVal& root, std::vector<BangumiDay>& out, std::unordered_set<std::string>& seen_global) {
    const JVal* days = root.find("result");
    if (!days || !days->is_arr()) return 0;
    size_t total = 0;
    for (const auto& day : days->arr) {
        const int dow = day.i("day_of_week");
        const JVal* eps = day.find("episodes");
        if (dow < 1 || dow > 7 || !eps || !eps->is_arr()) continue;
        BangumiDay& bucket = out[size_t(dow - 1)];
        for (const auto& ep : eps->arr) {
            std::string name = trim(ep.s("title"));
            if (name.empty()) continue;
            const std::string key = std::to_string(dow) + "|" + name;
            if (!seen_global.insert(key).second) continue;
            ChartItem c;
            c.name = std::move(name);
            c.pic = https(trim(ep.s("cover")));
            const std::string idx = trim(ep.s("pub_index")), pt = trim(ep.s("pub_time"));
            c.badge = idx.empty() ? bucket.label + "更新" : idx;
            c.extra = pt.empty() ? "连载新番" : bucket.label + " " + pt;
            bucket.items.push_back(std::move(c));
            ++total;
        }
    }
    return total;
}
bool bangumi_fetch_calendar(std::vector<BangumiDay>& out, std::string& err) {
    err.clear();
    reset_calendar(out);
    static std::atomic<int64_t> bgm_skip_until{0};
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::string bgm_err, mikan_err, bili_err;
    if (now >= bgm_skip_until.load(std::memory_order_relaxed)) {
        JVal root;
        if (fetch_json("https://api.bgm.tv/calendar", root, bgm_err, "", 2000)) {
            if (parse_bgm_calendar(root, out) > 0) return true;
            bgm_err = "Bangumi 放送表为空";
        } else {
            bgm_skip_until.store(now + 600, std::memory_order_relaxed);
        }
    }
    reset_calendar(out);
    const Resp mikan = http_get_text("https://mikanime.tv/", 12000, "https://mikanime.tv/");
    if (response_ok(mikan, mikan_err) && parse_mikan_calendar(mikan.body, out) > 0) return true;
    if (mikan_err.empty()) mikan_err = "蜜柑放送表为空";

    reset_calendar(out);
    std::unordered_set<std::string> seen;
    size_t bili_total = 0;
    for (const char* url : {
             "https://api.bilibili.com/pgc/web/timeline?types=1&before=6&after=6",
             "https://api.bilibili.com/pgc/web/timeline?types=4&before=6&after=6"}) {
        JVal root;
        std::string e;
        if (fetch_json(url, root, e, "https://www.bilibili.com/", 8000))
            bili_total += parse_bilibili_timeline(root, out, seen);
        else if (bili_err.empty()) bili_err = e;
    }
    if (bili_total > 0) return true;
    err = !mikan_err.empty() ? mikan_err : (!bili_err.empty() ? bili_err : bgm_err);
    if (err.empty()) err = "新番放送表暂时不可用";
    return false;
}
} // namespace jy
