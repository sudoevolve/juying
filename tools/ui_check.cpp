// Runs the production draw_app/PosterCache/renderer, without booting user accounts.
// --fetch build/ui-fixture.json : fetch public discovery data once.
// --fixture build/ui-fixture.json [--capture build/captures] [--bench]
// Set LOCALAPPDATA to an isolated directory before running. No personal config is read.
#define AINO_IMPLEMENTATION
#include "aino.hpp"
#include "src/ui.h"
#include "src/json.h"
#include "src/image_blend.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <numeric>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
static bool original_effects = false, original_blend = false;
static void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
static std::string quote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c >= 32) out += c;
    }
    return out + '"';
}
static void fixture(jy::App& app, const std::string& path, bool fetch) {
    if (fetch) {
        for (int i = 0; i < 5; ++i) app.load_shelf(i, true);
        const auto deadline = Clock::now() + std::chrono::seconds(50);
        for (;;) {
            bool busy = false;
            { std::lock_guard<std::recursive_mutex> lock(app.mu);
              for (bool b : app.shelf_busy) busy |= b; }
            if (!busy || Clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        // Fetch the first still synchronously so every replay uses identical data.
        { std::lock_guard<std::recursive_mutex> lock(app.mu);
          require(!app.hero_slides.empty(), "public discovery fetch failed"); }
        std::this_thread::sleep_for(std::chrono::seconds(2));
        std::lock_guard<std::recursive_mutex> lock(app.mu);
        std::ofstream out(fs::u8path(path));
        out << "[";
        for (int s = 0; s < 6; ++s) {
            if (s) out << ',';
            out << '[';
            const auto& rows = s == 5 ? app.hero_slides : app.shelves[s];
            for (size_t i = 0; i < rows.size(); ++i) {
                if (i) out << ',';
                const auto& v = rows[i];
                out << "{\"id\":" << quote(v.id) << ",\"name\":" << quote(v.name)
                    << ",\"pic\":" << quote(v.pic) << ",\"backdrop\":" << quote(v.backdrop)
                    << ",\"year\":" << quote(v.year) << ",\"type\":" << quote(v.type_name)
                    << ",\"score\":" << v.score << '}';
            }
            out << ']';
        }
        out << ']';
        require(bool(out), "cannot write fixture");
    } else {
        std::ifstream in(fs::u8path(path));
        std::string text((std::istreambuf_iterator<char>(in)), {});
        jy::JVal root;
        require(jy::json_parse(text, root) && root.arr.size() == 6, "invalid fixture");
        for (int s = 0; s < 6; ++s) for (const auto& row : root.arr[s].arr) {
            jy::Vod v; v.src = "douban"; v.id = v.douban_id = row.s("id"); v.name = row.s("name");
            v.pic = row.s("pic"); v.backdrop = row.s("backdrop"); v.year = row.s("year");
            v.type_name = row.s("type"); v.score = row.n("score");
            (s == 5 ? app.hero_slides : app.shelves[s]).push_back(std::move(v));
        }
    }
    app.charts[0] = app.shelves[0]; app.chart_time[0] = 1;
    app.results = app.shelves[0]; app.keyword = "热门";
    app.search_done = app.search_total = 6;
    app.kazumi_rules = jy::kazumi_builtin_rules();
    require(!app.hero_slides.empty(), "empty hero fixture");
    app.cur = app.hero_slides[0];
    app.cur.content = "截图演示数据。影片元数据和封面来自公开推荐接口；播放线路仅用于展示剧集选择，不会发起播放。";
    app.cur.actor = "公开推荐 · 影片详情";
    jy::Route route; route.name = "演示线路";
    for (int i = 1; i <= 24; ++i) route.eps.push_back({"第" + std::to_string(i) + "集", ""});
    app.cur.routes.push_back(std::move(route));
    for (const auto& v : app.hero_slides) app.favs.push_back({v.name,v.pic,v.src,v.id,v.year,v.remarks});
    app.sources.push_back({"demo", "演示源（未连接）", "https://example.invalid/api.php/provide/vod"});
}
static void bmp(const fs::path& path, const aino::Canvas& cv) {
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    fh.bfType = 0x4d42; fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + cv.w * cv.h * 4;
    ih.biSize = sizeof ih; ih.biWidth = cv.w; ih.biHeight = -cv.h;
    ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&fh), sizeof fh);
    out.write(reinterpret_cast<const char*>(&ih), sizeof ih);
    for (int y = 0; y < cv.h; ++y) out.write(reinterpret_cast<const char*>(cv.px + y * cv.stride), cv.w * 4);
    require(bool(out), "capture write failed");
}
struct Surface {
    aino::Ui ui;
    aino::detail::DirectWriteTextRenderer text;
    aino::Canvas canvas;
    std::vector<uint8_t> pixels;
    float width, height, dpi;
    jy::UiState state;
    Surface(int w, int h, float d) : width(float(w)), height(float(h)), dpi(d) {
        canvas.w = int(w * d); canvas.h = int(h * d); canvas.stride = canvas.w * 4;
        pixels.resize(size_t(canvas.stride) * canvas.h); canvas.px = pixels.data();
        text.init(d, jy::pick_ui_font(false), jy::pick_ui_font(true));
        ui.impl->canvas = &canvas; ui.impl->text = &text;
        ui.impl->input.mouse = {-100, -100};
        state.diagnostic_original_effects = original_effects;
        state.diagnostic_original_blend = original_blend;
    }
    double frame(jy::App& app, aino::Window& win) {
        const auto start = Clock::now();
        ui.begin_frame(width, height, 1.f / 60, dpi);
        jy::draw_app(ui, app, win, state);
        ui.end_frame();
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }
    void warm(jy::App& app, aino::Window& win) {
        for (int i = 0; i < 150; ++i) {
            frame(app, win);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
};
static void measure(jy::App& app, aino::Window& win, const char* name, int w, int h, float dpi, int ablation = 0, bool transition = false) {
    Surface s(w, h, dpi); s.warm(app, win);
    if (transition) {
        // All slides resident before timing: exclude downloads/decodes from the
        // controlled crossfade/transform comparison. Arrivals are measured below.
        for (size_t i = 0; i < app.hero_slides.size(); ++i) {
            s.state.hero_idx = int(i);
            for (int j = 0; j < 15; ++j) { s.frame(app,win); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        }
        s.state.hero_idx = 0; s.warm(app,win);
    }
    require(app.posters.metrics().pending == 0, "warm-up incomplete; prefetch captures before benchmarking");
    s.ui.impl->diagnostic_skip_images = ablation == 1;
    s.ui.impl->diagnostic_skip_blur = ablation == 2;
    s.ui.impl->prof_on = true;
    std::vector<double> times;
    const auto before = app.posters.metrics();
    for (int i = 0; i < 90; ++i) {
        if (transition) {
            s.state.page_enter_t = s.ui.time() - .1f;
            if (app.page == jy::Page::Home && i % 30 == 0) s.state.hero_idx = (s.state.hero_idx+1) % int(app.hero_slides.size());
        }
        times.push_back(s.frame(app, win));
    }
    std::sort(times.begin(), times.end());
    const auto* p = s.ui.impl;
    const double n = double(times.size()) * 1000;
    std::cout << name << ',' << w << ',' << h << ',' << dpi << ',' << times[45] << ',' << times[85]
        << ',' << p->pf_image_us/n << ',' << p->pf_blur_us/n << ',' << p->pf_fill_us/n
        << ',' << p->pf_text_us/n << ',' << p->pf_shadow_us/n << ',' << app.posters.count()
        << ',' << app.posters.metrics().submitted-before.submitted << ',' << before.resident_bytes << std::endl;
}
static void arrivals(jy::App& app, aino::Window& win) {
    app.page = jy::Page::Home; app.posters.clear();
    Surface s(390,844,3);
    const auto before = app.posters.metrics();
    std::cout << "arrival,frame,frame_ms,completed,pending,submitted,decode_us,transform_us,resident_bytes\n";
    for (int i = 0; i < 120; ++i) {
        const double ms = s.frame(app,win);
        const auto m = app.posters.metrics();
        std::cout << "arrival," << i << ',' << ms << ',' << m.completed-before.completed << ',' << m.pending
            << ',' << m.submitted-before.submitted << ',' << m.decode_us-before.decode_us
            << ',' << m.transform_us-before.transform_us << ',' << m.resident_bytes << '\n';
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
}
static void primitives() {
    for (float dpi : {1.f, 3.f}) for (float ratio : {.5f, 1.f, 2.f}) for (float zoom : {1.f, 1.025f}) {
        Surface s(390, 844, dpi);
        aino::Image image; image.width = int(390 * dpi * ratio); image.height = int(500 * dpi * ratio);
        image.pixels.resize(size_t(image.width) * image.height * 4, 255);
        for (size_t i = 0; i < image.pixels.size(); i += 4) { image.pixels[i] = uint8_t(i * 7); image.pixels[i+1] = uint8_t(i * 13); }
        std::vector<double> times;
        for (int i = 0; i < 45; ++i) {
            s.ui.begin_frame(s.width,s.height,1.f/60,dpi);
            aino::Transform tf; tf.scale = zoom; tf.origin = {195,250}; s.ui.push_transform(tf);
            const auto start = Clock::now();
            s.ui.draw_image(image, {0,0,390,500});
            times.push_back(std::chrono::duration<double,std::milli>(Clock::now()-start).count());
            s.ui.pop_transform(); s.ui.end_frame();
        }
        std::sort(times.begin(), times.end());
        std::cout << "primitive_image," << dpi << ',' << ratio << ',' << zoom << ',' << times[22] << ',' << times[42] << '\n';
    }
}
static void blend_benchmark() {
    const size_t count = 1170u*1500u*4u;
    std::vector<uint8_t> a(count),b(count),out(count);
    for (size_t i = 0; i < count; ++i) { a[i] = uint8_t(i*17); b[i] = uint8_t(i*29+53); }
    volatile unsigned sink = 0;
    for (bool original : {true,false}) {
        std::vector<double> times;
        for (int iteration = 0; iteration < 45; ++iteration) {
            const unsigned weight = unsigned(iteration*5+1);
            const auto start = Clock::now();
            if (original) for (size_t i = 0; i < count; ++i)
                out[i] = uint8_t((int(a[i])*(256-weight)+int(b[i])*weight+128)>>8);
            else jy::crossfade_rgba(a.data(),b.data(),out.data(),count,weight);
            times.push_back(std::chrono::duration<double,std::milli>(Clock::now()-start).count());
            sink += out[size_t(iteration)*109];
        }
        std::sort(times.begin(),times.end());
        std::cout << (original ? "blend_original," : "blend_optimized,") << count << ',' << times[22] << ',' << times[42] << '\n';
    }
}
static void loading_check(jy::App& app, aino::Window& win, const std::string& capture) {
    app.page = jy::Page::Home; app.theme_mode = 1;
    app.hist = {{app.cur.name,app.cur.src,app.cur.id,app.cur.pic,"demo","01","",0}};
    app.hero_slides.clear();
    for (int i = 0; i < 5; ++i) { app.shelves[i].clear(); app.shelf_busy[i] = true; }
    for (bool mobile : {false,true}) {
        Surface s(mobile ? 390 : 1280,mobile ? 844 : 800,1);
        s.warm(app,win);
        const int x = mobile ? 330 : 600, y = mobile ? 520 : 600;
        const auto* pixel = s.canvas.px + y*s.canvas.stride + x*4;
        const auto bg = s.ui.theme().window_bg;
        require(pixel[aino::detail::CH_R] == bg.r && pixel[aino::detail::CH_G] == bg.g
                && pixel[aino::detail::CH_B] == bg.b,"hero skeleton escaped into history area");
        if (!capture.empty()) bmp(fs::u8path(capture)/(mobile ? "mobile-loading-history.bmp" : "loading-history.bmp"),s.canvas);
    }
    std::cerr << "PASS loading skeleton bounds with history (desktop and mobile)\n";
}
static void quality_capture(jy::App& app,aino::Window& win,const std::string& capture){
    app.page=jy::Page::Detail;app.theme_mode=1;
    for(int i=0;i<3;++i){
        jy::App::SourceOption option;option.vod=app.cur;option.route=0;
        option.vod.src="demo-"+std::to_string(i);option.label="演示源 "+std::to_string(i+1);
        option.episode="第1集";option.quality.playable=true;
        option.quality.width=i==0?3840:i==1?1920:1280;option.quality.height=i==0?2160:i==1?1080:720;
        option.quality.bitrate_bps=i==0?18000000:i==1?6000000:2500000;
        option.quality.speed_bps=i==0?12000000:i==1?50000000:60000000;
        option.quality.latency_ms=320+i*70;app.source_options.push_back(std::move(option));
    }
    app.select_quality_source(-1);app.quality_note="演示测速数据 · 实际结果由线路探测获得";
    for(bool mobile:{false,true}){
        Surface s(mobile?390:1280,mobile?844:1000,1);s.state.source_picker_open=true;
        s.warm(app,win);
        bmp(fs::u8path(capture)/(mobile?"mobile-source-quality.bmp":"source-quality.bmp"),s.canvas);
        require(app.selected_option==1 && !app.quality_manual,"automatic selection chooses sustainable 1080p over slow 4K");
        app.select_quality_source(2);
        require(app.selected_option==2 && app.quality_manual && app.cur.src=="demo-2","manual source selection pins requested source");
        app.select_quality_source(-1);
        require(app.selected_option==1 && !app.quality_manual,"return to automatic selection");
    }
    std::cerr<<"PASS source picker automatic/manual integration and captures\n";
}
int main(int argc, char** argv) {
    try {
        std::string path, capture; bool fetch = false, bench = false, compare = false, loading = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if ((arg == "--fetch" || arg == "--fixture") && i+1 < argc) { fetch = arg == "--fetch"; path = argv[++i]; }
            else if (arg == "--capture" && i+1 < argc) capture = argv[++i];
            else if (arg == "--bench") bench = true;
            else if (arg == "--compare") compare = true;
            else if (arg == "--loading-check") loading = true;
            else if (arg == "--original-effects") original_effects = true;
            else if (arg == "--original-blend") original_blend = true;
            else throw std::runtime_error("unknown argument");
        }
        require(!path.empty(), "use --fetch/--fixture path [--bench] [--capture directory]");
        jy::App app; fixture(app, path, fetch);
        aino::WindowConfig cfg; cfg.width = 400; cfg.height = 400; cfg.title = "UI diagnostics";
        aino::Window win(cfg); require(win.ok(), "window creation failed");
        auto* native = static_cast<aino::detail::Win32State*>(win.impl->native);
        jy::window_enable_frameless();
        ShowWindow(native->hwnd, SW_HIDE);
        if (compare) {
            std::cout << "scene,width,height,dpi,median_ms,p95_ms,image_ms,blur_ms,fill_ms,text_ms,shadow_ms,cached_images,new_jobs,resident_bytes\n";
            for (int repeat = 0; repeat < 3; ++repeat) for (int j = 0; j < 4; ++j) {
                const int mode = repeat%2 ? 3-j : j;
                original_effects = mode < 2; original_blend = mode == 0 || mode == 2;
                const char* names[] = {"original_transition","blend_only_transition","effects_only_transition","optimized_transition"};
                app.page = jy::Page::Home; measure(app,win,names[mode],390,844,3,0,true);
            }
            blend_benchmark();
        }
        if (bench) {
            std::cout << "scene,width,height,dpi,median_ms,p95_ms,image_ms,blur_ms,fill_ms,text_ms,shadow_ms,cached_images,new_jobs,resident_bytes\n";
            for (float d : {1.f, 3.f}) {
                app.page = jy::Page::Home; app.channel = 0; measure(app,win,"home",390,844,d);
                app.page = jy::Page::Charts; measure(app,win,"charts",390,844,d);
                app.page = jy::Page::Detail; measure(app,win,"detail",390,844,d);
            }
            app.page = jy::Page::Home; measure(app,win,"home",1280,800,1);
            app.page = jy::Page::Home;
            measure(app,win,"home_no_images",390,844,3,1);
            measure(app,win,"home_no_blur",390,844,3,2);
            measure(app,win,"home_transition",390,844,3,0,true);
            primitives();
            arrivals(app,win);
        }
        if (!capture.empty()) fs::create_directories(fs::u8path(capture));
        if (!capture.empty() && !loading) {
            fs::create_directories(fs::u8path(capture));
            struct Shot { const char* name; jy::Page page; int w,h,theme; };
            const Shot shots[] = {
                {"home",jy::Page::Home,1280,800,0}, {"home-dark",jy::Page::Home,1280,800,1},
                {"charts",jy::Page::Charts,1280,800,1}, {"search",jy::Page::Search,1280,800,0},
                {"detail-play",jy::Page::Detail,1280,800,1}, {"settings",jy::Page::Settings,1280,800,0},
                {"mobile-home",jy::Page::Home,390,844,1}, {"mobile-detail",jy::Page::Detail,390,844,1},
                {"cloud",jy::Page::Cloud,1280,800,1}, {"library",jy::Page::Library,1280,800,0},
                {"mobile-charts",jy::Page::Charts,390,844,1}, {"mobile-search",jy::Page::Search,390,844,1},
                {"mobile-cloud",jy::Page::Cloud,390,844,1}, {"mobile-settings",jy::Page::Settings,390,844,1}
            };
            for (const auto& shot : shots) {
                app.page = shot.page; app.theme_mode = shot.theme;
                Surface s(shot.w,shot.h,1); s.warm(app,win);
                bmp(fs::u8path(capture)/(std::string(shot.name)+".bmp"),s.canvas);
                std::cerr << "captured " << shot.name << '\n';
            }
        }
        if(!capture.empty() && !loading)quality_capture(app,win,capture);
        if (loading || !capture.empty()) loading_check(app,win,capture);
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
