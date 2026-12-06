// CPU 渲染回归：用标量双线性参考核校验快路径，不依赖窗口或网络。
#define AINO_IMPLEMENTATION
#define AINO_RENDER_DIAGNOSTICS
#include <aino.hpp>
#include "src/image_blend.h"

#include <chrono>
#include <cstdio>

namespace {

aino::Image make_image(int w, int h, bool alpha) {
    aino::Image image;
    image.width = w;
    image.height = h;
    image.pixels.resize(size_t(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            auto* p = image.pixels.data() + (size_t(y) * w + x) * 4;
            p[0] = uint8_t((x * 7 + y * 13) % 256);
            p[1] = uint8_t((x * 11 + y * 3) % 256);
            p[2] = uint8_t((x * 5 + y * 17) % 256);
            p[3] = alpha ? uint8_t((x * 19 + y * 23) % 256) : 255;
        }
    }
    return image;
}

void reference_image(aino::Canvas& cv, const aino::Image& image, const aino::Rect& box,
                     const aino::Ui& ui) {
    const auto& m = ui.impl->xf;
    const float scale = ui.dpi_scale();
    const float inv_det = 1.0f / (m.a * m.d - m.b * m.c);
    for (int y = 0; y < cv.h; ++y) {
        for (int x = 0; x < cv.w; ++x) {
            const float px = (float(x) + .5f) / scale - m.e;
            const float py = (float(y) + .5f) / scale - m.f;
            const float lx = (m.d * px - m.c * py) * inv_det;
            const float ly = (m.a * py - m.b * px) * inv_det;
            const float u = (lx - box.x) / box.w;
            const float v = (ly - box.y) / box.h;
            if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
            const float fx = std::max(0.f, std::min(float(image.width - 1), u * image.width - .5f));
            const float fy = std::max(0.f, std::min(float(image.height - 1), v * image.height - .5f));
            const int sx = int(fx), sy = int(fy);
            const int sx1 = std::min(sx + 1, image.width - 1);
            const int sy1 = std::min(sy + 1, image.height - 1);
            const float dx = fx - sx, dy = fy - sy;
            const float weights[] = {(1 - dx) * (1 - dy), dx * (1 - dy), (1 - dx) * dy, dx * dy};
            const size_t offsets[] = {size_t(sy) * image.width + sx, size_t(sy) * image.width + sx1,
                                      size_t(sy1) * image.width + sx, size_t(sy1) * image.width + sx1};
            float alpha = 0, r = 0, g = 0, b = 0;
            for (int i = 0; i < 4; ++i) {
                const auto* p = image.pixels.data() + offsets[i] * 4;
                const float a = weights[i] * p[3];
                alpha += a;
                r += a * p[0];
                g += a * p[1];
                b += a * p[2];
            }
            if (alpha > 0) {
                cv.blend(x, y, aino::Color(uint8_t(r / alpha + .5f), uint8_t(g / alpha + .5f),
                    uint8_t(b / alpha + .5f), uint8_t(std::min(alpha + .5f, 255.f))), 1.f);
            }
        }
    }
}

bool check_image(float dpi, float dx, float dy, float zoom, float rotation, bool alpha, bool single_row = false) {
    constexpr int w = 1592, h = 144;
    std::vector<uint8_t> actual(w * h * 4), expected(w * h * 4);
    aino::Canvas cv, ref;
    cv.px = actual.data();
    ref.px = expected.data();
    cv.w = ref.w = w;
    cv.h = ref.h = h;
    cv.stride = ref.stride = w * 4;
    cv.clear(aino::Color(41, 62, 85));
    ref.clear(aino::Color(41, 62, 85));
    const auto image = make_image(113, single_row ? 1 : 83, alpha);
    const aino::Rect box(-3.f / dpi, 5.f / dpi, 113.f / dpi, 83.f / dpi);
    aino::Ui ui;
    ui.impl->canvas = &cv;
    ui.begin_frame(w / dpi, h / dpi, 1.f / 60, dpi);
    cv.set_clip(9, 7, w - 11, h - 13);
    ref.set_clip(9, 7, w - 11, h - 13);
    aino::Transform t;
    t.translate = aino::Vec2(dx / dpi, dy / dpi);
    t.scale = zoom;
    t.rotate = rotation;
    t.origin = aino::Vec2(50.f / dpi, 45.f / dpi);
    ui.push_transform(t);
    reference_image(ref, image, box, ui);
    ui.draw_image(image, box);
    ui.pop_transform();
    ui.end_frame();
    int max_error = 0;
    for (size_t i = 0; i < actual.size(); ++i) {
        max_error = std::max(max_error, std::abs(int(actual[i]) - int(expected[i])));
    }
    if (max_error > 1) {
        std::printf("FAIL dpi=%.2f translation=%.3f,%.3f zoom=%.3f rotation=%.3f alpha=%d error=%d\n",
            dpi, dx, dy, zoom, rotation, int(alpha), max_error);
        return false;
    }
    return true;
}

void benchmark() {
    constexpr int w = 1920, h = 1200, iterations = 80;
    std::vector<uint8_t> pixels(w * h * 4);
    aino::Canvas cv;
    cv.px = pixels.data();
    cv.w = w;
    cv.h = h;
    cv.stride = w * 4;
    const auto image = make_image(1800, 730, false);
    aino::Ui ui;
    ui.impl->canvas = &cv;
    for (float zoom : {1.f, 1.035f, .992f}) {
        for (float offset : {0.f, .375f}) {
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < iterations; ++i) {
                ui.begin_frame(float(w), float(h), 1.f / 60, 1.f);
                aino::Transform transform;
                transform.scale = zoom;
                transform.origin = aino::Vec2(w * .5f, h * .45f);
                ui.push_transform(transform);
                ui.draw_image(image, aino::Rect(40, 20 + offset, 1800, 730));
                ui.pop_transform();
                ui.end_frame();
            }
            const double ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count() / iterations;
            std::printf("image zoom=%.3f offset=%.3f %.3f ms/frame\n", zoom, offset, ms);
        }
    }
}

