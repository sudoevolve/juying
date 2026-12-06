// 聚影 · One component vocabulary for cinema scenes, channels, rails and controls.
#include "ui.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include "platform.h"
#include "text.h"
#include "version.h"
#include "image_blend.h"

namespace jy {
using aino::Color;
using aino::Rect;
using aino::Style;
using aino::SystemIcon;
using aino::Transform;
using aino::Vec2;

// Retain the last rendered image when a transition is interrupted or an image is late.
struct BackdropTransition {
    std::shared_ptr<aino::Image> target, from;
    aino::Image frame;
    float started = -10;
    const aino::Image& sample(std::shared_ptr<aino::Image> next, float now, bool original = false) {
        if (next && target != next) {
            from = frame.pixels.empty() ? target : std::make_shared<aino::Image>(frame);
            target = std::move(next);
            started = now;
        }
        const float t = std::clamp((now - started) / .52f, 0.f, 1.f);
        if (!target) return frame;
        if (!from || t >= 1 || from->width != target->width || from->height != target->height) {
            frame.pixels.clear();
            return *target;
        }
        frame.width = target->width;
        frame.height = target->height;
        frame.pixels.resize(target->pixels.size());
        const int a = int((t * t * (3 - 2 * t)) * 256);
#ifdef AINO_RENDER_DIAGNOSTICS
        if (original) {
            for (size_t i = 0; i < frame.pixels.size(); ++i)
                frame.pixels[i] = uint8_t((int(from->pixels[i])*(256-a) + int(target->pixels[i])*a + 128)>>8);
        } else
#endif
        crossfade_rgba(from->pixels.data(), target->pixels.data(), frame.pixels.data(), frame.pixels.size(), unsigned(a));
        return frame;
    }
};
namespace {
constexpr float kNarrow = 760;
constexpr int kEpChunk = 20;
const std::vector<std::string> kNav = {"首页", "剧集", "电影", "动漫", "综艺", "纪录片", "榜单"};
const std::vector<std::string> kShelves = {"今日热播", "院线与新片", "热门番剧", "热门综艺", "精选纪录片"};
const std::vector<std::string> kWeek = {"周一", "周二", "周三", "周四", "周五", "周六", "周日"};
const std::vector<std::string> kFilters = {"全部", "剧集", "电影", "动漫", "综艺"};
const std::vector<std::string> kAnimeModes = {"新番表", "热门番剧"}, kLibraryTabs = {"收藏", "历史"};
uint64_t id(const std::string& s, uint64_t seed = 14695981039346656037ULL) {
    for (unsigned char c : s) seed = (seed ^ c) * 1099511628211ULL;
    return seed;
}
uint64_t part(uint64_t seed, int n) { return (seed ^ (uint64_t(n) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2))) * 1099511628211ULL; }
float unit(float v) { return std::clamp(v, 0.f, 1.f); }
Rect interpolate(Rect a, Rect b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.w + (b.w - a.w) * t, a.h + (b.h - a.h) * t};
}
aino::Theme make_theme(bool dark) {
    auto t = dark ? aino::Theme::dark() : aino::Theme::light();
    t.font_family = pick_ui_font(false);
    t.font_family_mono = pick_ui_font(true);
    t.window_bg = Color::hex(dark ? 0x0B0C0E : 0xF5F6F8);
    t.title_bg = t.sidebar_bg = t.window_bg;
    t.card_bg = t.popover_bg = Color::hex(dark ? 0x121418 : 0xFFFFFF);
    t.control_bg = Color::hex(dark ? 0x191C22 : 0xECEEF2);
    t.label = Color::hex(dark ? 0xF2F4F7 : 0x121418);
    t.label2 = t.label.with_alpha(195);
    t.label3 = t.label.with_alpha(dark ? 148 : 158);
    t.separator = t.label.with_alpha(24);
    t.input_border = t.label.with_alpha(42);
    t.fill = t.label.with_alpha(18);
    t.fill_hover = t.label.with_alpha(34);
    t.yellow = t.orange = Color::hex(dark ? 0xE2B659 : 0xB8841E);
    t.set_tint(t.yellow);
    return t;
}
struct Grid {
    int cols;
    float width, poster, height, gap;
    Grid(float w, bool narrow) : cols(narrow ? (w >= 540 ? 4 : 3) : std::clamp(int((w + 15) / 155), 4, 7)), gap(narrow ? 12 : 15) {
        width = std::floor((w - gap * (cols - 1)) / cols);
        poster = std::floor(width * 1.5f);
        height = poster + 46;
    }
    float extent(int count) const { return std::max(240.f, float((count + cols - 1) / cols) * (height + gap)); }
};
struct View {
    aino::Ui& ui;
    App& app;
    UiState& st;
    const aino::Theme& th;
    Rect area;
    Rect blocked[2]; // Rail chevrons own their hit targets before the underlying cards.
    bool narrow, drawing_body = true;
    float pad, cw, top, bar;
    Grid grid;
    View(aino::Ui& u, App& a, UiState& s) : ui(u), app(a), st(s), th(u.theme()),
        area(0, 0, u.width(), u.height() - (u.width() < kNarrow && a.page != Page::Detail ? 60 : 0)),
        narrow(u.width() < kNarrow), pad(narrow ? 16 : 40), cw(area.w - 2 * pad),
        top(narrow ? 16 : (area.w < 1100 ? 130 : 86)), bar(narrow ? 0 : top - 22), grid(cw, narrow) {}
    float tween(uint64_t key, float value, float duration = .18f) { return ui.tween(key, value, duration, aino::easing::out_quint); }
    void repaint() { ui.request_animation_frame(); }
    bool visible(Rect r) const { return r.intersects(area); }
    bool tap(Rect r) {
        const bool over = ui.hovered(r);
        if (over) ui.set_cursor(aino::Cursor::Hand);
        const auto& in = ui.input();
        if (drawing_body && !narrow && in.mouse.y < bar) return false;
        for (const auto& b : blocked) if (b.contains(in.mouse) || b.contains(st.tap_px, st.tap_py)) return false;
        if (!over || !in.released[0] || st.tap_blocked || !r.contains(st.tap_px, st.tap_py)) return false;
        if (std::hypot(in.mouse.x - st.tap_px, in.mouse.y - st.tap_py) > 8) return false;
        st.tap_blocked = true;
        repaint();
        return true;
    }
    const std::string& elide(const std::string& s, float width, float font, int weight, bool serif = false) {
        static std::unordered_map<uint64_t, std::string> cache;
        const uint64_t key = part(part(part(id(s), int(width * 2)), int(font * 4)), weight * 2 + int(serif));
        if (auto it = cache.find(key); it != cache.end()) return it->second;
        auto measure = [&](const std::string& v) { return serif ? ui.mono_width(v, font, weight) : ui.text_width(v, font, weight); };
        std::string out = s;
        if (measure(s) > width) {
            size_t lo = 0, hi = s.size();
            while (lo < hi) {
                size_t mid = (lo + hi + 1) / 2;
                size_t end = mid;
                while (end < s.size() && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) ++end;
                if (measure(s.substr(0, end) + "…") <= width) lo = end;
                else hi = mid - 1;
            }
            while (lo && lo < s.size() && (static_cast<unsigned char>(s[lo]) & 0xC0) == 0x80) --lo;
            out = measure("…") <= width ? s.substr(0, lo) + "…" : "";
        }
        if (cache.size() > 4096) cache.clear();
        return cache.emplace(key, std::move(out)).first->second;
    }
    void text(const std::string& s, Rect r, float font = 13, Color c = Color::none(), int weight = 400, bool center = false, bool serif = false) {
        if (r.w <= 0 || !visible(r)) return;
        if (c.is_none()) c = th.label;
        const auto& show = elide(s, r.w, font, weight, serif);
        if (serif) ui.draw_mono_text(show, r.x, r.y + std::max(0.f, (r.h - ui.line_height(font)) / 2), c, font, weight);
        else ui.draw_text(show, r, c, center ? Style().font(font).weight(weight).center().middle() : Style().font(font).weight(weight).middle());
    }
    void panel(Rect r, Color c, float radius = 12) {
        ui.fill_rect(r, c, radius);
        ui.stroke_rect(r, th.separator, radius, 1);
    }
    bool button(const std::string& label, Rect r, uint64_t key, SystemIcon icon = SystemIcon::Count, bool primary = false, bool photo = false, bool active = false, bool accent = false) {
        const float h = tween(key, ui.hovered(r) ? 1.f : 0.f);
        const float press = tween(key ^ 0x55, ui.hovered(r) && ui.input().down[0] ? 1.f : 0.f, .11f);
        Transform tf;
        tf.origin = {r.cx(), r.cy()};
        tf.scale = 1 - press * .035f;
        ui.push_transform(tf);
        const Color ink = photo ? Color::white() : th.label;
        if (photo && !primary) ui.backdrop_blur(r, r.h / 2, 10);
        const Color fill = accent ? th.yellow : primary ? ink : active ? th.yellow.with_alpha(36) : ink.with_alpha(uint8_t(20 + 22 * h));
        panel(r, fill, r.h / 2);
        const Color fg = accent ? Color::hex(0x0B0C0E) : primary ? (photo ? Color::hex(0x0B0C0E) : th.window_bg) : active ? th.yellow : ink;
        const float available = r.w - (icon == SystemIcon::Count ? 12 : 34);
        const float font = std::clamp(12.5f * available / std::max(1.f, ui.text_width(label, 12.5f, 500)), 10.f, 12.5f);
        const auto title = elide(label, available, font, 500);
        const float iw = icon == SystemIcon::Count ? 0 : 15, gap = title.empty() || !iw ? 0 : 6;
        const float x = r.cx() - (iw + gap + ui.text_width(title, font, 500)) / 2;
        if (iw) ui.system_icon(icon, Rect(x, r.cy() - iw / 2, iw, iw), fg);
        text(title, Rect(x + iw + gap, r.y, r.right() - x - iw - gap, r.h), font, fg, 500);
        ui.pop_transform();
        return tap(r);
    }
    int segments(const std::vector<std::string>& labels, int active, Rect r, uint64_t key, int columns = 0, bool underline = false) {
        const int cols = columns ? columns : int(labels.size());
        const float w = (r.w - 6 * (cols - 1)) / cols;
        int clicked = -1;
        for (int i = 0; i < int(labels.size()); ++i) {
            const Rect b(r.x + (i % cols) * (w + 6), r.y + (i / cols) * (r.h + 6), w, r.h);
            if (i == active) {
                const Rect target = underline ? Rect(b.x + 4, b.bottom() - 2, b.w - 8, 2) : b;
                const Rect pill(r.x + tween(key ^ 0x11, target.x - r.x, .28f),
                    r.y + tween(key ^ 0x22, target.y - r.y, .28f),
                    tween(key ^ 0x33, target.w, .28f), target.h);
                ui.fill_rect(pill, th.yellow.with_alpha(underline ? 255 : 38), underline ? 1 : 14);
            }
            text(labels[i], b, 12, i == active ? th.yellow : th.label2, i == active ? 600 : 500, true);
            if (tap(b)) clicked = i;
        }
        return clicked;
    }
    float header(const std::string& title, float y, const std::vector<std::string>& tabs = {}, int* active = nullptr, float reserve = 0) {
        text(title, Rect(pad, y, cw - reserve, 34), 26, th.label, 600, false, true);
        if (!active) return y + 50;
        const bool below = narrow || reserve > 0 || title.size() > 12;
        const float x = below ? pad : pad + 90;
        const float ty = y + (below ? 42 : 4);
        if (int hit = segments(tabs, *active, Rect(x, ty, below ? cw : std::min(400.f, cw - 90), 30), id(title)); hit >= 0) *active = hit;
        return ty + 44;
    }
    float scroll(float height) {
        auto sc = ui.scroll(area, height);
        if (st.restore_to >= 0) {
            sc.to(st.restore_to);
            st.anim = sc.y();
            st.restore_to = -1;
        }
        const float diff = sc.y() - st.anim;
        st.anim += diff * (1 - std::exp(-22 * std::clamp(ui.frame_dt(), .002f, .05f)));
        if (std::fabs(diff) > .35f) repaint();
        else st.anim = sc.y();
        st.last_offset = st.anim;
        return st.anim;
    }
    std::shared_ptr<aino::Image> image(const Vod& v, Rect r, bool backdrop = false, Vec2 fixed = {}, float radius = -1.f) {
        const float scale = ui.dpi_scale();
        const int w = std::max(1, int(std::lround((fixed.x > 0 ? fixed.x : r.w) * scale)));
        const int h = std::max(1, int(std::lround((fixed.y > 0 ? fixed.y : r.h) * scale)));
        const float rpx = radius >= 0.f ? radius * scale : (backdrop ? 0.f : 10.f * scale);
        auto img = app.posters.get(backdrop && !v.backdrop.empty() ? v.backdrop : v.pic, w, h, rpx);
        return !img && backdrop && !v.backdrop.empty() ? app.posters.get(v.pic, w, h, rpx) : img;
    }
    void poster(const Vod& v, Rect r, Vec2 fixed = {}, bool border = true) {
        if (auto img = image(v, r, false, fixed, 10.f)) {
            Rect pixels = r;
            const float dpi = ui.dpi_scale();
            // The cache rounds to whole physical pixels. At fractional density
            // (e.g. Android 400dpi = 2.5), mapping it back to the unrounded box
            // accidentally resamples every cover on every frame. Preserve the
            // cache's natural size and align X; keep Y fractional for smooth scroll.
            // Actual resizes (the detail poster flight) still use bilinear sampling.
            if (std::fabs(img->width-r.w*dpi) <= .51f && std::fabs(img->height-r.h*dpi) <= .51f) {
                pixels.x = std::round(r.x*dpi)/dpi;
                pixels.w = float(img->width)/dpi;
                pixels.h = float(img->height)/dpi;
            }
            ui.draw_image(*img, pixels);
        }
        else {
            ui.fill_rect_grad(r, th.control_bg, th.card_bg, 10);
            text(v.name.empty() ? "聚影" : v.name, r.inset(10), 12, th.label2, 500, true);
        }
        if (border) ui.stroke_rect(r, th.separator, 10, 1);
    }
    void scene(const Vod& v, Rect r, bool cinematic = false, float parallax = 0, BackdropTransition* blend = nullptr) {
        ui.push_clip(r);
        auto img = image(v, r, true);
        const aino::Image* picture = img.get();
        if (blend) picture = &blend->sample(img, ui.time()
#ifdef AINO_RENDER_DIAGNOSTICS
            , st.diagnostic_original_blend
#endif
        );
        Transform cam;
        cam.origin = {r.cx(), r.cy()};
        cam.translate = {0, parallax};
        // Keep the backdrop at its cached physical size. Even a 2.5% arrival zoom
        // turns a row copy into full bilinear resampling for the whole hero.
        // The crossfade and parallax still provide the transition.
#ifdef AINO_RENDER_DIAGNOSTICS
        if (st.diagnostic_original_effects)
            cam.scale = 1 + (blend ? .025f * (1 - unit((ui.time() - blend->started) / .52f)) : 0);
#endif
        ui.push_transform(cam);
        if (picture && !picture->pixels.empty()) ui.draw_image(*picture, r);
        else ui.fill_rect_grad(r, th.control_bg, th.window_bg, 0);
        ui.pop_transform();
        if (blend && img && ui.time() - blend->started < .52f) repaint();
        const Color edge = cinematic && th.is_dark() ? Color::hex(0x0B0C0E) : th.window_bg;
        ui.fill_rect(r, edge.with_alpha(cinematic ? (th.is_dark()?72:136) : 170), 0);
        ui.fill_rect_grad(r, edge.with_alpha(cinematic ? (th.is_dark()?20:96) : 80), edge.with_alpha(245), 0);
        ui.fill_rect_grad(Rect(r.x, r.bottom() - 64, r.w, 64), th.window_bg.with_alpha(0), th.window_bg, 0);
        ui.pop_clip();
    }
    std::string metadata(const Vod& v) {
        char score[16] = {};
        if (v.score > .05) std::snprintf(score, sizeof score, "%.1f", v.score);
        std::string out = score;
        for (const auto* value : {&v.year, &v.area, &v.type_name}) if (!value->empty()) out += (out.empty() ? "" : " · ") + *value;
        return out;
    }
    void open(const Vod& item, Rect from, bool play) {
        const Vod v = item;
        st.morph = {true, false, from, st.morph.last_detail_poster, from, v.pic, v.name, ui.time()};
        st.auto_play_key.clear();
        if (play && !v.routes.empty()) {
            if(v.src.rfind("kz:",0)==0){app.open_detail(v);st.auto_play_key=v.src+"|"+v.id;}
            else if(app.channel==3 || v.type_name.find("动漫")!=std::string::npos || v.type_name.find("动画")!=std::string::npos)app.open_editorial(v,true);
            else {app.go(Page::Detail); app.cur = v; app.detail_loading = false; app.detail_route = app.cur_route = 0; app.refresh_quality(true);}
        } else if (v.id.empty() || v.src == "douban" || v.src == "bangumi" || v.src == "chart") app.open_editorial(v, play);
        else { app.open_detail(v); if (play) st.auto_play_key = v.src + "|" + v.id; }
        repaint();
    }
    void back() {
        if (app.page == Page::Detail) { st.morph.from_rect = st.morph.last_detail_poster; st.morph.reverse = st.morph.active = true; st.morph.start_t = ui.time(); }
        app.back(); repaint();
    }
    void finish_play_intent() {
        if (st.auto_play_key.empty()) return;
        if (app.page != Page::Detail || st.auto_play_key != app.cur.src + "|" + app.cur.id) st.auto_play_key.clear();
        else if (!app.detail_loading && !app.quality_busy) { st.auto_play_key.clear(); if (!app.cur.routes.empty()) app.play(app.detail_route, 0); }
    }
    template<class T> Vod library_item(const T& item) { Vod v; v.src = item.src; v.id = item.id; v.name = item.name; v.pic = item.pic; return v; }
    void resume(const Hist& h, Rect from) {
        if (h.src.rfind("cloud:", 0) == 0) app.cloud_play_hist(h);
        else if (!h.url.empty() && h.src.rfind("kz:", 0) != 0) app.play_url_direct(h.url, h.name + " " + h.ep);
        else open(library_item(h), from, true);
    }
    void empty(float y, bool busy, const std::string& note, std::function<void()> retry = {}, int rows = 2) {
        if (busy) {
            const Color c = th.label.with_alpha(uint8_t(14 + 6 * std::sin(ui.time() * 2.8f)));
            for (int i = 0; i < grid.cols * rows; ++i) {
                Rect r(pad + i % grid.cols * (grid.width + grid.gap), y + i / grid.cols * (grid.height + grid.gap), grid.width, grid.poster);
                if (visible(r)) ui.fill_rect(r, c, 10);
            }
            ui.request_frame_in(.1f);
        } else {
            text(note.empty() ? "暂时没有影片" : note, Rect(pad, y + 16, cw - (retry ? 90 : 0), 40), 13, th.label3);
            if (retry && button("重试", Rect(pad + cw - 76, y + 20, 76, 32), id(note))) retry();
        }
    }
    void card(const Vod& v, Rect cell, uint64_t key, int rank = 0) {
        const float hover = tween(key, ui.hovered(cell) ? 1.f : 0.f, .24f);
        const Rect p(cell.x, cell.y - 5 * hover, cell.w, cell.h - 46);
        const Rect orb(p.right() - 40, p.bottom() - 40, 32, 32);
        if (hover > .01f) ui.drop_shadow(p, 10, 14 * hover, Color(0, 0, 0, uint8_t(100 * hover)), 4 * hover);
        poster(v, p, {}, false);
        ui.fill_rect_grad(Rect(p.x, p.bottom() - p.h * .4f, p.w, p.h * .4f), Color(11, 12, 14, 0), Color(11, 12, 14, 220), 10);
        ui.stroke_rect(p, th.separator, 10, 1);
        if (rank) text(std::to_string(rank), Rect(p.x + 8, p.bottom() - 42, 48, 38), 30, Color::hex(0xE2B659), 600, false, true);
        if (hover > .45f && button("", orb, key ^ 0x77, SystemIcon::Play, true, true)) open(v, p, true);
        if (v.score > .05 && hover < .45f) {
            char score[16];
            std::snprintf(score, sizeof score, "%.1f", v.score);
            text(score, Rect(p.right() - 38, p.bottom() - 26, 32, 20), 12, Color::hex(0xE2B659), 600, true);
        }
        text(v.name, Rect(cell.x, cell.bottom() - 38, cell.w, 20), 13.5f, th.label, 500);
        text(v.type_name.empty() ? (v.year.empty() ? v.remarks : v.year) : v.type_name,
            Rect(cell.x, cell.bottom() - 17, cell.w, 16), 11.5f, th.label3);
        if (tap(cell)) open(v, p, false);
    }
    template<class ItemAt> void cards(float y, int count, ItemAt item_at, uint64_t key) {
        const float step = grid.height + grid.gap;
        const int first = std::max(0, int(std::floor((-y - 16) / step))) * grid.cols;
        const int last = std::min(count, (int(std::ceil((area.bottom() - y + 16) / step)) + 1) * grid.cols);
        for (int i = first; i < last; ++i) {
            const auto& v = item_at(i);
            card(v, Rect(pad + i % grid.cols * (grid.width + grid.gap), y + i / grid.cols * step, grid.width, grid.height), id(v.src + v.id + v.name, key));
        }
    }
    void navigate(int channel, bool popular = false) {
        st.page_dir = channel > app.channel ? 1 : -1;
        if (channel == 6) { app.go(Page::Charts); app.load_chart(app.chart_tab, false); }
        else {
            if (app.page != Page::Home) app.go(Page::Home);
            app.channel = channel;
            if (channel == 3) { st.anime_mode = popular ? 1 : 0; if (!popular) app.load_anime_calendar(false); }
        }
        st.reset_scroll = true;
    }
    void search_input(Rect r) {
        panel(r, th.control_bg, 18);
        ui.system_icon(SystemIcon::Search, Rect(r.x + 12, r.cy() - 7, 14, 14), th.label3);
        Style style = Style().font(13).background(Color::none()).hint("搜索片名");
        style.border_width = 0;
        if (ui.input(&app.keyword, Rect(r.x + 32, r.y + 3, r.w - 64, r.h - 6), style)) st.search_due = ui.time() + .35f;
        if (!app.keyword.empty() && button("", Rect(r.right() - 28, r.cy() - 12, 24, 24), id("search.clear"), SystemIcon::Close)) {
            st.search_due = -1;
            app.search("");
        }
    }
    void chrome() {
        drawing_body = false;
        if (narrow) {
            if (app.page == Page::Detail) return;
            const Rect r(0, area.bottom(), area.w, 60);
            ui.backdrop_blur(r, 0, 16);
            panel(r, th.window_bg.with_alpha(238), 0);
            const Page pages[] = {Page::Home, Page::Charts, Page::Search, Page::Cloud, Page::Library};
            const SystemIcon icons[] = {SystemIcon::Card, SystemIcon::Chart, SystemIcon::Search, SystemIcon::Folder, SystemIcon::Star};
            const char* labels[] = {"首页", "榜单", "搜索", "网盘", "我的"};
            for (int i = 0; i < 5; ++i) {
                const Rect b(i * area.w / 5, r.y, area.w / 5, r.h);
                const Color c = app.page == pages[i] ? th.yellow : th.label3;
                if (app.page == pages[i]) ui.fill_rect(Rect(r.x + tween(id("mobile.indicator"), b.cx() - 12 - r.x), r.y + 1, 24, 2), th.yellow, 1);
                ui.system_icon(icons[i], Rect(b.cx() - 9, b.y + 9, 18, 18), c);
                ui.draw_text(labels[i], Rect(b.x, b.y + 32, b.w, 16), c, Style().font(11).center());
                if (tap(b)) {
                    if (i < 2) navigate(i == 0 ? 0 : 6);
                    else app.go(pages[i]);
                }
            }
            return;
        }
        const bool photo = th.is_dark() && app.page == Page::Home && app.channel == 0 && st.last_offset < 70;
        const Rect r(0, 0, area.w, bar);
        ui.backdrop_blur(r, 0, 16);
        panel(r, (photo ? Color::hex(0x0B0C0E) : th.window_bg).with_alpha(photo ? 126 : 238), 0);
        std::vector<DragExcludeRect> excludes;
        auto control = [&](std::string label, Rect b, uint64_t key, SystemIcon icon = SystemIcon::Count, bool active = false) {
            excludes.push_back({b.x, b.y, b.w, b.h});
            return button(label, b, key, icon, false, photo, active);
        };
        if (app.page == Page::Home || app.page == Page::Charts) {
            if (control("聚影", Rect(24, 15, 82, 34), id("brand"), SystemIcon::Play)) navigate(0);
        } else if (control("", Rect(24, 15, 34, 34), id("back"), SystemIcon::Prev)) back();
        float right = area.w - 12;
        if (window_is_frameless()) {
            const char* labels[] = {"×", window_is_maximized() ? "❐" : "□", "—"};
            for (int i = 0; i < 3; ++i) {
                right -= 38;
                if (control(labels[i], Rect(right, 17, 34, 30), part(id("window"), i))) {
                    if (i == 0) window_close_native();
                    else if (i == 1) window_toggle_maximize();
                    else window_minimize();
                }
            }
            right -= 8;
        }
        const Page pages[] = {Page::Settings, Page::Library, Page::Cloud, Page::Search};
        const SystemIcon icons[] = {SystemIcon::Settings, SystemIcon::Star, SystemIcon::Folder, SystemIcon::Search};
        for (int i = 0; i < 4; ++i) {
            right -= 40;
            if (control("", Rect(right, 15, 34, 34), part(id("utility"), i), icons[i], app.page == pages[i])) app.go(pages[i]);
        }
        const Rect dock((area.w - 420) / 2, area.w < 1100 ? 66 : 13, 420, 38);
        panel(dock, (photo ? Color::hex(0x121418) : th.card_bg).with_alpha(220), 19);
        const int current = app.page == Page::Charts ? 6 : app.page == Page::Home ? app.channel : -1;
        if (current >= 0) ui.fill_rect(Rect(dock.x + tween(id("nav.indicator"), 24.f + current * 59.f), dock.y + 31, 17, 2), th.yellow, 1);
        for (int i = 0; i < 7; ++i)
            if (control(kNav[i], Rect(dock.x + 4 + i * 59, dock.y + 4, 57, 30), part(id("nav"), i), SystemIcon::Count,
                app.page == Page::Charts ? i == 6 : app.page == Page::Home && app.channel == i)) navigate(i);
        const bool top_search = (right - dock.right() - 30) >= 220 && area.w >= 1100;
        if (top_search && app.page == Page::Search) {
            const Rect input(dock.right() + 18, 15, right - dock.right() - 30, 34);
            excludes.push_back({input.x, input.y, input.w, input.h});
            search_input(input);
        }
        if (window_is_frameless()) window_set_drag_region(bar, ui.dpi_scale(), excludes);
    }
    void feature(const Vod& v, Rect r, bool best = false) {
        scene(v, r, !best);
        const Rect seed(r.x + 20, r.y + 16, best ? 114.f : 90.f, best ? 171.f : 135.f);
        if (best) poster(v, seed);
        const float x = best ? seed.right() + 24 : r.x + 24, w = r.right() - x - 24;
        text(v.name, Rect(x, r.y + 24, w, 34), 26, best || !th.is_dark() ? th.label : Color::white(), 600, false, true);
        text(metadata(v), Rect(x, r.y + 65, w, 24), 13, best || !th.is_dark() ? th.label2 : Color(242, 244, 247, 205));
        for (int i = 0; i < 2; ++i)
            if (button(i ? "详情" : "播放", Rect(x + i * 102, r.y + 108, i ? 74.f : 92.f, 36), part(id("feature"), i),
                i ? SystemIcon::Info : SystemIcon::Play, i == 0, !best && th.is_dark())) open(v, seed, i == 0);
    }
    void hero(Rect r) {
        if (!visible(r)) {
            if (st.hero_pause_t < 0) st.hero_pause_t = ui.time();
            return;
        }
        if (app.hero_slides.empty()) {
            // The hero owns one skeleton row. Also clip it before the 16px
            // overlap reserved for Continue watching and the following shelves.
            ui.push_clip(Rect(r.x,r.y,r.w,std::max(0.f,r.h-16)));
            scene(Vod{}, r, true);
            empty(r.y + 180, app.shelf_busy[0], "精选影片暂不可用", [&] { app.load_shelf(0, true); },1);
            ui.pop_clip();
            return;
        }
        const int n = std::min(5, int(app.hero_slides.size()));
        st.hero_idx = std::clamp(st.hero_idx, 0, n - 1);
        auto change = [&](int next) {
            next = (next + n) % n;
            if (next == st.hero_idx) return;
            st.prev_hero_idx = st.hero_idx;
            st.hero_idx = next;
            st.hero_switch_t = st.hero_auto_t = ui.time();
            if (st.hero_pause_t >= 0) st.hero_pause_t = ui.time();
            repaint();
        };
        const bool paused = narrow || ui.hovered(r);
        if (paused && st.hero_pause_t < 0) st.hero_pause_t = ui.time();
        if (!paused && st.hero_pause_t >= 0) {
            st.hero_auto_t += ui.time() - st.hero_pause_t;
            st.hero_pause_t = -1;
        }
        if (st.hero_auto_t <= 0) st.hero_auto_t = ui.time();
        if (!paused && n > 1) {
            if (ui.time() - st.hero_auto_t >= 9) change(st.hero_idx + 1);
            ui.request_frame_in(.1f);
            image(app.hero_slides[(st.hero_idx + 1) % n], r, true);
        }
        if (ui.input().key_pressed[aino::KEY_LEFT]) change(st.hero_idx - 1);
        if (ui.input().key_pressed[aino::KEY_RIGHT]) change(st.hero_idx + 1);
        if (!st.hero_blend) st.hero_blend = std::make_shared<BackdropTransition>();
        const Vod& v = app.hero_slides[st.hero_idx];
        scene(v, r, true, std::max(0.f, st.last_offset) * .35f, st.hero_blend.get());
        const float t = aino::easing::out_quint(unit((ui.time() - st.hero_switch_t) / .38f));
        const float x = pad + (narrow ? 0 : 8), y = r.bottom() - (narrow ? 194 : 234) + (1 - t) * 10;
        const float width = std::min(cw, narrow ? cw : 600.f);
        text("JUYING ORIGINAL SELECTION", Rect(x, y, width, 20), 11, Color::hex(0xE2B659), 600);
        text(v.name, Rect(x, y + 26, width, narrow ? 44.f : 58.f), narrow ? 30.f : 46.f, th.label, 600, false, true);
        text(metadata(v), Rect(x, y + (narrow ? 74 : 90), width, 24), 13, th.label2);
        for (int i = 0; i < 2; ++i)
            if (button(i ? "影片详情" : "立即播放", Rect(x + i * 128, y + (narrow ? 108 : 126), i ? 102.f : 118.f, 40),
                part(id("hero.action"), i), i ? SystemIcon::Info : SystemIcon::Play, i == 0, th.is_dark())) open(v, Rect(x, y, 160, 240), i == 0);
        if (n > 1 && (paused || narrow)) {
            for (int i = 0; i < 2; ++i)
                if (button("", Rect(i ? r.right() - 50 : r.x + 16, r.y + (narrow ? 110 : 170), 34, 40), part(id("hero.arrow"), i),
                    i ? SystemIcon::Next : SystemIcon::Prev, false, th.is_dark())) change(st.hero_idx + (i ? 1 : -1));
        }
        float xthumb = narrow ? r.cx() - n * 12 : r.right() - pad - n * 74 - 32;
        for (int i = 0; i < n; ++i) {
            const float width_thumb = narrow ? 18 : tween(part(id("hero.thumb"), i), i == st.hero_idx ? 98 : 66, .3f);
            const Rect thumb(xthumb, r.bottom() - (narrow ? 32 : 66), width_thumb, narrow ? 4.f : 42.f);
            if (!narrow) {
                if (auto img = image(app.hero_slides[i], thumb, true, {98, 42}, 6.f)) ui.draw_image(*img, thumb);
                ui.fill_rect(thumb, Color(11, 12, 14, i == st.hero_idx ? 0 : 100), 6);
            }
            ui.stroke_rect(thumb, i == st.hero_idx ? Color::hex(0xE2B659) : Color(242, 244, 247, 90), 6, 1);
            const float clock = st.hero_pause_t >= 0 ? st.hero_pause_t : ui.time();
            if (i == st.hero_idx) ui.fill_rect(Rect(thumb.x, thumb.bottom() - 2, thumb.w * std::max(.04f, unit((clock - st.hero_auto_t) / 9)), 2), Color::hex(0xE2B659), 1);
            if (tap(thumb.outset(narrow ? 8.f : 0.f))) change(i);
            xthumb += width_thumb + (narrow ? 6 : 8);
        }
    }
    template<class Draw> void rail(float y, int slot, int count, float width, float height, Draw draw) {
        const float step = width + grid.gap, maximum = std::max(0.f, count * step - grid.gap - cw);
        const Rect clip(pad, y - 8, cw, height + 16);
        const auto& in = ui.input();
        if (ui.hovered(clip) && in.pressed[0]) {
            st.rail_drag = slot;
            st.rail_drag_from = st.rail_target[slot];
        }
        if (st.rail_drag == slot && in.down[0] && std::fabs(in.mouse.x - st.tap_px) > 8) {
            st.rail_target[slot] = st.rail_drag_from - (in.mouse.x - st.tap_px);
            st.tap_blocked = true;
        }
        st.rail_target[slot] = std::clamp(st.rail_target[slot], 0.f, maximum);
        st.rail_anim[slot] = tween(part(id("rail.scroll"), slot), st.rail_target[slot], .3f);
        const bool arrows = maximum > 0 && (narrow || ui.hovered(clip));
        const Rect buttons[] = {Rect(clip.x + 4, clip.cy() - 20, 34, 40), Rect(clip.right() - 38, clip.cy() - 20, 34, 40)};
        for (int i = 0; i < 2; ++i)
            blocked[i] = arrows && (i ? st.rail_target[slot] < maximum - 1 : st.rail_target[slot] > 1) ? buttons[i] : Rect{};
        ui.push_clip(clip);
        const int first = std::max(0, int(st.rail_anim[slot] / step));
        const int last = std::min(count, first + int(cw / step) + 2);
        for (int i = first; i < last; ++i) draw(i, Rect(pad + i * step - st.rail_anim[slot], y, width, height));
        ui.pop_clip();
        for (auto& b : blocked) b = {};
        if (!arrows) return;
        for (int i = 0; i < 2; ++i) {
            if (i ? st.rail_target[slot] >= maximum - 1 : st.rail_target[slot] <= 1) continue;
            if (button("", buttons[i], part(id("rail.arrow"), slot * 2 + i),
                i ? SystemIcon::Next : SystemIcon::Prev)) st.rail_target[slot] = std::clamp(st.rail_target[slot] + (i ? 1 : -1) * std::max(step, cw - step), 0.f, maximum);
        }
    }
    bool shelf_title(const std::string& title, float y, const std::string& more, const std::string& tag = "") {
        ui.fill_rect(Rect(pad, y + 5, 2.5f, 14), th.yellow, 1);
        text(title, Rect(pad + 12, y, cw - 84, 24), 16.5f, th.label, 600);
        const float x = pad + 22 + ui.text_width(title, 16.5f, 600);
        if (x + ui.text_width(tag, 11, 600) < pad + cw - 84) text(tag, Rect(x, y + 2, 110, 20), 11, th.yellow, 600);
        return button(more, Rect(pad + cw - 70, y - 2, 70, 28), id(title + ".more"));
    }
    void home() {
        const float hero_h = narrow ? 372 : 500, resume_h = app.hist.empty() ? 0 : narrow ? 166 : 190;
        const float shelf_h = 36 + grid.height + 28, nav_h = narrow ? 72 : 0;
        float y = nav_h - scroll(nav_h + hero_h - 16 + resume_h + 5 * shelf_h + 32);
        if (narrow && y > -80) {
            if (int hit = segments(kNav, 0, Rect(pad, y - nav_h + 8, cw, 26), id("home.mobile"), 4); hit >= 0) navigate(hit);
        }
        hero(Rect(0, y, area.w, hero_h));
        y += hero_h - 16;
        if (resume_h > 0 && visible(Rect(pad, y, cw, resume_h))) {
            if (shelf_title("继续观看", y, "历史 ›", "UP NEXT")) {
                st.lib_tab = 1;
                app.go(Page::Library);
            }
            int remove = -1;
            rail(y + 36, 0, std::min(12, int(app.hist.size())), narrow ? 204 : 244, narrow ? 115 : 137, [&](int i, Rect r) {
                const auto& h = app.hist[i];
                const auto v = library_item(h);
                const float lift = tween(id(h.src + h.id, id("resume")), ui.hovered(r) ? 1.f : 0.f);
                r.y -= lift * 3;
                poster(v, r, {}, false);
                ui.fill_rect_grad(r, Color(11, 12, 14, 0), Color(11, 12, 14, 240), 10);
                ui.stroke_rect(r, th.separator, 10, 1);
                text(h.name, Rect(r.x + 42, r.bottom() - 44, r.w - 52, 22), 13, Color::white(), 600);
                text(h.ep.empty() ? "继续观看" : h.ep, Rect(r.x + 42, r.bottom() - 23, r.w - 52, 18), 11.5f, Color::hex(0xE2B659));
                if (lift > .1f && button("", Rect(r.right() - 30, r.y + 5, 24, 24), part(id("resume.remove"), i), SystemIcon::Close, false, true)) remove = i;
                if (button("", Rect(r.x + 9, r.bottom() - 40, 28, 28), part(id("resume.play"), i), SystemIcon::Play, true, true) || tap(r)) resume(h, r);
            });
            if (remove >= 0) app.remove_hist(remove);
        }
        y += resume_h;
        for (int s = 0; s < App::kShelfCount; ++s, y += shelf_h) {
            if (!visible(Rect(pad, y, cw, shelf_h))) continue;
            if (shelf_title(kShelves[s], y, "全部 ›", s == 0 ? "TOP 10" : s == 1 ? "CINEMA" : s == 2 ? "ANIME" : "")) navigate(s + 1, s == 2);
            const auto& list = app.shelves[s];
            if (list.empty()) {
                ui.push_clip(Rect(pad, y + 34, cw, grid.height + 2));
                empty(y + 36, app.shelf_busy[s], app.shelf_note[s], [&] { app.load_shelf(s, true); });
                ui.pop_clip();
            } else rail(y + 36, s + 1, std::min(s == 0 ? 10 : 18, int(list.size())), grid.width, grid.height,
                [&](int i, Rect r) { card(list[i], r, id(list[i].name, part(id("shelf"), s)), s == 0 ? i + 1 : 0); });
        }
    }
    void channel() {
        const bool charts = app.page == Page::Charts, anime = app.channel == 3 || app.page == Page::Anime;
        const int tab = std::clamp(app.chart_tab, 0, kChartTabs - 1), day = std::clamp(app.anime_day, 0, 6);
        const int shelf = anime ? 2 : std::clamp(app.channel - 1, 0, 4);
        const bool calendar = anime && st.anime_mode == 0;
        const auto& list = charts ? app.charts[tab] : calendar ? app.anime_days[day] : app.shelves[shelf];
        const bool busy = charts ? app.chart_busy[tab] : calendar ? app.anime_busy : app.shelf_busy[shelf];
        const std::string note = charts ? app.chart_note[tab] : calendar ? app.anime_note : app.shelf_note[shelf];
        auto reload = [&](bool force) {
            if (charts) app.load_chart(tab, force);
            else if (calendar) app.load_anime_calendar(force);
            else app.load_shelf(shelf, force);
        };
        if (charts && list.empty() && !busy && app.chart_time[tab] == 0) reload(false);
        const bool banner = calendar && !narrow && !list.empty();
        const float head = (charts || anime ? (narrow ? 86.f : 48.f) : 50.f) + (calendar ? (area.w < 440 ? 104 : 68) : 0) + (banner ? 190 : 0);
        const float extent = top + head + grid.extent(int(list.size())) + 48;
        float y = top - scroll(extent);
        if (charts) {
            std::vector<std::string> tabs;
            for (int i = 0; i < kChartTabs; ++i) tabs.push_back(chart_title(i));
            y = header("榜单", y, tabs, &app.chart_tab);
            if (tab != app.chart_tab) app.load_chart(app.chart_tab, false);
        } else if (anime) {
            const int mode = st.anime_mode;
            y = header("动漫", y, kAnimeModes, &st.anime_mode);
            if (mode != st.anime_mode) {
                st.reset_scroll = true;
                if (!st.anime_mode) app.load_anime_calendar(false);
            }
        } else y = header(kShelves[shelf], y);
        if (calendar) {
            if (int hit = segments(kWeek, day, Rect(pad, y, cw, 30), id("week"), area.w < 440 ? 4 : 7); hit >= 0) app.anime_day = hit;
            y += area.w < 440 ? 76 : 40;
            if (banner) {
                if (visible(Rect(pad, y, cw, 168))) feature(list[0], Rect(pad, y, cw, 168));
                y += 190;
            }
            const std::time_t now = std::time(nullptr);
            std::tm local{};
#ifdef _WIN32
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            text(kWeek[day] + ((local.tm_wday + 6) % 7 == day ? "放送 · 今日 · " : "放送 · ") + std::to_string(list.size()) + " 部",
                Rect(pad, y, cw, 24), 15, th.label2, 500);
            y += 28;
        }
        if (list.empty()) empty(y, busy, note.empty() && calendar ? "今日暂无新番更新" : note, [&] { reload(true); });
        else cards(y, int(list.size()), [&](int i) -> const Vod& { return list[i]; }, id("channel"));
        if (!busy && st.last_offset + area.h >= extent - 220) {
            if (charts && app.chart_more[tab]) app.load_chart_more(tab);
            else if (!charts && !calendar && app.shelf_more[shelf]) app.load_shelf_more(shelf);
        }
    }
    void search() {
        if (ui.input().key_pressed[aino::KEY_ENTER] && !app.keyword.empty()) {
            st.search_due = -1;
            app.search(app.keyword);
        }
        std::vector<const Vod*> list;
        list.reserve(app.results.size());
        for (const auto& v : app.results) {
            const std::string type = v.type_name + v.remarks;
            const char* terms[] = {"", "剧", "影", "漫", "综艺"};
            if (!st.search_filter || type.find(terms[st.search_filter]) != std::string::npos ||
                (st.search_filter == 1 && v.ep_count() > 1) || (st.search_filter == 2 && type.find("片") != std::string::npos) ||
                (st.search_filter == 3 && type.find("番") != std::string::npos)) list.push_back(&v);
        }
        const float right = area.w - 12 - (window_is_frameless() ? 122 : 0) - 4 * 40;
        const Rect dock((area.w - 420) / 2, area.w < 1100 ? 66 : 13, 420, 38);
        const bool top_search = (right - dock.right() - 30) >= 220 && area.w >= 1100;
        const bool best = !narrow && !list.empty(), input = !top_search;
        float y = top - scroll(top + (input ? 50 : 0) + 120 + (best ? 236 : 0) + grid.extent(int(list.size())) + 40);
        if (input) {
            search_input(Rect(pad, y, cw, 38));
            y += 50;
        }
        y = header(app.keyword.empty() ? "搜索" : app.keyword, y, kFilters, &st.search_filter, 1);
        const std::string progress = app.search_busy ? "正在搜索 · " + std::to_string(app.search_done) + " / " + std::to_string(app.search_total) + " 个源" : app.search_note;
        text(progress, Rect(pad, y - 4, cw, 20), 11.5f, app.search_busy ? th.yellow : th.label3);
        y += 28;
        if (app.keyword.empty()) {
            text("热门搜索", Rect(pad, y, cw, 24), 16, th.label, 600);
            float x = pad;
            y += 34;
            for (int i = 0; i < std::min(10, int(app.shelves[0].size())); ++i) {
                const auto& name = app.shelves[0][i].name;
                const float width = std::min(cw, ui.text_width(name, 12.5f, 500) + 28);
                if (x + width > pad + cw) {
                    x = pad;
                    y += 38;
                }
                if (button(name, Rect(x, y, width, 30), part(id("hot.search"), i))) app.search(name);
                x += width + 10;
            }
        } else if (list.empty()) empty(y, app.search_busy, "未找到相关内容", [&] { app.search(app.keyword); });
        else {
            if (best) {
                if (visible(Rect(pad, y, cw, 212))) feature(*list[0], Rect(pad, y, cw, 212), true);
                y += 236;
            }
            cards(y, int(list.size()) - int(best), [&](int i) -> const Vod& { return *list[i + int(best)]; }, id("results"));
        }
    }
    void library() {
        const float height = st.lib_tab ? float(app.hist.size()) * 76 : grid.extent(int(app.favs.size()));
        float y = top - scroll(top + 180 + std::max(240.f, height));
        if (button("设置", Rect(pad + cw - 74, y, 74, 34), id("library.settings"), SystemIcon::Settings)) app.go(Page::Settings);
        y = header("我的", y, kLibraryTabs, &st.lib_tab, 84);
        const Rect cloud_card(pad, y, cw, 60);
        panel(cloud_card, th.card_bg);
        ui.system_icon(SystemIcon::Folder, Rect(pad + 14, y + 19, 22, 22), th.yellow);
        text("网盘资源", Rect(pad + 48, y + 6, cw - 118, 24), 14, th.label, 600);
        const std::string cloud_hint = app.cloud_accounts.empty() ? "添加 WebDAV 或各大网盘，直接点播原画" :
            "已连接 " + std::to_string(app.cloud_accounts.size()) + " 个网盘 · WebDAV / 阿里 / 夸克 / 115 等";
        text(cloud_hint, Rect(pad + 48, y + 32, cw - 118, 20), 11.5f, th.label3);
        text("进入 ›", Rect(pad + cw - 62, y + 16, 52, 28), 12.5f, th.yellow, 500, true);
        if (tap(cloud_card)) app.go(Page::Cloud);
        y += 76;
        if (!st.lib_tab) {
            if (app.favs.empty()) empty(y, false, "暂无收藏");
            cards(y, int(app.favs.size()), [&](int i) {
                Vod v = library_item(app.favs[i]); v.year = app.favs[i].year; v.remarks = app.favs[i].remarks; return v;
            }, id("favourites"));
            return;
        }
        if (app.hist.empty()) empty(y, false, "暂无历史");
        const int first = std::max(0, int((-y - 10) / 76)), last = std::min(int(app.hist.size()), int((area.bottom() - y) / 76) + 1);
        for (int i = first; i < last; ++i) {
            const auto& h = app.hist[i];
            const Rect r(pad, y + i * 76, cw, 66), p(r.x + 10, r.y + 8, 34, 50);
            panel(r, th.card_bg);
            poster(library_item(h), p);
            text(h.name, Rect(r.x + 56, r.y + 10, cw - 146, 22), 14, th.label, 500);
            text(h.ep.empty() ? "继续观看" : h.ep, Rect(r.x + 56, r.y + 34, cw - 146, 20), 12, th.label3);
            if (button("", Rect(r.right() - 80, r.y + 18, 32, 30), part(id("history.play"), i), SystemIcon::Play)) resume(h, p);
            if (button("", Rect(r.right() - 40, r.y + 18, 30, 30), part(id("history.delete"), i), SystemIcon::Trash)) {
                app.remove_hist(i);
                break;
            }
        }
    }
    void cloud_model() {
        const std::string key = std::to_string(app.cloud_idx) + "|" + st.cloud_filter + (st.cloud_sort_size ? "|size" : "|name");
        if (st.cloud_rows_revision == app.cloud_revision && st.cloud_rows_key == key) return;
        st.cloud_rows_revision = app.cloud_revision; st.cloud_rows_key = key;
        st.cloud_rows.clear(); st.cloud_subtitles.clear();
        const auto filter = lower_ascii(trim(st.cloud_filter));
        for (size_t i = 0; i < app.cloud_entries.size(); ++i) {
            const auto& e = app.cloud_entries[i];
            if ((e.is_dir || e.is_video) && (filter.empty() || lower_ascii(e.name).find(filter) != std::string::npos)) st.cloud_rows.push_back(i);
        }
        std::stable_sort(st.cloud_rows.begin(), st.cloud_rows.end(), [&](size_t ai, size_t bi) {
            const auto& a = app.cloud_entries[ai]; const auto& b = app.cloud_entries[bi];
            if (a.is_dir != b.is_dir) return a.is_dir;
            if (st.cloud_sort_size && !a.is_dir && a.size != b.size) return a.size > b.size;
            return lower_ascii(a.name) < lower_ascii(b.name);
        });
    }
    bool cloud_accounts(float y) {
        const int count = int(app.cloud_accounts.size()); if (!count) return false;
        if (st.cloud_chip_selected != app.cloud_idx) { st.cloud_chip_selected = app.cloud_idx; st.cloud_chip_first = app.cloud_idx; }
        st.cloud_chip_first = std::clamp(st.cloud_chip_first, 0, count - 1);
        if (st.cloud_chip_first && button("", Rect(pad, y, 26, 32), id("cloud.accounts.prev"), SystemIcon::Prev)) --st.cloud_chip_first;
        float x = pad + (st.cloud_chip_first ? 30 : 0); int next = st.cloud_chip_first;
        for (int i = st.cloud_chip_first; i < count; ++i) {
            const auto& acc = app.cloud_accounts[i]; const auto label = acc.name.empty() ? drive_meta(acc.kind).name : acc.name;
            const float width = std::min(cw - 60, std::clamp(ui.text_width(label, 12, 500) + 46, 94.f, 172.f));
            if (x + width > pad + cw - 28) break;
            const Rect chip(x, y, width, 32); const bool active = i == app.cloud_idx;
            panel(chip, active ? th.yellow.with_alpha(32) : th.card_bg, 16);
            text(label, Rect(x + 12, y, width - 42, 32), 12, active ? th.yellow : th.label2, 500);
            if ((active || ui.hovered(chip)) && button("", Rect(chip.right() - 27, y + 4, 24, 24), id(acc.id + ".remove"), SystemIcon::Close)) {
                app.cloud_remove_account(i); st.cloud_chip_selected = -1; return true;
            }
            if (tap(chip)) { app.cloud_select(i); st.cloud_filter.clear(); return true; }
            x += width + 8; next = i + 1;
        }
        if (next < count && button("", Rect(pad + cw - 26, y, 26, 32), id("cloud.accounts.next"), SystemIcon::Next)) st.cloud_chip_first = next;
        return false;
    }
    struct CloudField { const char* label; std::string* value; bool secret; Rect box; };
    struct CloudForm {
        float width = 0, height = 0;
        int type_cols = 5;
        bool qr = false, webdav = false;
        Rect types, help, code, note, actions, manual, status;
        std::string hint;
        std::vector<Rect> hits;
        std::vector<CloudField> fields;
    };
    Style cloud_prose() { return Style().font(11.5f).wrap_text().top().line_spacing(4); }
    CloudForm cloud_form_layout(float width) {
        CloudForm f; f.width = width;
        f.webdav = st.cloud_draft.kind == DriveKind::WebDav;
        f.qr = cloud_qr_supported(st.cloud_draft.kind) && !st.cloud_manual;
        const auto& meta = drive_meta(st.cloud_draft.kind);
        const float inner = width - 32, half = (inner - 12) / 2;
        float y = 96;
        if (f.webdav && !app.cloud_local_hits.empty()) {
            float x = 16;
            for (const auto& hit : app.cloud_local_hits) {
                const auto label = hit.name + (hit.needs_auth ? " · 填写密码" : " · 点此连接");
                const float w = std::min(inner, ui.text_width(label, 12.5f, 500) + 28);
                if (x > 16 && x + w > width - 16) { x = 16; y += 38; }
                f.hits.push_back(Rect(x, y, w, 30)); x += w + 8;
            }
            y += 42;
        }
        f.type_cols = inner < 430 ? 2 : 5;
        f.types = Rect(16, y, inner, 28);
        y += float((kDriveKindCount + f.type_cols - 1) / f.type_cols) * 34 + 10;
        auto prose = [&](Rect& box, const std::string& value, float x, float w) {
            box = Rect(x, y, w, ui.text_height(value, w, cloud_prose()));
            y += box.h + 14;
        };
        auto field = [&](const char* label, std::string& value, bool secret, float x, float w) {
            f.fields.push_back({label, &value, secret, Rect(x, y, w, 56)});
        };
        if (f.qr) {
            if (app.cloud_qr_active) {
                const bool side = inner >= 440;
                f.code = Rect(side ? 16 : 16 + (inner - 164) / 2, y, 164, 164);
                const float start = y;
                if (!side) y += 178;
                prose(f.note, app.cloud_qr_note, side ? 200 : 16, side ? inner - 184 : inner);
                f.actions = Rect(side ? 200 : 16, y, side ? inner - 184 : inner, 34);
                y = std::max(start + 164, y + 34) + 16;
            } else {
                f.hint = "用手机 App 扫码授权，登录后自动打开网盘。";
                prose(f.help, f.hint, 16, inner);
                f.actions = Rect(16, y, inner, 36); y += 44;
                f.manual = Rect(16, y, std::min(inner, 184.f), 28); y += 44;
            }
        } else {
            if (f.webdav) {
                field("WebDAV 地址", st.cloud_draft.url, false, 16, inner); y += 64;
                f.hint = "http://账号:密码@IP:5244/dav 或直接填 IP:5244";
                prose(f.help, f.hint, 16, inner);
                field("用户名（可选）", st.cloud_draft.user, false, 16, half);
                field("密码（可选）", st.cloud_draft.secret, true, 28 + half, half); y += 70;
            } else {
                f.hint = std::string("支持直接粘贴浏览器 Copy as cURL 或 Token/Cookie\n") + meta.hint;
                prose(f.help, f.hint, 16, inner);
                field(meta.secret_label, st.cloud_draft.secret, true, 16, inner); y += 70;
                const bool both = *meta.user_label && *meta.extra_label;
                if (*meta.user_label) field(meta.user_label, st.cloud_draft.user, false, 16, both ? half : inner);
                if (*meta.extra_label) field(meta.extra_label, st.cloud_draft.extra, true, both ? 28 + half : 16, both ? half : inner);
                if (*meta.user_label || *meta.extra_label) y += 70;
            }
            f.actions = Rect(16, y, inner, 36); y += 36;
            if (!app.cloud_test_note.empty()) { y += 12; prose(f.status, app.cloud_test_note, 16, inner); }
            else y += 16;
        }
        f.height = y;
        return f;
    }
    void cloud_paste() {
        auto parsed = cloud_parse_quick_input(get_clipboard(), st.cloud_draft.kind);
        if (!parsed.ok) { app.toast_now("剪贴板未检测到网盘链接、cURL 或凭据"); return; }
        app.cloud_qr_cancel(); app.cloud_reset_test(); ui.set_focus(nullptr);
        st.cloud_draft = std::move(parsed.account); st.cloud_manual = true; st.cloud_password_hint = false;
        app.toast_now(parsed.summary);
        if (parsed.ready_to_connect) app.cloud_quick_connect(st.cloud_draft);
    }
    bool cloud_form(float y, const CloudForm& f) {
        auto box = [&](Rect r) { return r.offset(pad, y); };
        auto prose = [&](const std::string& value, Rect r, Color ink) {
            if (!r.empty() && visible(box(r))) ui.draw_text(value, box(r), ink, cloud_prose());
        };
        auto pill = [&](const std::string& label, Rect r, const char* key, bool accent = false) {
            return button(label, box(r), id(key), SystemIcon::Count, false, false, false, accent);
        };
        panel(Rect(pad, y, f.width, f.height), th.card_bg);
        const bool cancel = !app.cloud_accounts.empty();
        text(cancel ? "添加网盘" : "连接你的网盘或 NAS", box(Rect(16, 14, f.width - (cancel ? 110 : 32), 24)), 15, th.label, 600);
        if (cancel && pill("取消", Rect(f.width - 72, 12, 56, 28), "cloud.cancel")) {
            st.cloud_add_open = false; st.cloud_draft = {}; st.cloud_manual = st.cloud_password_hint = false;
            app.cloud_qr_cancel(); app.cloud_reset_test(); ui.set_focus(nullptr); return true;
        }
        const float quick_w = std::min(144.f, (f.width - 40) / 2);
        if (pill("一键粘贴登录", Rect(16, 50, quick_w, 34), "cloud.paste", true)) { cloud_paste(); return true; }
        if (f.webdav) {
            if (pill(app.cloud_scanning ? "扫描中…" : "扫描本机", Rect(24 + quick_w, 50, quick_w, 34), "cloud.scan")) app.cloud_scan_local();
        } else if (!f.qr) {
            if (pill("打开官网登录", Rect(24 + quick_w, 50, quick_w, 34), "cloud.portal")) open_external(cloud_login_portal_url(st.cloud_draft.kind));
        }
        for (size_t i = 0; i < f.hits.size(); ++i) {
            const auto& hit = app.cloud_local_hits[i];
            if (button(hit.name + (hit.needs_auth ? " · 填写密码" : " · 点此连接"), box(f.hits[i]), part(id("cloud.local"), int(i)), SystemIcon::Count, false, false, true)) {
                app.cloud_qr_cancel(); app.cloud_reset_test(); st.cloud_draft = {};
                st.cloud_draft.url = hit.url; st.cloud_draft.name = hit.name; st.cloud_password_hint = hit.needs_auth;
                if (!hit.needs_auth) app.cloud_quick_connect(st.cloud_draft);
                return true;
            }
        }
        std::vector<std::string> types;
        for (int i = 0; i < kDriveKindCount; ++i) types.push_back(drive_meta(DriveKind(i)).name);
        if (int kind = segments(types, int(st.cloud_draft.kind), box(f.types), id("cloud.kind"), f.type_cols);
            kind >= 0 && kind != int(st.cloud_draft.kind)) {
            app.cloud_qr_cancel(); app.cloud_reset_test(); ui.set_focus(nullptr);
            st.cloud_draft = {}; st.cloud_draft.kind = DriveKind(kind); st.cloud_manual = st.cloud_password_hint = false; return true;
        }
        prose(f.hint, f.help, th.label3);
        if (f.qr) {
            if (app.cloud_qr_active) {
                const float scale = ui.dpi_scale();
                Rect r = box(f.code);
                r.x = std::round(r.x * scale) / scale; r.y = std::round(r.y * scale) / scale;
                r.w = r.h = std::floor(164 * scale) / scale;
                ui.fill_rect(r, Color::white(), 12);
                const auto& qr = app.cloud_qr_matrix;
                if (qr.ok()) {
                    // Keep the four-module quiet zone inside the card's rounded corners.
                    const int module = std::max(1, int(std::floor((r.w - 16) * scale / (qr.size + 8))));
                    const float ox = std::round(r.cx() * scale - qr.size * module / 2.f);
                    const float oy = std::round(r.cy() * scale - qr.size * module / 2.f);
                    for (int row = 0; row < qr.size; ++row) for (int col = 0; col < qr.size; ++col)
                        if (qr.at(col, row)) ui.fill_rect(Rect((ox + col * module) / scale, (oy + row * module) / scale,
                            module / scale, module / scale), Color::black(), 0);
                } else text(app.cloud_qr_loading ? "正在生成二维码…" : "请刷新二维码", r.inset(12), 12, Color::hex(0x555555), 400, true);
                prose(app.cloud_qr_note, f.note, th.label2);
                const float w = std::min(144.f, (f.actions.w - 8) / 2);
                if (pill(app.cloud_qr_loading ? "生成中…" : "刷新二维码", Rect(f.actions.x, f.actions.y, w, 34), "cloud.qr.refresh", true) && !app.cloud_qr_loading) {
                    app.cloud_qr_begin(st.cloud_draft.kind); return true;
                }
                if (pill("改用手动粘贴", Rect(f.actions.x + w + 8, f.actions.y, w, 34), "cloud.manual")) {
                    app.cloud_qr_cancel(); st.cloud_manual = true; return true;
                }
            } else {
                if (pill("一键扫码登录", Rect(f.actions.x, f.actions.y, std::min(160.f, f.actions.w), 36), "cloud.qr.begin", true)) {
                    app.cloud_qr_begin(st.cloud_draft.kind); return true;
                }
                text("改用手动粘贴 Cookie", box(f.manual), 11.5f, th.label3);
                if (tap(box(f.manual))) { app.cloud_qr_cancel(); st.cloud_manual = true; return true; }
            }
            return false;
        }
        for (const auto& field : f.fields) {
            const Rect r = box(field.box); if (!visible(r)) continue;
            text(field.label, Rect(r.x, r.y, r.w, 18), 11.5f, th.label2);
            const Rect input(r.x, r.y + 22, r.w, 34);
            const char* hint = field.value == &st.cloud_draft.url ? "IP:5244 或 https://…/dav" : field.label;
            if (ui.input(field.value, input, Style().font(12.5f).secret(field.secret).hint(hint))) {
                app.cloud_reset_test(); if (field.value == &st.cloud_draft.secret) st.cloud_password_hint = false;
            }
            if (st.cloud_password_hint && field.value == &st.cloud_draft.secret) ui.stroke_rect(input, th.yellow, 6, 1.5f);
        }
        const float w = std::min(160.f, (f.actions.w - 8) / 2);
        if (pill(app.cloud_testing ? "连接中…" : "一键连接", Rect(f.actions.x, f.actions.y, w, 36), "cloud.connect", true) && !app.cloud_testing) {
            ui.set_focus(nullptr); app.cloud_quick_connect(st.cloud_draft); return true;
        }
        if (!app.cloud_testing && !app.cloud_test_ok && !app.cloud_test_note.empty() &&
            pill("强制保存", Rect(f.actions.x + w + 8, f.actions.y, w, 36), "cloud.force")) {
            app.cloud_save_account(st.cloud_draft); return true;
        }
        prose(app.cloud_test_note, f.status, app.cloud_testing ? th.label3 : app.cloud_test_ok ? th.green : th.red);
        return false;
    }
    void cloud() {
        cloud_model();
        if (!st.cloud_scan_started && app.cloud_accounts.empty()) { st.cloud_scan_started = true; app.cloud_scan_local(); }
        const bool accounts = !app.cloud_accounts.empty(), form = st.cloud_add_open || !accounts;
        const auto layout = cloud_form_layout(std::min(cw, 720.f)); const float form_h = layout.height;
        const float head = top + 50 + (accounts ? 46 : 0) + (form ? form_h + 20 : 0);
        float y = top - scroll(head + (accounts ? 112 + std::max(140.f, float(st.cloud_rows.size()) * 72) : 0) + 32);
        header("网盘", y, {}, nullptr, 194);
        if (button("+ 添加网盘", Rect(pad + cw - 184, y, 114, 34), id("cloud.add"), SystemIcon::Count, true)) {
            st.cloud_add_open = !st.cloud_add_open; app.cloud_reset_test(); app.cloud_qr_cancel(); ui.set_focus(nullptr); return;
        }
        if (button("刷新", Rect(pad + cw - 62, y, 62, 34), id("cloud.refresh")) && accounts) app.cloud_refresh();
        y += 50;
        if (accounts) { if (cloud_accounts(y)) return; y += 46; }
        if (form) { if (cloud_form(y, layout)) return; y += form_h + 20; }
        if (!accounts) return;
        float x = pad; const int count = int(app.cloud_crumbs.size());
        const int tail = std::max(1, count - (narrow ? 1 : std::max(1, int((cw - 156) / 174))));
        for (int i = 0; i < count; ++i) {
            const bool hidden = i > 0 && i < tail;
            if (hidden && i != tail - 1) continue;
            const auto& crumb = app.cloud_crumbs[i]; const std::string label = hidden ? "…" : crumb.name;
            const float width = std::min({narrow ? 140.f : 156.f, ui.text_width(label, 12, 500) + 20, pad + cw - x});
            if (button(label, Rect(x, y, width, 30), part(id("cloud.crumb"), i), SystemIcon::Count, false, false, i == count - 1)) {
                app.cloud_open_folder(crumb.id, crumb.name, i); return;
            }
            x += width;
            if (i + 1 < count) { text("›", Rect(x, y, 18, 30), 13, th.label3, 400, true); x += 18; }
        }
        y += 42;
        ui.input(&st.cloud_filter, Rect(pad, y, cw - 84, 34), Style().font(12.5f).hint("筛选当前目录…"));
        if (button(st.cloud_sort_size ? "大小 ↓" : "名称 ↑", Rect(pad + cw - 76, y, 76, 34), id("cloud.sort"))) st.cloud_sort_size = !st.cloud_sort_size;
        y += 42;
        text(app.cloud_note.empty() ? std::to_string(st.cloud_rows.size()) + " 项" : app.cloud_note, Rect(pad, y, cw, 22), 11.5f,
            app.cloud_busy ? th.yellow : app.cloud_note.empty() ? th.label3 : th.red); y += 28;
        if (st.cloud_rows.empty()) {
            text(app.cloud_busy ? "正在读取目录…" : !app.cloud_note.empty() ? "请检查连接后刷新" : st.cloud_filter.empty() ? "此文件夹暂无影片" : "没有匹配的文件",
                Rect(pad, y + 16, cw, 36), 13, th.label3); return;
        }
        const int first = std::max(0, int(std::floor(-y / 72))), last = std::min(int(st.cloud_rows.size()), int(std::ceil((area.bottom() - y) / 72)));
        for (int i = first; i < last; ++i) {
            const size_t index = st.cloud_rows[i]; const auto& e = app.cloud_entries[index];
            const Rect b(pad, y + i * 72, cw, 64); if (!visible(b)) continue;
            panel(b, ui.hovered(b) ? th.control_bg : th.card_bg, 10);
            ui.system_icon(e.is_dir ? SystemIcon::Folder : SystemIcon::Play, Rect(b.x + 14, b.cy() - 9, 18, 18), th.yellow);
            text(e.name, Rect(b.x + 44, b.y + (e.is_dir ? 18 : 7), b.w - 72, 26), 13.5f, th.label, 500);
            if (e.is_dir) text("›", Rect(b.right() - 28, b.y, 20, b.h), 18, th.label3, 400, true);
            else {
                auto sub = st.cloud_subtitles.find(index);
                if (sub == st.cloud_subtitles.end()) sub = st.cloud_subtitles.emplace(index, cloud_find_subtitle(e, app.cloud_entries) != nullptr).first;
                float bx = b.x + 44;
                for (const auto& label : {e.quality, sub->second ? std::string("字幕") : std::string()}) if (!label.empty()) {
                    const float width = std::min(narrow ? 98.f : 160.f, ui.text_width(label, 10.5f, 500) + 14);
                    if (bx + width > b.right() - 86) break;
                    ui.fill_rect(Rect(bx, b.y + 36, width, 20), th.yellow.with_alpha(24), 10);
                    text(label, Rect(bx + 6, b.y + 36, width - 12, 20), 10.5f, th.yellow, 500, true); bx += width + 6;
                }
                text(format_file_size(e.size), Rect(b.right() - 82, b.y + 34, 68, 24), 11.5f, th.label3, 400, true);
            }
            if (tap(b)) { if (e.is_dir) app.cloud_open_folder(e.id, e.name); else app.cloud_play(e); return; }
        }
    }
    std::string quality_metrics(const StreamQuality& q) {
        char bitrate[48],speed[48];
        if(q.bitrate_bps)std::snprintf(bitrate,sizeof bitrate,"%s%.2f Mbps",q.bitrate_estimated?"约 ":"",double(q.bitrate_bps)/1000000.0);
        else std::snprintf(bitrate,sizeof bitrate,"码率未知");
        if(q.speed_bps)std::snprintf(speed,sizeof speed,"%.2f MB/s",double(q.speed_bps)/8.0/1048576.0);
        else std::snprintf(speed,sizeof speed,"速度未知");
        return (q.width && q.height ? std::to_string(q.width)+"×"+std::to_string(q.height) : "分辨率未知")+" · "+bitrate+" · "+speed;
    }
    bool source_choices(float y,float height) {
        const Rect box(pad,y,cw,height);
        panel(box,th.card_bg);
        text("播放源",Rect(pad+14,y+10,90,28),16,th.label,600);
        if(button("自动优选",Rect(pad+104,y+10,88,28),id("quality.auto"),SystemIcon::Count,false,false,!app.quality_manual))
            {app.select_quality_source(-1);return true;}
        if(button("重新测速",Rect(pad+cw-104,y+10,90,28),id("quality.retry"))){app.refresh_quality();return true;}
        const int count=int(app.source_options.size());
        st.source_list_first=std::clamp(st.source_list_first,0,std::max(0,count-1));
        float top=y+48;
        const int end=std::min(count,st.source_list_first+6);
        for(int i=st.source_list_first;i<end;++i,top+=78){
            const auto& option=app.source_options[size_t(i)];
            const Rect row(pad+12,top,cw-24,70);
            if(!visible(row))continue;
            const bool selected=app.selected_option==i;
            panel(row,selected?th.yellow.with_alpha(22):th.control_bg,8);
            const std::string route=option.vod.routes[size_t(option.route)].name;
            text((selected?"✓ ":"")+option.label+" · "+route,Rect(row.x+10,row.y+4,row.w-20,22),12.5f,selected?th.yellow:th.label,500);
            text(quality_metrics(option.quality),Rect(row.x+10,row.y+26,row.w-20,20),11.5f,th.label2);
            const std::string note=option.quality.playable ? "采样 "+option.episode+" · 探测 "+std::to_string(option.quality.latency_ms)+" ms" : "测速未通过 · 可点选后手动尝试";
            text(note,Rect(row.x+10,row.y+47,row.w-20,18),10.5f,option.quality.playable?th.label3:th.orange);
            if(tap(row)){app.select_quality_source(i);st.reset_scroll=true;return true;}
        }
        if(!count){text(app.quality_busy?"正在匹配影片并探测线路…":"暂无候选源，点击重新测速",Rect(pad+14,top,cw-28,36),12,th.label3);top+=78;}
        if(count>6){
            if(button("上一页",Rect(pad+14,top+2,76,28),id("quality.prev")))st.source_list_first=std::max(0,st.source_list_first-6);
            text(std::to_string(st.source_list_first+1)+"–"+std::to_string(end)+" / "+std::to_string(count),Rect(pad+96,top,cw-192,30),12,th.label3,400,true);
            if(button("下一页",Rect(pad+cw-90,top+2,76,28),id("quality.next")))st.source_list_first=std::min(std::max(0,count-6),st.source_list_first+6);
        }
        return false;
    }
    void detail() {
        const auto& v = app.cur;
        const std::string key = v.src + "|" + v.id + "|" + v.name;
        if (key != st.detail_key) { st.detail_key = key; st.detail_expanded = false; st.ep_range = 0; }
        const int route = std::clamp(app.detail_route, 0, std::max(0, int(v.routes.size()) - 1));
        const Route* rt = v.routes.empty() ? nullptr : &v.routes[route];
        const int count = rt ? int(rt->eps.size()) : 0, chunks = (count + kEpChunk - 1) / kEpChunk;
        st.ep_range = std::clamp(st.ep_range, 0, std::max(0, chunks - 1));
        const int start = st.ep_range * kEpChunk, end = std::min(count, start + kEpChunk), cols = narrow ? 5 : 10;
        int watched = -1;
        for (const auto& h : app.hist) if (h.name == v.name) {
            for (int i = 0; i < count; ++i) if (rt->eps[i].name == h.ep) watched = i;
            break;
        }
        const float pw = narrow ? 92 : 194, ph = pw * 1.5f, iy = narrow ? 54 : top;
        const float ix = pad + pw + (narrow ? 12 : 34), iw = area.w - pad - ix;
        const float sx = narrow ? pad : ix, sw = narrow ? cw : std::min(660.f, iw);
        const Style prose = Style().font(13.5f).wrap_text().top().line_spacing(5);
        const float full = ui.text_height(v.content, sw, prose), line = ui.line_height(13.5f) + 5;
        const float synopsis_h = std::min(full, line * (st.detail_expanded ? 8 : 3));
        const bool quality_shown=app.quality_busy || !app.source_options.empty() || !app.quality_note.empty();
        const float quality_h=quality_shown?72.f:0.f;
        const float picker_h=st.source_picker_open ? 60.f+78.f*float(std::max(1,std::min(6,int(app.source_options.size()))))+(app.source_options.size()>6?38.f:0.f) : 0.f;
        const float actions = iy + (narrow ? ph + 14 : 126), synopsis = actions + 96 + quality_h;
        const float source_y=std::max(iy + ph + 34, synopsis + synopsis_h + (full > 3 * line ? 26 : 0) + 50);
        const float episodes=source_y+(picker_h>0?picker_h+22:0);
        const float offset = scroll(episodes + 158 + float((end - start + cols - 1) / cols) * 52 + 64);
        scene(v, Rect(0, -offset, area.w, narrow ? 300 : 460), false, offset * .35f);
        if (narrow && button("", Rect(12, 8 - offset, 34, 34), id("detail.back"), SystemIcon::Prev)) back();
        const Rect dest(pad, iy - offset, pw, ph);
        st.morph.last_detail_poster = dest;
        const float m = aino::easing::out_quint(unit((ui.time() - st.morph.start_t) / .42f));
        const bool flying = st.morph.active && !st.morph.reverse && m < 1;
        const Rect p = flying ? interpolate(st.morph.from_rect, dest, m) : dest;
        ui.drop_shadow(p, 10, 20, Color(0, 0, 0, th.is_dark() ? 140 : 50), 7);
        poster(v, p, {pw, ph});
        if (flying) repaint();
        else st.morph.active = false;
        const Rect title(ix, iy - offset + 6, iw, narrow ? 60.f : 50.f);
        if (narrow) {
            ui.push_clip(title);
            ui.draw_text(v.name, title, th.label, Style().font(22).weight(600).wrap_text().top());
            ui.pop_clip();
        } else text(v.name, title, 38, th.label, 600, false, true);
        text(metadata(v), Rect(ix, iy - offset + (narrow ? 70 : 64), iw, 24), 13, th.label2);
        text(count > 1 ? "全 " + std::to_string(count) + " 集" : v.remarks, Rect(ix, iy - offset + 96, iw, 22), 12, th.label3);
        const int play_ep = std::max(0, watched);
        const float by = actions - offset, play_w = std::min(170.f, cw - 94);
        const std::string play_label = app.play_busy ? "解析中…" : watched >= 0 ? "继续 " + rt->eps[watched].name : "播放";
        if (button(play_label, Rect(sx, by, play_w, 40), id("detail.play"), SystemIcon::Play, true)) {
            if (rt) app.play(route, play_ep);
            else open(v, p, true);
            return;
        }
        if (play_ep + 1 < count && button("下一集", Rect(sx + play_w + 10, by, 84, 40), id("detail.next"))) app.play(route, play_ep + 1);
        const bool fav = app.is_fav(v.src, v.id);
        if (button(fav ? "已收藏" : "收藏", Rect(sx, by + 48, 80, 34), id("detail.fav"), fav ? SystemIcon::Check : SystemIcon::Plus)) app.toggle_fav(v);
        if (!starts_with(v.src,"kz:") && button(app.detail_loading ? "搜索中" : "换源", Rect(sx + 88, by + 48, 74, 34), id("detail.source"))) {
            st.source_picker_open=!st.source_picker_open;st.source_list_first=0;
            if(st.source_picker_open && !app.quality_busy && app.source_options.empty())app.refresh_quality();
            return;
        }
        std::string source = app.source_label(v.src);
        for (const auto& s : app.sources) if (s.key == v.src) source += " · " + (s.latency_ms > 0 ? std::to_string(s.latency_ms) + " ms" : s.alive ? "在线" : "待测速");
        text(source + (app.detected_player.empty() ? "" : " · " + app.detected_player), Rect(sx + 170, by + 48, sw - 170, 34), 11.5f, th.label3);
        if(quality_shown){
            const float qy=by+94;
            const std::string mode=app.quality_manual?"手动选源":"自动优选";
            text(mode+(app.quality_busy?" · "+std::to_string(app.quality_done)+"/"+std::to_string(app.quality_total)+" 源":" · "+std::to_string(app.source_options.size())+" 条线路"),Rect(sx,qy,sw,22),12,th.yellow,500);
            if(app.selected_option>=0 && app.selected_option<int(app.source_options.size()))
                text(quality_metrics(app.source_options[size_t(app.selected_option)].quality),Rect(sx,qy+23,sw,22),11.5f,th.label2);
            else text(app.quality_busy?"正在获取分辨率、码率和下载速度…":"所选线路尚无有效测速结果",Rect(sx,qy+23,sw,22),11.5f,th.label3);
            text(app.quality_busy?"优先选择速度足够的最高画质，点击换源可手选":app.quality_note,Rect(sx,qy+46,sw,18),10.5f,th.label3);
        }
        float sy = synopsis - offset;
        ui.push_clip(Rect(sx, sy, sw, synopsis_h));
        ui.draw_text(v.content, Rect(sx, sy, sw, full), th.label2, prose);
        ui.pop_clip();
        sy += synopsis_h;
        if (full > 3 * line) {
            if (button(st.detail_expanded ? "收起" : "展开", Rect(sx, sy + 2, 52, 24), id("synopsis"))) st.detail_expanded = !st.detail_expanded;
            sy += 26;
        }
        text((v.director.empty() ? "" : "导演 " + v.director + " · ") + (v.actor.empty() ? "" : "主演 " + v.actor), Rect(sx, sy + 4, sw, 22), 12.5f, th.label3);
        if(picker_h>0 && source_choices(source_y-offset,picker_h))return;
        float y = episodes - offset;
        text("选集", Rect(pad, y, cw, 28), 17, th.label, 600);
        if (count > 1 && button(st.detail_reverse_eps ? "倒序" : "正序", Rect(pad + cw - 60, y, 60, 28), id("episode.order"))) st.detail_reverse_eps = !st.detail_reverse_eps;
        if (rt && button(rt->name + (v.routes.size() > 1 ? " ›" : ""), Rect(pad + 66, y, std::min(180.f, cw - 136), 28), id("episode.route"))) {
            app.detail_route = (route + 1) % int(v.routes.size());
            app.quality_manual=true;app.selected_option=-1;
            for(size_t i=0;i<app.source_options.size();++i)if(app.source_options[i].vod.src==v.src && app.source_options[i].vod.id==v.id && app.source_options[i].route==app.detail_route){app.select_quality_source(int(i));break;}
            st.ep_range = 0;
            return;
        }
        y += 38;
        if (chunks > 1) {
            if (button("上一组", Rect(pad, y, 76, 30), id("episode.prev")) && st.ep_range > 0) --st.ep_range;
            if (narrow) text(std::to_string(start + 1) + "–" + std::to_string(end) + " / " + std::to_string(count), Rect(pad + 82, y, cw - 164, 30), 12, th.label3, 500, true);
            else {
                std::vector<std::string> ranges;
                const int base = st.ep_range / 8 * 8;
                for (int c = base; c < std::min(chunks, base + 8); ++c)
                    ranges.push_back(std::to_string(c * kEpChunk + 1) + "–" + std::to_string(std::min(count, (c + 1) * kEpChunk)));
                if (int hit = segments(ranges, st.ep_range - base, Rect(pad + 82, y, cw - 164, 30), id("episode.range")); hit >= 0) st.ep_range = base + hit;
            }
            if (button("下一组", Rect(pad + cw - 76, y, 76, 30), id("episode.next")) && st.ep_range + 1 < chunks) ++st.ep_range;
            y += 40;
        }
        if (!count) {
            empty(y, app.detail_loading, app.play_note.empty() ? "暂无可播集数" : app.play_note, [&] { app.open_editorial(v, false); });
            return;
        }
        const float width = (cw - 8 * (cols - 1)) / cols;
        for (int k = 0; k < end - start; ++k) {
            const int ep = st.detail_reverse_eps ? end - k - 1 : start + k;
            const Rect b(pad + k % cols * (width + 8), y + k / cols * 52, width, 44);
            if (!visible(b)) continue;
            if (button(rt->eps[ep].name, b, part(id("episode"), ep), SystemIcon::Count, ep == watched)) app.play(route, ep);
            if (ep < watched) ui.fill_rect(Rect(b.x + 12, b.bottom() - 4, b.w - 24, 2), th.yellow, 1);
        }
        text(app.play_note, Rect(pad, y + ((end - start + cols - 1) / cols) * 52 + 8, cw, 28), 12, th.label3);
    }
    void settings() {
        const float saved_pad = pad, saved_width = cw;
        cw = std::min(760.f, cw);
        pad = (area.w - cw) / 2;
        const bool stack = cw < 440;
        float y = top - scroll(top + 780 + (stack ? 116 : 0) + float(app.sources.size()) * 44 + float(app.kazumi_rules.size()) * 60);
        y = header("设置", y);
        auto row = [&](const std::string& label, float height = 50.f) {
            const Rect r(pad, y, cw, height);
            panel(r, th.card_bg, 8);
            text(label, Rect(pad + 16, y, cw - 80, 48), 14, th.label, 500);
            y += height + 2;
            return r;
        };
        Rect r = row("外观");
        if (int hit = segments({"浅色", "深色"}, app.theme_mode, Rect(r.right() - 146, r.y + 10, 130, 28), id("theme")); hit >= 0 && hit != app.theme_mode) {
            st.theme_fade_from = th.window_bg;
            st.theme_fade_t = ui.time();
            app.theme_mode = hit;
            app.save_config();
        }
        auto toggle = [&](const char* label, bool& value) {
            const Rect b = row(label);
            return ui.toggle(&value, Rect(b.right() - 58, b.y + 14, 42, 22), Style());
        };
        if (toggle("贴片广告过滤", app.ad_filter)) { set_ad_filter_enabled(app.ad_filter); app.save_config(); }
        if (toggle("隐藏解说与预告", app.hide_commentary)) {
            set_hide_commentary(app.hide_commentary); app.save_config();
            if (!app.keyword.empty()) { app.search_busy = false; app.search(app.keyword); }
        }
        r = row("播放倍速", stack ? 88 : 50);
        const float speeds[] = {1, 1.25f, 1.5f, 2};
        int speed = 0;
        for (int i = 0; i < 4; ++i) if (std::fabs(app.play_speed - speeds[i]) < .05f) speed = i;
        if (int hit = segments({"1.0x", "1.25x", "1.5x", "2.0x"}, speed,
            Rect(stack ? r.x + 16 : r.right() - 250, r.y + (stack ? 46 : 10), stack ? cw - 32 : 234, 28), id("speed")); hit >= 0) {
            app.play_speed = speeds[hit]; set_playback_speed(app.play_speed); app.save_config();
        }
        r = row("外部播放器", stack ? 88 : 50);
        if (ui.input(&app.player_path, Rect(stack ? r.x + 16 : r.x + 122, r.y + (stack ? 46 : 10), stack ? cw - 32 : cw - 138, 30),
            Style().font(12.5f).hint(app.detected_player.empty() ? "自动探测 PotPlayer / VLC / mpv" : "自动 · " + app.detected_player))) {
            app.refresh_detected_player(); app.save_config();
        }
        y += 22;
        panel(Rect(pad, y, cw, 82), th.card_bg);
        text("聚影 v" JY_VERSION, Rect(pad + 16, y + 12, cw - 150, 24), 14, th.label, 500);
        text(app.update_note.empty() ? "检查新版本与下载更新" : app.update_note, Rect(pad + 16, y + 42, cw - 150, 22), 11.5f, th.label3);
        if (button(app.update_busy ? "检查中…" : "检查更新", Rect(pad + cw - 122, y + 22, 106, 36), id("update"), SystemIcon::Count, true) && !app.update_busy) app.check_update();
        y += 104;
        text("片源", Rect(pad, y, cw, 28), 17, th.label, 600);
        y += 38;
        const char* labels[] = {"测速", "重新导入", app.feed_busy ? "检测中" : "在线源"};
        for (int i = 0; i < 3; ++i) if (button(labels[i], Rect(pad + i * (cw + 8) / 3, y, (cw - 16) / 3, 30), part(id("sources.action"), i))) {
            if (i == 0) app.check_sources(true);
            else if (i == 1) app.reset_curated_sources();
            else if (!app.feed_busy) app.update_source_catalog(true);
        }
        y += 42;
        for (auto& source : app.sources) {
            const Rect b(pad, y, cw, 42);
            if (visible(b)) {
                panel(b, th.card_bg, 6);
                ui.fill_circle(b.x + 14, b.cy(), 3, source.alive ? th.green : source.latency_ms == -1 ? th.label4 : th.red);
                text(source.name, Rect(b.x + 26, y, cw - 150, 42), 13.5f, th.label, 500);
                text(source.latency_ms > 0 ? std::to_string(source.latency_ms) + " ms" : "待测速", Rect(b.right() - 122, y, 60, 42), 11.5f, th.label3);
                if (ui.toggle(&source.enabled, Rect(b.right() - 54, y + 10, 40, 22), Style())) app.save_config();
            }
            y += 44;
        }
        ui.input(&st.new_name, Rect(pad, y + 12, stack ? cw : 120, 30), Style().font(12.5f).hint("名称"));
        ui.input(&st.new_api, Rect(stack ? pad : pad + 128, y + (stack ? 50 : 12), stack ? cw - 76 : cw - 204, 30), Style().font(12.5f).hint("https://.../api.php/provide/vod"));
        if (button("添加", Rect(pad + cw - 68, y + (stack ? 50 : 12), 68, 30), id("source.add"), SystemIcon::Count, true) && !trim(st.new_name).empty() && !trim(st.new_api).empty()) {
            if (is_adult_source(st.new_name, st.new_api)) app.toast_now("该片源不符合规范");
            else {
                Source source; source.key = "u" + std::to_string(std::time(nullptr));
                source.name = trim(st.new_name); source.api = trim(st.new_api);
                app.sources.insert(app.sources.begin(), std::move(source));
                st.new_name.clear(); st.new_api.clear(); app.save_config(); app.check_sources(true);
            }
        }
        y += stack ? 106 : 68;
        text("番剧规则 (Kazumi)", Rect(pad, y, cw, 28), 17, th.label, 600); y += 38;
        for (int i = 0; i < int(app.kazumi_rules.size()); ++i) {
            const auto& rule = app.kazumi_rules[i]; const Rect b(pad, y, cw, 56); y += 60;
            if (!visible(b)) continue;
            panel(b, th.card_bg, 8);
            text(rule.name, Rect(b.x + 12, b.y + 5, cw - 152, 24), 13.5f, th.label, 500);
            text("v" + rule.version, Rect(b.x + 12, b.y + 30, 72, 18), 10.5f, th.label3);
            const Rect badge(b.x + 86, b.y + 30, 60, 18);
            ui.fill_rect(badge, th.yellow.with_alpha(24), 9);
            text(rule.builtin ? "内置精选" : "自定义", badge, 10, th.yellow, 500, true);
            if (button("测试", Rect(b.right() - 136, b.y + 13, 48, 30), id(rule.key + ".test")) && !app.kazumi_busy) app.kazumi_test(i);
            bool enabled = rule.enabled;
            if (ui.toggle(&enabled, Rect(b.right() - 78, b.y + 17, 40, 22), Style())) app.kazumi_toggle(i);
            if (!rule.builtin && button("", Rect(b.right() - 30, b.y + 16, 24, 24), id(rule.key + ".remove"), SystemIcon::Close)) {
                app.kazumi_remove(i); break;
            }
        }
        text(app.kazumi_note, Rect(pad, y + 2, cw, 22), 11.5f, app.kazumi_busy ? th.yellow : th.label3); y += 30;
        ui.input(&st.kazumi_import_text, Rect(pad, y, cw - 76, 34), Style().font(12).hint("粘贴 Kazumi 规则 JSON 或 https://...json 链接"));
        if (button("导入", Rect(pad + cw - 68, y, 68, 34), id("kazumi.import"), SystemIcon::Count, true) && !app.kazumi_busy && !trim(st.kazumi_import_text).empty()) {
            app.kazumi_import(st.kazumi_import_text); st.kazumi_import_text.clear();
        }
        pad = saved_pad;
        cw = saved_width;
    }
    void toast() {
        if (app.toast.empty()) return;
        if (app.toast != st.last_toast || app.toast_until != st.toast_deadline) {
            st.last_toast = app.toast;
            st.toast_deadline = app.toast_until;
            st.toast_enter_t = ui.time();
        }
        const float remain = app.toast_until - ui.time(), elapsed = ui.time() - st.toast_enter_t;
        if (remain <= 0) return;
        const float enter = aino::easing::out_quint(unit(elapsed / .24f)), exit = unit(remain / .3f), alpha = enter * exit;
        if (alpha <= .001f) {
            repaint();
            return;
        }
        const float w = std::min(area.w - 32, ui.text_width(app.toast, 13, 500) + 34);
        const Rect r((area.w - w) / 2, area.bottom() - 62 + (1 - enter) * 16 + (1 - exit) * 8, w, 36);
        ui.drop_shadow(r, 18, 16, Color(0, 0, 0, uint8_t(120 * alpha)), 5);
        panel(r, Color::hex(0x22262E).scaled_alpha(alpha), 18);
        text(app.toast, r.inset(12, 0), 13, Color::white().scaled_alpha(alpha), 500, true);
        if (elapsed < .24f || remain <= .3f) repaint();
        else ui.request_frame_in(remain - .3f);
    }
};
} // namespace

