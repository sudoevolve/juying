// MacCMS requests and metadata. Category 0 means all, otherwise cats[index - 1].
#pragma once
#include <string>
#include <utility>
#include <vector>
namespace jy {
struct Episode {
    std::string name, url;
};
struct Route {
    std::string name;
    std::vector<Episode> eps;
};
struct Vod {
    std::string src, id, douban_id;
    std::string name, pic, backdrop; // Poster and 16:9 still, respectively.
    std::string remarks, year, area, lang, type_name;
    std::string actor, director, content, sub, time;
    double score = 0.0;
    int total = 0;
    int alt_sources = 1;
    std::vector<Route> routes;
    bool has_pic() const { return !pic.empty(); }
    int ep_count() const;
};
struct SourceCat {
    std::string name, ids; // Comma-separated type IDs, including children.
};
struct Source {
    std::string key, name, api;
    bool enabled = true;
    int latency_ms = -1;
    bool alive = false;
    int play_ok = 0, play_fail = 0; // Playback results, independent of API health.
    std::vector<SourceCat> cats;
};
struct VodPage {
    std::vector<Vod> items;
    int page = 1, pages = 1, total = 0;
    bool ok = false;
    std::string err;
};
std::string api_base(std::string api);
std::string build_url(const std::string& api, const std::vector<std::pair<std::string, std::string>>& params);
bool is_adult_text(const std::string& text);
bool is_adult_source(const std::string& name, const std::string& api_url);
void set_hide_commentary(bool on);
bool hide_commentary();
bool is_noise_vod(const std::string& name, const std::string& type_name, const std::string& remarks);
VodPage api_list(const Source& s, int category, int page);
VodPage api_search(const Source& s, const std::string& keyword, int page);
bool api_detail(const Source& s, const std::string& id, Vod& out);
bool api_classes(Source& s, int* latency_ms);
} // namespace jy
