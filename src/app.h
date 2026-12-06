// UI state is protected by mu; owned workers finish before the state is destroyed.
#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "aino.hpp"
#include "api.h"
#include "cloud.h"
#include "cloud_auth.h"
#include "douban.h"
#include "kazumi.h"
#include "platform.h"

namespace jy {
class WorkerPool;
enum class Page { Home = 0, Search = 1, Detail = 2, Library = 3, Settings = 4, Charts = 5, Anime = 6, Cloud = 7 };
struct Fav { std::string name, pic, src, id, year, remarks; };
struct Hist { std::string name, src, id, pic, route, ep, url; long long ts = 0; };
class PosterCache {
public:
    struct Metrics {
        uint64_t requests = 0, hits = 0, submitted = 0, completed = 0;
        uint64_t decode_us = 0, transform_us = 0, decoded_pixels = 0, resident_bytes = 0;
        size_t pending = 0;
    };
    Metrics metrics() const;
    PosterCache(); ~PosterCache();
    std::shared_ptr<aino::Image> get(const std::string& url, int px_w, int px_h, float radius_px = -1.f);
    void clear(); int count() const;
    void set_waker(std::function<void()> w); void set_limit(int n); void shutdown();
private:
    struct State;
    std::unique_ptr<State> state_;
};
class App {
public:
    App(); ~App(); void shutdown();
    bool is_stopping() const { return stopping_.load(); }
    std::vector<Source> sources;
    std::vector<Vod> items, results;
    Vod cur;
    struct SourceOption {
        Vod vod;
        int route = 0;
        std::string label, episode;
        Stream stream;
        StreamQuality quality;
        long long checked_at = 0;
    };
    std::vector<SourceOption> source_options;
    int selected_option = -1, quality_done = 0, quality_total = 0;
    bool quality_busy = false, quality_manual = false;
    std::string quality_note;
    std::vector<Fav> favs;
    std::vector<Hist> hist;
    std::vector<CloudAccount> cloud_accounts;
    int cloud_idx = 0;
    struct CloudCrumb { std::string id, name; };
    std::vector<CloudCrumb> cloud_crumbs;
    std::vector<CloudEntry> cloud_entries;
    bool cloud_busy = false, cloud_testing = false, cloud_test_ok = false;
    std::string cloud_note, cloud_test_note;
    uint64_t cloud_revision = 0, cloud_connected_seq = 0;
    std::vector<LocalWebDavHit> cloud_local_hits;
    bool cloud_scanning = false;
    bool cloud_qr_active = false, cloud_qr_loading = false;
    DriveKind cloud_qr_kind = DriveKind::Quark;
    QrMatrix cloud_qr_matrix;
    std::string cloud_qr_note;
    std::vector<KazumiRule> kazumi_rules;
    bool kazumi_busy = false;
    std::string kazumi_note;
    Page page = Page::Home;
    std::vector<Page> stack;
    int channel = 0, hero_idx = 0, source_idx = 0, category = 0, list_page = 1, list_pages = 1;
    int cur_route = 0, detail_route = 0, theme_mode = 1;
    bool ad_filter = true, hide_commentary = true, auto_online_feeds = false;
    float play_speed = 1.0f;
    int last_ads_removed = 0;
    double last_ads_seconds = 0.0;
    std::string detected_player, keyword, search_active_;
    static constexpr int kShelfCount = 5;
    std::vector<Vod> shelves[kShelfCount], hero_slides;
    bool shelf_busy[kShelfCount]{}, shelf_more[kShelfCount]{}, hero_stills_started = false;
    int shelf_page[kShelfCount]{};
    std::string shelf_note[kShelfCount];
    std::vector<Vod> charts[kChartTabs];
    bool chart_busy[kChartTabs]{}, chart_more[kChartTabs]{};
    long long chart_time[kChartTabs]{};
    std::string chart_note[kChartTabs];
    int chart_page[kChartTabs]{}, chart_tab = 0;
    std::vector<Vod> anime_days[7];
    int anime_day = 0;
    bool anime_busy = false, finding = false;
    long long anime_time = 0;
    std::string anime_note, finding_name;
    struct Feed { std::string url, note; int count = 0; bool ok = false; };
    std::vector<Feed> feeds;
    long long feed_time = 0;
    int feed_count = 0, feed_dup = 0, source_catalog_version = 0;
    bool feed_busy = false;
    std::string feed_note, player_path, status, play_note, update_note, toast;
    bool update_busy = false, play_busy = false;
    float toast_until = 0.0f, now = 0.0f, next_more_at = 0.0f;
    bool list_loading = false, detail_loading = false, search_busy = false;
    int search_done = 0, search_total = 0;
    std::string search_note;
    struct CachedPlay {
        std::string url, referer, route, ep;
        int ads_removed = 0;
        double ads_seconds = 0.0;
        long long ts = 0;
        std::string raw_url, src, id, source_name;
    };
    std::unordered_map<std::string, CachedPlay> play_cache;
    mutable std::recursive_mutex mu;
    std::function<void()> waker;
    PosterCache posters;
    void boot(); void save_config(); void save_library();
    void cloud_select(int idx);
    void cloud_open_folder(const std::string& folder_id, const std::string& name, int crumb_idx = -1);
    void cloud_refresh();
    void cloud_play(const CloudEntry& entry); void cloud_play_hist(const Hist& h);
    void cloud_test_draft(CloudAccount draft); void cloud_reset_test();
    void cloud_quick_connect(CloudAccount draft); void cloud_scan_local();
    void cloud_qr_begin(DriveKind kind); void cloud_qr_cancel();
    void cloud_save_account(CloudAccount acc); void cloud_remove_account(int idx);
    void kazumi_toggle(int idx); void kazumi_remove(int idx);
    void kazumi_import(const std::string& json_or_url); void kazumi_test(int idx);
    void go(Page p); void back();
    void load_home(bool reset); void load_more() { load_home(false); }
    void load_shelf(int idx, bool reset); void load_shelf_more(int idx) { load_shelf(idx, false); } void ensure_hero_stills();
    void search(const std::string& kw);
    void open_detail(const Vod& v);
    void open_editorial(const Vod& v, bool auto_play = false) { match_sources(v, auto_play, false); }
    void refresh_detected_player(); void switch_detail_source();
    void refresh_quality(bool auto_play = false);
    void select_quality_source(int option); // -1 returns to automatic selection
    void play(int route, int ep);
    void play_url_direct(const std::string& url, const std::string& label);
    void toggle_fav(const Vod& v); void remove_fav(int index); void remove_hist(int index);
    bool is_fav(const std::string& src, const std::string& id) const;
    void check_sources(bool all); void refresh_sources_online(bool force) { refresh_feeds(false, force); }
    void load_chart(int tab, bool force); void load_chart_more(int tab);
    void load_anime_calendar(bool force);
    void find_and_open(const std::string& name, const std::string& year, const std::string& alias = {});
    void update_source_catalog(bool force) { refresh_feeds(true, force); }
    void reset_curated_sources() { update_source_catalog(true); }
    void toast_now(const std::string& text); void set_clock(float t);
    void check_update();
    Source* current_source(); const Source* current_source() const;
    std::string source_label(const std::string& key) const;
private:
    struct Match; struct Playback; struct PlayHit; struct FeedBatch; struct QualityScan;
    std::atomic<bool> stopping_{false};
    std::once_flag shutdown_once_;
    std::unique_ptr<WorkerPool> pool_, saves_, quality_pool_;
    StreamProxy proxy_;
    std::mutex proxy_mu_;
    int cloud_gen_ = 0, cloud_test_gen_ = 0, cloud_qr_gen_ = 0, kazumi_gen_ = 0;
    std::string cloud_play_account_;
    int probe_pending_ = 0, list_gen_ = 0, search_gen_ = 0, detail_gen_ = 0, play_gen_ = 0;
    int quality_gen_ = 0;
    bool quality_play_locked_ = false;
    void reset_quality();
    void choose_quality();
    void finish_quality(const std::shared_ptr<QualityScan>& scan, bool timeout = false);
    int shelf_gen_[kShelfCount]{};
    bool probe_again_ = false;
    std::chrono::steady_clock::time_point shelf_retry_[kShelfCount]{};
    std::unordered_map<std::string, std::string> stills_;
    void async(std::function<void()> job, bool priority = false);
    void wake() { std::lock_guard<std::recursive_mutex> lk(mu); if (!is_stopping() && waker) waker(); }
    std::string path(const char* name) const { return data_dir() + '/' + name; }
    void persist(const char* name, std::string text);
    void save_cloud(); void save_kazumi(); void cloud_load(bool force);
    void cloud_qr_schedule(std::shared_ptr<CloudQrSession> session, int gen,
                           std::chrono::steady_clock::time_point deadline);
    void finish_search(int gen, const std::string& word, VodPage result);
    void reorder_by_health();
    void fetch_chart(int tab, int page);
    void request_still(const std::string& id);
    void match_sources(Vod seed, bool auto_play, bool from_find);
    void select_match(const std::shared_ptr<Match>& race, bool ready, bool timer = false);
    void finish_playback(const std::shared_ptr<Playback>& race, PlayHit hit);
    void play_fallback_sources(const std::shared_ptr<Playback>& race, int route, int ep, const std::string& wanted, bool pinned);
    void refresh_feeds(bool catalog, bool force);
    void apply_feeds(const std::shared_ptr<FeedBatch>& batch);
};
} // namespace jy