void draw_app(aino::Ui& ui, App& app, aino::Window& win, UiState& st) {
    static const bool timing = std::getenv("JUYING_TIMING") != nullptr;
    const auto started = timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    std::lock_guard<std::recursive_mutex> lock(app.mu);
    app.set_clock(ui.time());
    if (st.cloud_connected_seen != app.cloud_connected_seq) {
        st.cloud_connected_seen = app.cloud_connected_seq; st.cloud_add_open = false; st.cloud_draft = {};
        st.cloud_manual = st.cloud_password_hint = false;
        if (app.page == Page::Cloud) { st.reset_scroll = true; ui.set_focus(nullptr); }
    }
    if (app.page != Page::Cloud && app.cloud_qr_active) app.cloud_qr_cancel();
    const auto& in = ui.input();
    if (in.pressed[0]) { st.tap_px = in.mouse.x; st.tap_py = in.mouse.y; st.tap_blocked = false; }
    if (in.down[0] && std::hypot(in.mouse.x - st.tap_px, in.mouse.y - st.tap_py) > 8) st.tap_blocked = true;
    if (st.applied_theme != app.theme_mode) {
        st.applied_theme = app.theme_mode;
        const auto theme = make_theme(app.theme_mode == 1);
        win.set_theme(theme); ui.set_theme(theme);
    }
    if (st.search_due > 0) {
        if (ui.time() >= st.search_due) { st.search_due = -1; app.search(app.keyword); }
        else ui.request_frame_in(st.search_due - ui.time());
    }
    View v(ui, app, st);
    v.finish_play_intent();
    if (in.key_pressed[aino::KEY_ESC] && app.page != Page::Home) v.back();
    if (in.ctrl() && in.key_pressed['K'] && app.page != Page::Search) app.go(Page::Search);
    const std::string key = std::to_string(int(app.page)) + "|" + (app.page == Page::Home || app.page == Page::Anime ?
        std::to_string(app.channel) + "|" + std::to_string(st.anime_mode) + "|" + std::to_string(app.anime_day) :
        app.page == Page::Charts ? std::to_string(app.chart_tab) : app.page == Page::Search ? app.keyword + "|" + std::to_string(st.search_filter) :
        app.page == Page::Detail ? app.cur.name : app.page == Page::Library ? std::to_string(st.lib_tab) :
        app.page == Page::Cloud ? std::to_string(app.cloud_idx) + "|" + (app.cloud_crumbs.empty() ? "" : app.cloud_crumbs.back().id) +
            "|" + st.cloud_filter + "|" + std::to_string(st.cloud_sort_size) : "settings");
    if (key != st.view_key) {
        if (!st.view_key.empty()) st.scroll_mem[st.view_key] = st.last_offset;
        st.restore_to = st.scroll_mem.count(key) ? st.scroll_mem[key] : 0;
        st.view_key = key;
    }
    if (st.reset_scroll) { st.restore_to = 0; st.reset_scroll = false; }
    if (app.page != st.last_page || app.channel != st.last_channel) {
        st.page_enter_t = ui.time(); st.last_page = app.page; st.last_channel = app.channel;
    }
    ui.clear(ui.theme().window_bg);
    const float enter = aino::easing::out_quint(unit((ui.time() - st.page_enter_t) / .28f));
    // Translation preserves the image renderer's 1:1 sampling path; a barely
    // visible 0.8% page zoom used to resample every visible cover each frame.
    Transform transform{{st.page_dir * (1 - enter) * 26, st.page_dir ? 0 : (1 - enter) * 14}, 1, 0, {v.area.cx(), v.area.cy()}};
#ifdef AINO_RENDER_DIAGNOSTICS
    if (st.diagnostic_original_effects) transform.scale = 1-(1-enter)*.008f;
#endif
    const bool animate = app.page != Page::Detail && enter < 1;
    ui.push_clip(v.area);
    if (animate) ui.push_transform(transform);
    switch (app.page) {
        case Page::Home: if (app.channel) v.channel(); else v.home(); break;
        case Page::Anime: case Page::Charts: v.channel(); break;
        case Page::Search: v.search(); break;
        case Page::Detail: v.detail(); break;
        case Page::Library: v.library(); break;
        case Page::Settings: v.settings(); break;
        case Page::Cloud: v.cloud(); break;
    }
    if (animate) { ui.pop_transform(); ui.request_animation_frame(); }
    ui.pop_clip();
    if (st.morph.active && st.morph.reverse && app.page != Page::Detail) {
        const float t = unit((ui.time() - st.morph.start_t) / .3f);
        if (t < 1) {
            Vod item; item.pic = st.morph.pic; item.name = st.morph.title;
            v.poster(item, interpolate(st.morph.from_rect, st.morph.origin_rect, aino::easing::out_quint(t)), {st.morph.from_rect.w, st.morph.from_rect.h});
            ui.request_animation_frame();
        } else st.morph.active = false;
    }
    v.chrome();
    const float theme_t = unit((ui.time() - st.theme_fade_t) / .24f);
    if (theme_t < 1) {
        ui.fill_rect(Rect(0, 0, ui.width(), ui.height()), st.theme_fade_from.scaled_alpha(.68f * (1 - aino::easing::out_cubic(theme_t))), 0);
        ui.request_animation_frame();
    }
    v.toast();
    if (!in.down[0]) st.rail_drag = -1;
    if (st.scroll_mem.size() > 64) st.scroll_mem.clear();
    if (timing) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        if (FILE* f = std::fopen((data_dir() + "/timing.log").c_str(), "a")) {
            std::fprintf(f, "frame=%.2fms page=%d ch=%d scroll=%.1f\n", ms, int(app.page), app.channel, st.last_offset);
            std::fclose(f);
        }
    }
}
} // namespace jy
