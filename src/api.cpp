#include "api.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include "json.h"
#include "platform.h"

namespace jy {
namespace {
// First-byte buckets avoid allocating/lowercasing text and scanning it per keyword.
class Matcher {
    std::array<std::vector<std::string_view>, 256> words;
public:
    Matcher(std::initializer_list<std::string_view> list) {
        for (auto w : list) words[static_cast<unsigned char>(w[0])].push_back(w);
    }
    bool matches(const std::string& text) const {
        for (size_t i = 0; i < text.size(); ++i) {
            for (auto w : words[ascii_lower(static_cast<unsigned char>(text[i]))]) {
                if (w.size() > text.size() - i) continue;
                size_t j = 1;
                while (j < w.size() && ascii_lower(static_cast<unsigned char>(text[i + j])) == static_cast<unsigned char>(w[j])) ++j;
                if (j != w.size()) continue;
                const bool boundary = w == "av" || w == "jav" || w == "porn" || w == "xxx";
                if (!boundary || ((i == 0 || !ascii_letter(text[i - 1])) && (i + j == text.size() || !ascii_letter(text[i + j])))) return true;
            }
        }
        return false;
    }
};
const Matcher adult{
    "伦理", "倫理", "三级", "三級", "情色", "色情", "成人", "福利", "写真", "寫真", "里番", "裏番", "肉番",
    "无码", "無碼", "有码", "有碼", "擦边", "擦邊", "自拍", "偷拍", "麻豆", "果冻传媒", "果凍傳媒", "糖心",
    "星空传媒", "天美传媒", "蜜桃传媒", "主播", "私房", "色欲", "淫", "裸", "黄色", "黃色", "黄仓库",
    "老色", "玉兔", "辣椒", "奶香", "森林资源", "细胞网", "黄播", "色播", "草榴", "撸", "約啪", "约啪",
    "约炮", "探花", "裸聊", "同城约", "嫩模", "少妇", "丝袜", "欧美色", "日韩色", "国产自拍", "中文字幕av",
    "porn", "hentai", "jav", "xxx", "av", "新葡京", "澳门葡京", "澳门威尼斯", "威尼斯人", "太阳城", "博彩", "荷官", "网赌"};
const Matcher noise{"电影解说", "電影解說", "解说", "预告片", "預告片", "花絮", "抢先版"};
const Matcher bad_hosts{"laose", "yutu", "lajiao", "naixiang", "senlin", "xibao", "huangcang", "sebo", "madou", "avzy", "ckzy", "fhzy", "ddzy", "lbzy"};
const Matcher categories{"片", "剧", "劇", "秀", "漫", "纪录", "综艺", "綜藝", "电影", "電影", "动画"};
std::atomic<bool> g_hide_commentary{true};

Vod parse_vod(const JVal& v, const std::string& src) {
    Vod out;
    out.src = src;
    static const std::pair<const char*, std::string Vod::*> fields[] = {
        {"vod_id", &Vod::id}, {"vod_name", &Vod::name}, {"vod_pic", &Vod::pic}, {"vod_douban_id", &Vod::douban_id},
        {"vod_remarks", &Vod::remarks}, {"vod_year", &Vod::year}, {"vod_area", &Vod::area}, {"vod_lang", &Vod::lang},
        {"type_name", &Vod::type_name}, {"vod_actor", &Vod::actor}, {"vod_director", &Vod::director},
        {"vod_sub", &Vod::sub}, {"vod_time", &Vod::time}};
    for (const auto& f : fields) out.*f.second = v.s(f.first);
    if (out.pic.empty()) out.pic = v.s("vod_pic_thumb");
    out.score = v.n("vod_score");
    out.total = v.i("vod_total");
    out.content = strip_html(v.s("vod_content"));
    if (out.content.empty()) out.content = strip_html(v.s("vod_blurb"));
    if (out.name.empty()) out.id.clear();
    return out;
}
void parse_routes(const std::string& from, const std::string& urls, Vod& v) {
    const auto names = split(from, "$$$");
    const auto blocks = split(urls, "$$$");
    for (size_t i = 0; i < blocks.size(); ++i) {
        Route r;
        r.name = i < names.size() ? trim(names[i]) : "";
        if (r.name.empty()) r.name = "线路" + std::to_string(i + 1);
        for (const auto& row : split(blocks[i], "#")) {
            const size_t sep = row.find('$');
            if (sep == std::string::npos && !starts_with(row, "http")) continue;
            Episode e{sep == std::string::npos || sep == 0 ? "正片" : trim(row.substr(0, sep)),
                      trim(sep == std::string::npos ? row : row.substr(sep + 1))};
            if (!e.url.empty()) r.eps.push_back(std::move(e));
        }
        if (!r.eps.empty()) v.routes.push_back(std::move(r));
    }
}
bool fetch_json(const Source& s, const std::vector<std::pair<std::string, std::string>>& params, JVal& root, std::string& err) {
    const Resp r = http_get_text(build_url(s.api, params));
    if (!r.ok()) err = r.err.empty() ? "HTTP " + std::to_string(r.status) : r.err;
    else if (!json_parse(r.body, root)) err = "返回不是合法 JSON";
    return err.empty();
}
VodPage fetch_vod_page(const Source& s, int page, const std::vector<std::pair<std::string, std::string>>& params, bool search) {
    VodPage out;
    out.page = page;
    JVal root;
    if (!fetch_json(s, params, root, out.err)) return out;
    const JVal* list = root.find("list");
    if (!list || !list->is_arr()) { out.err = "没有 list 字段"; return out; }
    out.items.reserve(list->arr.size());
    for (const auto& item : list->arr) {
        Vod v = parse_vod(item, s.key);
        if (v.id.empty() || adult.matches(v.type_name) || adult.matches(v.name) || adult.matches(v.remarks) || is_noise_vod(v.name, v.type_name, v.remarks)) continue;
        out.items.push_back(std::move(v));
    }
    out.total = root.i("total");
    out.pages = root.i("pagecount", search ? 1 : 0);
    if (!search && out.pages <= 0 && out.total > 0) out.pages = int((int64_t(out.total) + 19) / 20);
    out.ok = true;
    return out;
}
} // namespace

bool is_adult_text(const std::string& text) { return adult.matches(text); }
bool is_adult_source(const std::string& name, const std::string& api_url) { return adult.matches(name) || adult.matches(api_url) || bad_hosts.matches(api_url); }
void set_hide_commentary(bool on) { g_hide_commentary.store(on); }
bool hide_commentary() { return g_hide_commentary.load(); }
bool is_noise_vod(const std::string& name, const std::string& type_name, const std::string& remarks) {
    return hide_commentary() && (noise.matches(name) || noise.matches(type_name) || noise.matches(remarks));
}
int Vod::ep_count() const {
    size_t n = 0;
    for (const auto& r : routes) n += r.eps.size();
    return int((std::min)(n, size_t((std::numeric_limits<int>::max)())));
}
std::string api_base(std::string api) {
    api = trim(api);
    while (!api.empty() && api.back() == '/') api.pop_back();
    return api;
}
std::string build_url(const std::string& api, const std::vector<std::pair<std::string, std::string>>& params) {
    std::string url = api_base(api);
    for (const auto& p : params) url += (url.find('?') == std::string::npos ? "?" : "&") + p.first + "=" + url_percent_encode(p.second, true);
    return url;
}
VodPage api_list(const Source& s, int category, int page) {
    std::vector<std::pair<std::string, std::string>> params{{"ac", "detail"}, {"pg", std::to_string(page)}};
    if (category > 0 && size_t(category) <= s.cats.size() && !s.cats[size_t(category - 1)].ids.empty()) params.emplace_back("t", s.cats[size_t(category - 1)].ids);
    return fetch_vod_page(s, page, params, false);
}
VodPage api_search(const Source& s, const std::string& keyword, int page) {
    return fetch_vod_page(s, page, {{"ac", "detail"}, {"wd", keyword}, {"pg", std::to_string(page)}}, true);
}
bool api_detail(const Source& s, const std::string& id, Vod& out) {
    JVal root;
    std::string err;
    if (!fetch_json(s, {{"ac", "detail"}, {"ids", id}}, root, err)) return false;
    const JVal* list = root.find("list");
    if (!list || list->list().empty()) return false;
    Vod v = parse_vod(list->arr.front(), s.key);
    if (v.id.empty()) return false;
    parse_routes(list->arr.front().s("vod_play_from"), list->arr.front().s("vod_play_url"), v);
    out = std::move(v);
    return true;
}
bool api_classes(Source& s, int* latency_ms) {
    const auto begin = std::chrono::steady_clock::now();
    const Resp r = http_get_text(build_url(s.api, {{"ac", "list"}, {"pg", "1"}}), 12000);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
    s.latency_ms = int((std::min)(int64_t(elapsed), int64_t((std::numeric_limits<int>::max)())));
    if (latency_ms) *latency_ms = s.latency_ms;
    s.cats.clear();
    JVal root;
    s.alive = r.ok() && json_parse(r.body, root);
    if (!s.alive) return false;
    const JVal* cls = root.find("class");
    if (!cls) return true;
    std::map<int, SourceCat> cats;
    std::vector<int> order;
    for (const JVal& c : cls->list()) {
        const int id = c.i("type_id"), pid = c.i("type_pid");
        const std::string name = trim(c.s("type_name"));
        if (id <= 0 || name.empty()) continue;
        SourceCat& cat = cats[pid ? pid : id];
        if (!pid) {
            if (cat.name.empty()) order.push_back(id);
            cat.name = name;
        } else cat.ids += (cat.ids.empty() ? "" : ",") + std::to_string(id);
    }
    for (int id : order) {
        SourceCat& cat = cats[id];
        if (adult.matches(cat.name) || !categories.matches(cat.name)) continue;
        if (cat.ids.empty()) cat.ids = std::to_string(id);
        s.cats.push_back(std::move(cat));
        if (s.cats.size() == 12) break;
    }
    return true;
}
} // namespace jy
