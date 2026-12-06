// Runs the actual Android input backend on the connected device, no Activity.
#define AINO_IMPLEMENTATION
#include "aino.hpp"
#include <cstdio>
#include <cstdlib>

static void check(bool value, const char* message) {
    if (!value) { std::fprintf(stderr,"FAIL %s\n",message); std::exit(1); }
}
int main() {
    aino::Window::Impl owner;
    aino::detail::AndroidState state;
    state.owner = &owner; state.device_scale = owner.scale = 2.5f;
    using namespace aino::detail;
    android_touch_begin(&state,500,1800);
    android_feed_input(&state);
    auto& in = owner.ui.impl->input;
    check(in.down[0] && in.pressed[0] && in.pointer_hover,"touch down feedback");
    owner.ui.impl->active = 123;
    android_touch_move(&state,510,1200);
    android_feed_input(&state);
    check(in.mouse.x == 204 && in.mouse.y == 480,"finger coordinates follow scroll");
    check(in.touch_scrolling && !in.pointer_hover && !in.down[0],"scroll suppresses press and hover");
    check(!owner.ui.impl->active && in.wheel < 0,"scroll cancels capture and routes wheel");
    check(!owner.ui.hovered({0,0,1200,848}),"no hot card beneath scrolling finger");
    android_touch_move(&state,500,1790); // returning near the origin must not click
    android_touch_end(&state,false,1790);
    android_feed_input(&state);
    check(!in.released[0] && !in.pointer_hover,"scroll release cannot become click");
    android_feed_input(&state);
    check(!in.pointer_hover,"no sticky mouse hover after touch release");
    android_touch_begin(&state,500,400);
    android_feed_input(&state);
    android_touch_end(&state,false,400);
    android_feed_input(&state);
    check(in.released[0] && in.pointer_hover,"ordinary tap still releases");
    android_touch_begin(&state,500,400);
    android_touch_move(&state,800,410);
    android_feed_input(&state);
    check(in.down[0] && !in.touch_scrolling && in.mouse.x == 320,"horizontal rail drag remains active");
    android_touch_end(&state,true,410);
    android_feed_input(&state);
    check(!in.down[0] && !in.released[0],"cancel never clicks");
    std::puts("PASS Android touch coordinates, scroll cancellation, tap, horizontal drag and release");
}