bool check_blend_rows() {
    constexpr int w = 47, h = 3;
    std::vector<uint8_t> actual(w * h * 4), expected(w * h * 4);
    aino::Canvas cv;
    cv.px = actual.data();
    cv.w = w;
    cv.h = h;
    cv.stride = w * 4;
    cv.set_clip(3, 1, w - 2, 2);
    for (int alpha = 0; alpha <= 255; ++alpha) {
        for (float coverage : {0.f, .125f, .5f, .999f, 1.f}) {
            for (size_t i = 0; i < actual.size(); ++i) {
                actual[i] = expected[i] = uint8_t(i * 17);
            }
            const aino::Color color(19, 139, 247, uint8_t(alpha));
            const int sa = int(float(alpha) * coverage * (256.f / 255.f) + .5f);
            for (int x = 3; x < w - 2; ++x) {
                auto* p = expected.data() + (w + x) * 4;
                if (sa > 0) {
                    p[aino::detail::CH_R] = uint8_t((19 * sa + p[aino::detail::CH_R] * (256 - sa) + 128) >> 8);
                    p[aino::detail::CH_G] = uint8_t((139 * sa + p[aino::detail::CH_G] * (256 - sa) + 128) >> 8);
                    p[aino::detail::CH_B] = uint8_t((247 * sa + p[aino::detail::CH_B] * (256 - sa) + 128) >> 8);
                    p[aino::detail::CH_A] = 255;
                }
            }
            cv.blend_row(1, -4, w + 5, color, coverage);
            if (actual != expected) {
                std::printf("FAIL blend alpha=%d coverage=%.3f\n", alpha, coverage);
                return false;
            }
        }
    }
    return true;
}

bool check_crossfade() {
    // Every weight and every byte pair, including unaligned buffers and a tail.
    std::vector<uint8_t> a(65539), b(a.size()), out(a.size());
    for (size_t i = 0; i < a.size(); ++i) { a[i] = uint8_t(i); b[i] = uint8_t(i>>8); }
    for (unsigned weight = 0; weight <= 256; ++weight) {
        jy::crossfade_rgba(a.data()+1,b.data()+1,out.data()+1,a.size()-1,weight);
        for (size_t i = 1; i < a.size(); ++i) {
            const unsigned expected = (unsigned(a[i])*(256-weight)+unsigned(b[i])*weight+128)>>8;
            if (out[i] != expected) { std::printf("FAIL crossfade weight=%u byte=%zu\n",weight,i); return false; }
        }
    }
    return true;
}

bool check_blur() {
    constexpr int w = 320, h = 220;
    for (float radius : {0.f,11.25f,28.f}) for (float blur : {3.f,9.5f,16.f,40.f}) {
        std::vector<uint8_t> actual(w*h*4),expected;
        for (size_t i = 0; i < actual.size(); ++i) actual[i] = uint8_t(i*17+(i/19)*7);
        expected = actual;
        aino::Canvas a,b;
        a.px = actual.data(); b.px = expected.data();
        a.w = b.w = w; a.h = b.h = h; a.stride = b.stride = w*4;
        a.set_clip(8,12,w-5,h-9); b.set_clip(8,12,w-5,h-9);
        const aino::Rect rect(-3.25f,8.5f,260.25f,175.5f);
        aino::detail::blur_backdrop(a,rect,radius,blur);
        aino::detail::blur_backdrop(b,rect,radius,blur,true);
        if (actual != expected) { std::puts("FAIL separable blur output differs"); return false; }
    }
    std::puts("PASS 12 blur cases pixel-identical to original interpolation");
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--bench") == 0) {
        benchmark();
        return 0;
    }
    if (!check_blend_rows()) return 3;
    if (!check_crossfade()) return 4;
    if (!check_blur()) return 5;
    int count = 0;
    for (float dpi : {1.f, 1.25f, 1.5f, 2.f}) {
        for (bool alpha : {false, true}) {
            for (float dy : {-40.f, -5.5f, -.375f, 0.f, .25f, .875f, 40.f, 500.f}) {
                if (!check_image(dpi, 0, dy, 1, 0, alpha)) return 1;
                ++count;
            }
            for (float zoom : {.75f, .992f, 1.f, 1.035f, 1.2f}) {
                if (!check_image(dpi, .375f, .625f, zoom, 0, alpha)) return 1;
                if (!check_image(dpi, 0, 0, zoom, 12.f, alpha)) return 1;
                count += 2;
                if (!check_image(dpi, .375f, .625f, zoom, 0, alpha, true)) return 1;
                ++count;
            }
            for (float dx : {713.f, 1200.f}) {
                if (!check_image(dpi, dx, 0.f, 1.f, 0.f, alpha)) return 1;
                if (!check_image(dpi, dx, .375f, 1.f, 0.f, alpha)) return 1;
                count += 2;
            }
        }
    }
    aino::Ui ui;
    int frames = 0;
    ui.impl->request_repaint = [&] { ++frames; };
    ui.begin_frame(100, 100, 1.f / 60, 1.f);
    if (ui.request_next_frame() || !ui.request_animation_frame() || frames != 1) return 2;
    ui.end_frame();
    std::printf("PASS %d image cases and animation scheduling\n", count);
    if (!(argc == 2 && std::strcmp(argv[1], "--check-only") == 0)) benchmark();
}
