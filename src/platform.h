#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
namespace jy {
struct RawImage {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba; // Straight RGBA8, not premultiplied.
    bool ok() const { return w > 0 && h > 0 && rgba.size() == size_t(w) * size_t(h) * 4u; }
};
using HeaderList = std::vector<std::pair<std::string, std::string>>;
struct HttpReq {
    std::string method = "GET"; // GET, POST, HEAD, PROPFIND
    std::string url;
    HeaderList headers;
    std::string body;
    int timeout_ms = 15000;
    bool follow_redirects = true;
    bool decode_gzip = true;
    size_t max_bytes = 32u * 1024u * 1024u;
};
struct Resp {
    int status = 0;
    std::string body, err; // http_get_text normalizes UTF-8; http_request returns raw bytes.
    std::string final_url, location, content_type;
    int64_t content_length = -1;
    HeaderList headers;
    bool ok() const { return err.empty() && status >= 200 && status < 300; }
    std::string header(std::string_view name) const;
};
Resp http_request(const HttpReq& req);
// Stream HTTP response without buffering full body in RAM. Return false from callbacks to abort.
int http_stream(const HttpReq& req,
                const std::function<bool(const Resp&)>& on_headers,
                const std::function<bool(const uint8_t*, size_t)>& on_chunk,
                std::string* err = nullptr);
Resp http_get_text(const std::string& url, int timeout_ms = 15000, const std::string& referer = std::string());
bool http_get_bytes(const std::string& url, std::vector<uint8_t>& out, int timeout_ms = 20000,
                    const std::string& referer = std::string());
int probe_url(const std::string& url, int timeout_ms = 9000, const std::string& referer = std::string());
bool url_reachable(const std::string& url, int timeout_ms = 6000, const std::string& referer = std::string());
struct Stream {
    std::string url, raw_url, referer; // Resolved/local URL, original URL, HTTP Referer.
    int kind = 0, ads_removed = 0; // kind: 0 unavailable, 1 media, 2 HTML/unknown.
    double ads_seconds = 0.0;
    std::string ad_evidence;
    // Remote media/segment metadata, before local ad-filter playlist rewriting.
    int width = 0, height = 0;
    uint64_t bitrate_bps = 0;
    std::string sample_url;
    double sample_seconds = 0;
    bool ok() const { return kind == 1 && !url.empty(); }
};
struct StreamQuality {
    bool playable = false, bitrate_estimated = false;
    int width = 0, height = 0, latency_ms = -1;
    uint64_t bitrate_bps = 0, speed_bps = 0, sampled_bytes = 0;
    std::string note;
};
StreamQuality measure_stream_quality(const Stream& stream, int timeout_ms = 3500);
void set_ad_filter_enabled(bool on);
bool ad_filter_enabled();
void set_playback_speed(float speed);
float playback_speed();
struct M3u8FilterResult {
    std::string text;
    int removed_segments = 0;
    double removed_seconds = 0.0;
    std::string reason, evidence;
};
M3u8FilterResult filter_m3u8_playlist(const std::string& body, const std::string& base_url,
                                      const std::string& source_key = std::string());
Stream resolve_stream(const std::string& url, const std::string& referer = std::string(),
                      int timeout_ms = 9000, const std::string& source_key = std::string());
bool decode_image(const std::vector<uint8_t>& bytes, int max_width, RawImage& out);
std::string launch_player(const std::string& url, const std::string& custom_player,
                          const std::string& referer = std::string(),
                          const std::string& subtitle = std::string());
bool open_external(const std::string& url);
std::string data_dir();
std::string url_encode(const std::string& s);
void platform_init(void* android_app);
void platform_set_io_cancelled(bool cancelled);
bool platform_io_cancelled();
bool set_clipboard(const std::string& text);
std::string get_clipboard();
struct DragExcludeRect {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
};
bool window_enable_frameless();
bool window_is_frameless();
void window_set_drag_region(float bar_h, float dpi_scale, const std::vector<DragExcludeRect>& excludes);
void window_minimize();
void window_toggle_maximize();
bool window_is_maximized();
void window_close_native();
void window_hide_native();
std::string pick_ui_font(bool serif);
std::string detect_player_label(const std::string& custom_player);
bool is_safe_http_url(std::string_view url);
bool is_safe_player_target(const std::string& target);
bool safe_image_size(uint64_t w, uint64_t h);
int classify_probe_bytes(std::string_view bytes);
std::string decode_text_bytes(const std::vector<uint8_t>& bytes);
std::string base64_encode(std::string_view in);
std::string base64_decode(std::string_view in);
std::string url_decode(std::string_view in);
std::string join_http_url(std::string_view base, std::string_view ref);
std::string player_label(const std::string& executable);
std::vector<std::string> player_arguments(const std::string& executable, const std::string& url,
                                          const std::string& referer,
                                          const std::string& subtitle = std::string());
} // namespace jy
