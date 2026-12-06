// 聚影 · Shared presentation state; rendering and interaction live in ui.cpp.
#pragma once
#include <string>
#include <unordered_map>
#include "aino.hpp"
#include "app.h"

namespace jy {
struct BackdropTransition;
struct HeroMorph {
    bool active = false, reverse = false;
    aino::Rect from_rect, last_detail_poster, origin_rect;
    std::string pic, title;
    float start_t = -10.0f;
};
struct UiState {
#ifdef AINO_RENDER_DIAGNOSTICS
    bool diagnostic_original_effects = false, diagnostic_original_blend = false;
#endif
    int lib_tab = 0, anime_mode = 0, search_filter = 0, ep_range = 0;
    int applied_theme = -1;
    std::string new_name, new_api;
    bool cloud_add_open = false, cloud_sort_size = false;
    bool cloud_manual = false, cloud_scan_started = false, cloud_password_hint = false;
    uint64_t cloud_connected_seen = 0;
    CloudAccount cloud_draft;
    std::string cloud_filter, cloud_rows_key, kazumi_import_text;
    int cloud_chip_first = 0, cloud_chip_selected = -1;
    uint64_t cloud_rows_revision = uint64_t(-1);
    std::vector<size_t> cloud_rows;
    std::unordered_map<size_t, bool> cloud_subtitles;
    float search_due = -1.0f;
    bool detail_expanded = false, detail_reverse_eps = false;
    bool source_picker_open = false;
    int source_list_first = 0;
    std::string detail_key, auto_play_key;
    int hero_idx = 0, prev_hero_idx = 0, hero_dir = 1;
    float hero_switch_t = -10.0f, hero_auto_t = 0.0f, hero_pause_t = -1.0f;
    std::shared_ptr<BackdropTransition> hero_blend;
    Page last_page = Page::Home;
    int last_channel = 0, page_dir = 0;
    float page_enter_t = -10.0f;
    HeroMorph morph;
    float rail_target[6] = {}, rail_anim[6] = {};
    int rail_drag = -1;
    float rail_drag_from = 0;
    float theme_fade_t = -10.0f;
    aino::Color theme_fade_from = aino::Color::hex(0x0B0C0E);
    std::string last_toast;
    float toast_enter_t = -10.0f, toast_deadline = -1.0f;
    float tap_px = -1e6f, tap_py = -1e6f;
    bool tap_blocked = false;
    std::string view_key, anim_key;
    std::unordered_map<std::string, float> scroll_mem;
    float restore_to = -1.0f, last_offset = 0.0f, anim = 0.0f;
    bool reset_scroll = false;
};
void draw_app(aino::Ui& ui, App& app, aino::Window& win, UiState& st);
} // namespace jy
