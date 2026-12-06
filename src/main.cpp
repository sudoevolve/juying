// 聚影 —— 影视聚合客户端。桌面 main() 与 Android android_main() 共用同一份界面代码。
#define AINO_IMPLEMENTATION
#include "aino.hpp"
#include <cstdio>
#include <cstdlib>
#include "app.h"
#include "platform.h"
#include "ui.h"
#if defined(__ANDROID__)
#include <android/window.h>
#endif
namespace {
aino::Window* g_win = nullptr;
jy::App g_app;
jy::UiState g_state;
void run_window(aino::Window& win) {
    g_win = &win; g_app.waker = [] { if (g_win) g_win->wake(); };
    g_app.boot();
    win.run([](aino::Ui& ui) { if (g_win) jy::draw_app(ui, g_app, *g_win, g_state); });
    jy::window_hide_native();
    {
        std::lock_guard<std::recursive_mutex> lock(g_app.mu);
        g_app.waker = nullptr; g_win = nullptr;
    }
    g_app.shutdown();
}
}  // namespace
#if defined(__ANDROID__)
static void juying_android_main(aino::detail::AndroidApp* app) {
    jy::platform_init(app->activity);
    // Keep the UI visible while browsing/debugging. Android applies this only
    // while this activity's window is visible; background apps don't hold a wake lock.
    ANativeActivity_setWindowFlags(app->activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
    aino::WindowConfig cfg;
    cfg.title = "聚影";
    cfg.native_surface = app->window;
    cfg.ime_java_class = "dev.aino.bridge.AinoImeView"; cfg.app_id = "dev.juying.app";
    aino::Window win(cfg);
    if (win.ok()) run_window(win);
}
AINO_ANDROID_MAIN(juying_android_main)
#else
int main(int, char**) {
    aino::WindowConfig cfg;
    cfg.width = 1280; cfg.height = 800;
    cfg.min_width = 360; cfg.min_height = 560;
    cfg.title = "聚影"; cfg.center = true; cfg.high_dpi = true; cfg.resizable = true;
    cfg.font_family = jy::pick_ui_font(false); cfg.font_family_mono = jy::pick_ui_font(true);
    // JUYING_SIZE=390x780 在桌面上按手机比例预览同一套窄屏布局
    if (const char* size = std::getenv("JUYING_SIZE")) {
        int w = 0, h = 0;
        if (std::sscanf(size, "%dx%d", &w, &h) == 2 && w >= 320 && h >= 480) {
            cfg.width = w; cfg.height = h;
        }
    }
    aino::Window win(cfg);
    if (!win.ok()) return 1;
    jy::window_enable_frameless();
    run_window(win);
    return 0;
}
#endif
