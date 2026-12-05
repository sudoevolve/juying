#include "platform.h"
#include "text.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif !defined(__ANDROID__)
#include <iconv.h>
#endif
namespace jy {
std::string Resp::header(std::string_view name) const {
    for (const auto& h : headers) {
        if (h.first.size() != name.size()) continue;
        bool equal = true;
        for (size_t i = 0; i < name.size(); ++i)
            if (ascii_lower(static_cast<unsigned char>(h.first[i])) != ascii_lower(static_cast<unsigned char>(name[i]))) equal = false;
        if (equal) return h.second;
    }
    return {};
}
std::string base64_encode(std::string_view in) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    unsigned bits = 0, count = 0;
    for (unsigned char c : in) {
        bits = (bits << 8) | c; count += 8;
        while (count >= 6) { count -= 6; out += alphabet[(bits >> count) & 63]; }
    }
    if (count) out += alphabet[(bits << (6 - count)) & 63];
    while (out.size() % 4) out += '=';
    return out;
}
std::string base64_decode(std::string_view in) {
    std::string out;
    unsigned bits = 0, count = 0, padding = 0;
    size_t digits = 0;
    for (unsigned char c : in) {
        if (c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        if (c == '=') { if (++padding > 2) return {}; continue; }
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 :
                      c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (v < 0 || padding) return {};
        bits = (bits << 6) | unsigned(v); count += 6; ++digits;
        if (count >= 8) { count -= 8; out += char((bits >> count) & 255); }
    }
    if (digits % 4 == 1 || (padding && (digits + padding) % 4) || (count && (bits & ((1u << count) - 1)))) return {};
    return out;
}
std::string url_decode(std::string_view in) {
    auto hex = [](unsigned char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size() && hex(in[i + 1]) >= 0 && hex(in[i + 2]) >= 0) {
            out += char(hex(in[i + 1]) * 16 + hex(in[i + 2])); i += 2;
        } else out += in[i];
    }
    return out;
}
std::string join_http_url(std::string_view base, std::string_view ref) {
    if (!is_safe_http_url(base)) return {};
    std::string result;
    if (is_safe_http_url(ref)) result = std::string(ref);
    else if (ref.substr(0, 2) == "//") result = std::string(base.substr(0, base.find(':') + 1)) + std::string(ref);
    else {
        if (ref.substr(0, ref.find_first_of("/?#")).find(':') != ref.npos) return {};
        base = base.substr(0, base.find('#'));
        const size_t start = base.find("://") + 3, end = base.find_first_of("/?", start);
        const std::string authority(base.substr(0, end));
        if (ref.empty() || ref.front() == '#') result = std::string(base) + std::string(ref);
        else if (ref.front() == '?') result = std::string(base.substr(0, base.find('?'))) + std::string(ref);
        else if (ref.front() == '/') result = authority + std::string(ref);
        else {
            const std::string path = end == base.npos || base[end] == '?' ? "/" : std::string(base.substr(end, base.find('?') - end));
            result = authority + path.substr(0, path.find_last_of('/') + 1) + std::string(ref);
        }
    }
    if (!is_safe_http_url(result)) return {};
    const auto start = result.find('/', result.find("://") + 3), suffix = result.find_first_of("?#", result.find("://") + 3);
    if (start == result.npos || (suffix != result.npos && suffix < start)) return result;
    std::string input = result.substr(start, suffix == result.npos ? suffix : suffix - start), path;
    while (!input.empty()) { // RFC 3986 remove_dot_segments, without touching signed query bytes.
        if (input.compare(0, 3, "../") == 0) input.erase(0, 3);
        else if (input.compare(0, 2, "./") == 0) input.erase(0, 2);
        else if (input.compare(0, 3, "/./") == 0 || input == "/.") input.replace(0, 3, "/");
        else if (input.compare(0, 4, "/../") == 0 || input == "/..") {
            input.replace(0, 4, "/");
            path.erase(path.find_last_of('/') == path.npos ? 0 : path.find_last_of('/'));
        } else if (input == "." || input == "..") input.clear();
        else {
            const auto next = input.find('/', input.front() == '/' ? 1 : 0);
            path += input.substr(0, next);
            input.erase(0, next == input.npos ? input.size() : next);
        }
    }
    return result.substr(0, start) + path + (suffix == result.npos ? "" : result.substr(suffix));
}
// Private transport helpers; kept here so all backends use the same validation and redirect rules.
namespace http_detail {
bool token(std::string_view text) {
    if (text.empty()) return false;
    for (unsigned char c : text)
        if (!(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') && std::string_view("!#$%&'*+-.^_`|~").find(char(c)) == std::string_view::npos) return false;
    return true;
}
std::string origin(std::string_view url) {
    if (!is_safe_http_url(url)) return {};
    const auto scheme = url.find(':');
    const auto end = url.find_first_of("/?#", scheme + 3);
    std::string host = lower_ascii(std::string(url.substr(scheme + 3, end == url.npos ? end : end - scheme - 3)));
    if (host.find('@') != host.npos || host.find('%') != host.npos) return {};
    const auto colon = host.front() == '[' ? host.find(':', host.find(']')) : host.find(':');
    unsigned port = scheme == 5 ? 443 : 80;
    if (colon != host.npos) {
        auto p = std::string_view(host).substr(colon + 1);
        const auto parsed = std::from_chars(p.data(), p.data() + p.size(), port);
        if (parsed.ec != std::errc() || parsed.ptr != p.data() + p.size() || port == 0 || port > 65535) return {};
        host.resize(colon);
    }
    if (host.empty()) return {};
    return lower_ascii(std::string(url.substr(0, scheme))) + "://" + host + ":" + std::to_string(port);
}
bool valid_request(const HttpReq& req, std::string& err) {
    if (origin(req.url).empty() || !token(req.method)) { err = "Unsafe URL/method"; return false; }
    for (const auto& h : req.headers) {
        const auto name = lower_ascii(h.first);
        if (!token(h.first) || name == "host" || name == "connection" || name == "transfer-encoding" || name == "content-length") { err = "Invalid request header"; return false; }
        for (unsigned char c : h.second) if ((c < 32 && c != '\t') || c == 127) { err = "Invalid request header"; return false; }
    }
    return true;
}
void add_header(Resp& r, std::string_view line) {
    const auto colon = line.find(':');
    if (colon == line.npos || !token(line.substr(0, colon))) return;
    auto value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
    for (unsigned char c : value) if ((c < 32 && c != '\t') || c == 127) { r.err = "Invalid response header"; return; }
    r.headers.emplace_back(line.substr(0, colon), value);
}
bool finish_headers(Resp& r) {
    r.location = r.header("Location"); r.content_type = r.header("Content-Type");
    for (const auto& h : r.headers) if (lower_ascii(h.first) == "content-length") {
        int64_t value = -1;
        const auto parsed = std::from_chars(h.second.data(), h.second.data() + h.second.size(), value);
        if (parsed.ec != std::errc() || parsed.ptr != h.second.data() + h.second.size() || value < 0 || (r.content_length >= 0 && value != r.content_length)) r.err = "Invalid Content-Length";
        else r.content_length = value;
    }
    const std::string content_range = r.header("Content-Range");
    if (!content_range.empty()) {
        const std::string_view range(content_range);
        auto number = [](std::string_view s, uint64_t& value) {
            const auto parsed = std::from_chars(s.data(), s.data() + s.size(), value);
            return !s.empty() && parsed.ec == std::errc() && parsed.ptr == s.data() + s.size() && value <= INT64_MAX;
        };
        uint64_t first = 0, last = 0, total = 0;
        const auto dash = range.find('-'), slash = range.find('/');
        const bool valid = range.substr(0, 8) == "bytes */" ? number(range.substr(8), total) :
            range.substr(0, 6) == "bytes " && dash != range.npos && slash != range.npos && dash < slash &&
            number(range.substr(6, dash - 6), first) && number(range.substr(dash + 1, slash - dash - 1), last) && first <= last &&
            (range.substr(slash + 1) == "*" || (number(range.substr(slash + 1), total) && last < total)) &&
            (r.content_length < 0 || uint64_t(r.content_length) == last - first + 1);
        if (!valid) r.err = "Invalid Content-Range";
    }
    return r.err.empty();
}
bool redirect_status(int status) { return status == 301 || status == 302 || status == 303 || status == 307 || status == 308; }
void strip_credentials(HeaderList& headers) {
    headers.erase(std::remove_if(headers.begin(), headers.end(), [](const auto& h) {
        const auto name = lower_ascii(h.first); return name == "authorization" || name == "cookie";
    }), headers.end());
}
bool redirect_request(HttpReq& req, const Resp& r, std::string& err) {
    const auto next = join_http_url(req.url, r.location), before = origin(req.url), after = origin(next);
    if (r.location.empty() || after.empty() || (before.compare(0, 6, "https:") == 0 && after.compare(0, 6, "https:") != 0)) { err = "Unsafe redirect"; return false; }
    if (before != after) strip_credentials(req.headers);
    if ((r.status == 303 && req.method != "HEAD") || ((r.status == 301 || r.status == 302) && req.method == "POST")) {
        req.method = "GET"; req.body.clear();
        req.headers.erase(std::remove_if(req.headers.begin(), req.headers.end(), [](const auto& h) { return lower_ascii(h.first) == "content-type"; }), req.headers.end());
    }
    req.url = next;
    return true;
}
// Shutdown and proxy stop both cancel blocked upstream I/O immediately.
std::atomic<bool> global_cancel{false};
thread_local const std::atomic<bool>* cancel_flag = nullptr;
struct CancelAction { const std::atomic<bool>* flag; std::function<void()> action; };
std::mutex cancel_mutex;
std::map<std::thread::id, CancelAction> cancel_actions;
void set_cancel_scope(const std::atomic<bool>* flag) { cancel_flag = flag; }
bool cancelled() { return global_cancel.load() || (cancel_flag && cancel_flag->load()); }
void set_cancel_action(std::function<void()> action) {
    std::lock_guard<std::mutex> lock(cancel_mutex);
    if (cancelled()) action();
    else cancel_actions[std::this_thread::get_id()] = {cancel_flag, std::move(action)};
}
void clear_cancel_action() { std::lock_guard<std::mutex> lock(cancel_mutex); cancel_actions.erase(std::this_thread::get_id()); }
void cancel_scope(const std::atomic<bool>* flag) {
    std::lock_guard<std::mutex> lock(cancel_mutex);
    for (auto& item : cancel_actions) if (item.second.flag == flag) item.second.action();
}
void cancel_all() {
    std::lock_guard<std::mutex> lock(cancel_mutex);
    for (auto& item : cancel_actions) item.second.action();
}
} // namespace http_detail
void platform_set_io_cancelled(bool cancelled) {
    http_detail::global_cancel.store(cancelled);
    if (cancelled) http_detail::cancel_all();
}
bool platform_io_cancelled() { return http_detail::global_cancel.load(); }
bool is_safe_http_url(std::string_view url) {
    const auto colon = url.find(':');
    if (colon != 4 && colon != 5) return false;
    for (size_t i = 0; i < colon; ++i) if ((url[i] | 32) != "https"[i]) return false;
    if (url.substr(colon, 3) != "://") return false;
    const auto end = url.find_first_of("/?#", colon + 3);
    const auto host = url.substr(colon + 3, end == url.npos ? end : end - colon - 3);
    if (host.empty() || host.find(' ') != host.npos) return false;
    for (unsigned char c : url) if (c < 32 || c == 127 || c == '"' || c == '\'' || c == '\\') return false;
    return true;
}
bool is_safe_player_target(const std::string& target) {
    if (is_safe_http_url(target)) return true;
    for (unsigned char c : target) if (c < 32 || c == 127 || c == '"' || c == '\'') return false;
    std::error_code ec;
    const auto path = std::filesystem::canonical(std::filesystem::u8path(target), ec);
    if (ec || path.extension() != ".m3u8" || !std::filesystem::is_regular_file(path, ec)) return false;
    const auto root = std::filesystem::canonical(std::filesystem::u8path(data_dir()), ec);
    if (ec) return false;
    auto p = path.begin();
    for (const auto& part : root) if (p == path.end() || *p++ != part) return false;
    return p != path.end(); // Compare canonical path components, including symlink targets.
}
bool safe_image_size(uint64_t w, uint64_t h) {
    return w && h && w <= 16384 && h <= 16384 && w * h <= 32u * 1024 * 1024;
}
int classify_probe_bytes(std::string_view bytes) {
    if (bytes.empty()) return 0;
    const std::string low = lower_ascii(std::string(bytes.substr(0, 512)));
    const auto first = low.find_first_not_of("\xEF\xBB\xBF\r\n\t ");
    if ((first != low.npos && low.compare(first, 7, "#extm3u") == 0) || low.find("#extinf") != low.npos) return 1;
    if ((first != low.npos && low[first] == '<') || low.find("<head") != low.npos || low.find("<meta") != low.npos) return 2;
    if ((bytes.size() >= 12 && bytes.substr(4, 4) == "ftyp") || bytes.substr(0, 3) == "FLV" ||
        static_cast<unsigned char>(bytes[0]) == 0x47 || bytes.substr(0, 4) == "\x1A\x45\xDF\xA3") return 1;
    return 2;
}
std::string url_encode(const std::string& s) { return url_percent_encode(s, true); }
std::string player_label(const std::string& executable) {
    if (executable.empty()) return {};
    std::string name = lower_ascii(executable.substr(executable.find_last_of("/\\") + 1));
    if (ends_with(name, ".exe")) name.resize(name.size() - 4);
    if (name == "vlc") return "VLC";
    if (name == "mpv") return "mpv";
    if (name == "iina" || name == "iina-cli") return "IINA";
    if (name == "mpvnet" || name == "mpv.net") return "mpv.net";
    if (name == "potplayermini" || name == "potplayermini64" || name == "potplayer") return "PotPlayer";
    if (name == "celluloid") return "Celluloid";
    if (name == "smplayer") return "SMPlayer";
    return "外部播放器";
}
std::vector<std::string> player_arguments(const std::string& executable, const std::string& url,
                                          const std::string& referer, const std::string& subtitle) {
    std::vector<std::string> args{executable};
    const std::string label = player_label(executable);
    const bool vlc = label == "VLC", celluloid = label == "Celluloid";
    const bool mpv = label == "mpv" || label == "mpv.net" || label == "IINA" || celluloid;
    const bool has_subtitle = !subtitle.empty() && subtitle.front() != '-' &&
        std::none_of(subtitle.begin(), subtitle.end(), [](unsigned char c) { return c < 32 || c == 127; });
    if (vlc) args.push_back("--no-video-title-show");
    if (vlc || mpv) {
        const std::string prefix = celluloid ? "--mpv-" : "--";
        args.push_back(prefix + (vlc ? "rate=" : "speed=") + std::to_string(playback_speed()));
        if (!referer.empty()) args.push_back(prefix + (vlc ? "http-referrer=" : "referrer=") + referer);
        if (has_subtitle) args.push_back(prefix + "sub-file=" + subtitle);
        args.push_back("--");
    } else if (label == "PotPlayer") {
        if (!referer.empty()) args.push_back("/referer=" + referer);
        if (has_subtitle) args.push_back("/sub=" + subtitle);
    }
    args.push_back(url);
    return args;
}
#ifndef __ANDROID__
void platform_init(void*) {}
std::string decode_text_bytes(const std::vector<uint8_t>& bytes) {
    std::string body(bytes.begin(), bytes.end());
    if (body.empty() || valid_utf8(body)) return body;
#ifdef _WIN32
    const int count = MultiByteToWideChar(936, 0, body.data(), int(body.size()), nullptr, 0);
    std::wstring wide(size_t(count), L'\0');
    if (!count || !MultiByteToWideChar(936, 0, body.data(), int(body.size()), wide.data(), count)) return body;
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), count, nullptr, 0, nullptr, nullptr);
    std::string result(size_t(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), count, result.data(), size, nullptr, nullptr);
#else
    iconv_t converter = iconv_open("UTF-8", "GB18030");
    if (converter == (iconv_t)-1) return body;
    std::string result(body.size() * 4 + 16, '\0');
    char *in = body.data(), *out = result.data();
    size_t left = body.size(), room = result.size();
    while (left) {
        if (iconv(converter, &in, &left, &out, &room) != size_t(-1)) break;
        *out++ = '?'; --room; ++in; --left;
    }
    iconv_close(converter);
    result.resize(result.size() - room);
#endif
    return result;
}
#endif
#ifndef _WIN32
bool set_clipboard(const std::string&) { return false; }
std::string get_clipboard() { return {}; }
bool window_enable_frameless() { return false; }
bool window_is_frameless() { return false; }
void window_set_drag_region(float, float, const std::vector<DragExcludeRect>&) {}
void window_minimize() {}
void window_toggle_maximize() {}
bool window_is_maximized() { return false; }
void window_close_native() {}
void window_hide_native() {}
std::string pick_ui_font(bool) { return {}; }
#endif
} // namespace jy
