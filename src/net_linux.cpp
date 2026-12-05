#include "platform.h"
#include "text.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cerrno>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <curl/curl.h>
#include <jpeglib.h>
#include <png.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
namespace jy {
namespace http_detail {
bool valid_request(const HttpReq&, std::string&);
void add_header(Resp&, std::string_view);
bool finish_headers(Resp&);
bool redirect_status(int);
bool redirect_request(HttpReq&, const Resp&, std::string&);
bool cancelled();
}
namespace {
struct CurlThread {
    CURL* handle = nullptr;
    CURLM* multi = nullptr;
    CurlThread() {
        struct Global { Global() { curl_global_init(CURL_GLOBAL_DEFAULT); } ~Global() { curl_global_cleanup(); } };
        static Global global;
        handle = curl_easy_init();
        multi = curl_multi_init();
    }
    ~CurlThread() { if (handle) curl_easy_cleanup(handle); if (multi) curl_multi_cleanup(multi); }
};
struct Sink { std::vector<uint8_t>& body; size_t cap; bool is_probe; bool truncated = false; };
size_t write_cb(char* data, size_t size, size_t count, void* user) {
    auto& sink = *static_cast<Sink*>(user);
    if (size && count > SIZE_MAX / size) return 0;
    const size_t bytes = size * count, remaining = sink.cap - sink.body.size();
    if (bytes > remaining) {
        sink.truncated = true;
        if (sink.is_probe) sink.body.insert(sink.body.end(), data, data + remaining);
        return 0; // Prefix probes retain the cap even when the first chunk exceeds it.
    }
    sink.body.insert(sink.body.end(), data, data + bytes);
    return bytes;
}
int fetch_progress(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return http_detail::cancelled() ? 1 : 0; }
Resp fetch(const std::string& url, std::vector<uint8_t>& bytes, int timeout, const std::string& ref, size_t cap, bool probe = false) {
    bytes.clear();
    Resp response;
    if (http_detail::cancelled()) { response.err = "Request cancelled"; return response; }
    if (!is_safe_http_url(url) || (!ref.empty() && !is_safe_http_url(ref))) { response.err = "Unsafe URL/Referer"; return response; }
    thread_local CurlThread curl;
    CURL* h = curl.handle;
    if (!h) { response.err = "curl initialization failed"; return response; }
    curl_easy_reset(h); // Resets options while retaining DNS, TLS and connection caches.
    Sink sink{bytes, cap, probe};
    curl_slist headers{const_cast<char*>("Accept-Language: zh-CN,zh;q=0.9"), nullptr};
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, &headers);
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_USERAGENT, "Mozilla/5.0 (X11; Linux x86_64) Chrome/120.0.0.0 Safari/537.36");
    curl_easy_setopt(h, CURLOPT_REFERER, ref.empty() ? nullptr : ref.c_str());
    curl_easy_setopt(h, CURLOPT_RANGE, probe ? "0-2047" : nullptr);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 5L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, url.find(':') == 5 ? "https" : "http,https");
#else
    curl_easy_setopt(h, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS, url.find(':') == 5 ? CURLPROTO_HTTPS : CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, long(std::max(1, timeout)));
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, long(std::max(1, timeout)));
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, fetch_progress);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
    const auto code = curl_easy_perform(h);
    long status = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    response.status = int(status);
    if (code != CURLE_OK && !(probe && sink.truncated && code == CURLE_WRITE_ERROR)) {
        response.err = sink.truncated ? "Response exceeds byte limit" : curl_easy_strerror(code);
        bytes.clear();
    } else if (status < 200 || status >= 300) response.err = "HTTP " + std::to_string(status);
    return response;
}
struct StreamSink {
    const HttpReq& req;
    Resp response;
    const std::function<bool(const Resp&)>& headers;
    const std::function<bool(const uint8_t*, size_t)>& chunk;
    size_t total = 0;
    bool redirect = false;
    bool headers_done = false;
};
size_t stream_header(char* data, size_t size, size_t count, void* user) {
    auto& s = *static_cast<StreamSink*>(user);
    if (size && count > SIZE_MAX / size) return 0;
    const size_t bytes = size * count;
    const std::string_view line(data, bytes);
    if (s.headers_done) return bytes; // HTTP trailers are not a second response/header callback.
    if (line.substr(0, 5) == "HTTP/") {
        s.response = {}; s.response.final_url = s.req.url;
        const auto space = line.find(' ');
        if (space == line.npos || std::from_chars(line.data() + space + 1, line.data() + line.size(), s.response.status).ec != std::errc()) {
            s.response.err = "Invalid HTTP response"; return 0;
        }
    } else if (line == "\r\n" || line == "\n") {
        if (s.response.status < 200) return bytes;
        if (!http_detail::finish_headers(s.response)) return 0;
        s.headers_done = true;
        if (s.req.follow_redirects && http_detail::redirect_status(s.response.status)) { s.redirect = true; return 0; }
        if (s.headers && !s.headers(s.response)) { s.response.err = "Request cancelled"; return 0; }
        if (s.req.method != "HEAD" && s.response.status != 204 && s.response.status != 304 &&
            !(s.req.decode_gzip && !s.response.header("Content-Encoding").empty()) &&
            s.response.content_length >= 0 && uint64_t(s.response.content_length) > s.req.max_bytes) {
            s.response.err = "Response exceeds byte limit"; return 0;
        }
    } else http_detail::add_header(s.response, line);
    return bytes;
}
size_t stream_write(char* data, size_t size, size_t count, void* user) {
    auto& s = *static_cast<StreamSink*>(user);
    if (size && count > SIZE_MAX / size) return 0;
    const size_t bytes = size * count;
    if (bytes > s.req.max_bytes - s.total) { s.response.err = "Response exceeds byte limit"; return 0; }
    s.total += bytes;
    if (http_detail::cancelled() || (s.chunk && !s.chunk(reinterpret_cast<const uint8_t*>(data), bytes))) { s.response.err = "Request cancelled"; return 0; }
    return bytes;
}
Resp stream_request(HttpReq input, const std::function<bool(const Resp&)>& headers,
                    const std::function<bool(const uint8_t*, size_t)>& chunk) {
    Resp response;
    response.final_url = input.url;
    if (!http_detail::valid_request(input, response.err)) return response;
    thread_local CurlThread curl;
    if (!curl.handle || !curl.multi) { response.err = "curl initialization failed"; return response; }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, input.timeout_ms));
    for (int redirects = 0; ; ++redirects) {
        StreamSink sink{input, {}, headers, chunk};
        sink.response.final_url = input.url;
        const auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (timeout <= 0 || http_detail::cancelled()) { sink.response.err = timeout <= 0 ? "Request deadline exceeded" : "Request cancelled"; return sink.response; }
        CURL* h = curl.handle;
        curl_easy_reset(h);
        struct Headers { curl_slist* list = nullptr; ~Headers() { curl_slist_free_all(list); } } list;
        HeaderList outgoing{{"Accept", "*/*"}, {"Accept-Language", "zh-CN,zh;q=0.9"},
            {"User-Agent", "Mozilla/5.0 (X11; Linux x86_64) Chrome/120.0.0.0 Safari/537.36"}};
        if (!input.decode_gzip) outgoing.emplace_back("Accept-Encoding", "identity");
        for (const auto& pair : input.headers) {
            outgoing.erase(std::remove_if(outgoing.begin(), outgoing.end(), [&](const auto& old) { return lower_ascii(old.first) == lower_ascii(pair.first); }), outgoing.end());
            outgoing.push_back(pair);
        }
        for (const auto& pair : outgoing) {
            auto* next = curl_slist_append(list.list, (pair.first + (pair.second.empty() ? ";" : ": " + pair.second)).c_str());
            if (!next) { sink.response.err = "Header allocation failed"; return sink.response; }
            list.list = next;
        }
        curl_easy_setopt(h, CURLOPT_URL, input.url.c_str());
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, list.list);
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(h, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
#else
        curl_easy_setopt(h, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, long(timeout));
        curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, long(timeout));
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        if (input.decode_gzip) curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
        else curl_easy_setopt(h, CURLOPT_HTTP_CONTENT_DECODING, 0L);
        if (!input.body.empty() || input.method == "POST" || input.method == "PUT" || input.method == "PATCH") {
            curl_easy_setopt(h, CURLOPT_POSTFIELDS, input.body.data());
            curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(input.body.size()));
        }
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, input.method.c_str());
        if (input.method == "HEAD") curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
        curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, stream_header);
        curl_easy_setopt(h, CURLOPT_HEADERDATA, &sink);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, stream_write);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
        CURLcode code = CURLE_OK;
        CURLMcode multi = curl_multi_add_handle(curl.multi, h);
        int running = 0;
        if (multi == CURLM_OK) do {
            multi = curl_multi_perform(curl.multi, &running);
            if (http_detail::cancelled()) { sink.response.err = "Request cancelled"; break; }
            if (running && multi == CURLM_OK) {
#if LIBCURL_VERSION_NUM >= 0x074200
                multi = curl_multi_poll(curl.multi, nullptr, 0, 20, nullptr);
#else
                multi = curl_multi_wait(curl.multi, nullptr, 0, 20, nullptr);
#endif
            }
        } while (running && multi == CURLM_OK);
        int queued = 0;
        while (auto* message = curl_multi_info_read(curl.multi, &queued)) if (message->msg == CURLMSG_DONE) code = message->data.result;
        curl_multi_remove_handle(curl.multi, h);
        if (multi != CURLM_OK && sink.response.err.empty()) sink.response.err = "HTTP transport failed";
        if (sink.redirect && sink.response.err.empty()) {
            if (redirects >= 8) sink.response.err = "Too many redirects";
            else if (http_detail::redirect_request(input, sink.response, sink.response.err)) continue;
        } else if (code != CURLE_OK && sink.response.err.empty()) sink.response.err = curl_easy_strerror(code);
        return sink.response;
    }
}
struct JpegState {
    jpeg_decompress_struct info{};
    jpeg_error_mgr error{};
    jmp_buf jump;
    uint8_t* pixels = nullptr;
    bool created = false;
};
void jpeg_fail(j_common_ptr info) { longjmp(static_cast<JpegState*>(info->client_data)->jump, 1); }
bool jpeg_pixels(JpegState* s, const uint8_t* bytes, size_t size, int width) { // longjmp cannot skip destructors.
    s->info.err = jpeg_std_error(&s->error);
    s->error.error_exit = jpeg_fail;
    s->info.client_data = s;
    if (setjmp(s->jump)) {
        if (s->created) jpeg_destroy_decompress(&s->info);
        return false;
    }
    s->created = true;
    jpeg_create_decompress(&s->info);
    jpeg_mem_src(&s->info, bytes, static_cast<unsigned long>(size));
    jpeg_read_header(&s->info, TRUE);
    if (!safe_image_size(s->info.image_width, s->info.image_height)) { jpeg_destroy_decompress(&s->info); return false; }
    s->info.scale_num = s->info.scale_denom = 1;
    while (width > 0 && s->info.scale_denom < 8 && s->info.image_width / (s->info.scale_denom * 2) >= unsigned(width)) s->info.scale_denom *= 2;
    s->info.out_color_space = JCS_RGB;
    jpeg_start_decompress(&s->info);
    const size_t w = s->info.output_width, h = s->info.output_height;
    if (!safe_image_size(w, h)) { jpeg_destroy_decompress(&s->info); return false; }
    s->pixels = static_cast<uint8_t*>(std::malloc(w * h * 4));
    if (!s->pixels) { jpeg_destroy_decompress(&s->info); return false; }
    JSAMPARRAY row = (*s->info.mem->alloc_sarray)(reinterpret_cast<j_common_ptr>(&s->info), JPOOL_IMAGE, JDIMENSION(w * 3), 1);
    while (s->info.output_scanline < h) {
        uint8_t* dst = s->pixels + size_t(s->info.output_scanline) * w * 4;
        if (jpeg_read_scanlines(&s->info, row, 1) != 1) { jpeg_destroy_decompress(&s->info); return false; }
        for (size_t x = 0; x < w; ++x) { std::memcpy(dst + x * 4, row[0] + x * 3, 3); dst[x * 4 + 3] = 255; }
    }
    jpeg_finish_decompress(&s->info);
    jpeg_destroy_decompress(&s->info);
    return true;
}
bool decode_jpeg(const std::vector<uint8_t>& bytes, int width, RawImage& out) {
    JpegState state;
    const bool ok = jpeg_pixels(&state, bytes.data(), bytes.size(), width);
    std::unique_ptr<uint8_t, decltype(&std::free)> pixels(state.pixels, &std::free);
    if (!ok) return false;
    out.w = int(state.info.output_width); out.h = int(state.info.output_height);
    out.rgba.assign(pixels.get(), pixels.get() + size_t(out.w) * out.h * 4);
    return true;
}
bool decode_png(const std::vector<uint8_t>& bytes, RawImage& out) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, bytes.data(), bytes.size())) { png_image_free(&image); return false; }
    if (!safe_image_size(image.width, image.height)) { png_image_free(&image); return false; }
    image.format = PNG_FORMAT_RGBA;
    out.w = int(image.width); out.h = int(image.height);
    out.rgba.resize(size_t(out.w) * out.h * 4);
    const bool ok = png_image_finish_read(&image, nullptr, out.rgba.data(), 0, nullptr) != 0;
    png_image_free(&image);
    return ok;
}
std::string find_exe(const std::string& name) {
    if (name.find('/') != name.npos) return access(name.c_str(), X_OK) == 0 ? name : std::string();
    const char* environment = std::getenv("PATH");
    const std::string path = environment ? environment : "";
    for (size_t start = 0; start < path.size();) {
        const auto end = path.find(':', start);
        const auto candidate = path.substr(start, end == path.npos ? end : end - start) + "/" + name;
        if (access(candidate.c_str(), X_OK) == 0) return candidate;
        if (end == path.npos) break;
        start = end + 1;
    }
    return {};
}
std::string select_player(const std::string& custom) {
    if (!custom.empty() && !find_exe(custom).empty()) return find_exe(custom);
    for (const char* name : {"vlc", "mpv", "celluloid", "smplayer"}) if (auto exe = find_exe(name); !exe.empty()) return exe;
    return {};
}
bool spawn(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) return false;
    const pid_t child = fork();
    if (child == 0) {
        close(pipefd[0]);
        if (setsid() >= 0) {
            const pid_t detached = fork();
            if (detached > 0) _exit(0);
            if (detached == 0) execvp(argv[0], argv.data());
        }
        const int error = errno;
        (void)write(pipefd[1], &error, sizeof error);
        _exit(127);
    }
    close(pipefd[1]);
    int status = 0, error = 0;
    if (child > 0) while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    ssize_t count;
    do { count = read(pipefd[0], &error, sizeof error); } while (count < 0 && errno == EINTR);
    close(pipefd[0]);
    return child > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && count == 0;
}
} // namespace
Resp http_request(const HttpReq& req) {
    std::string body;
    Resp r = stream_request(req, {}, [&](const uint8_t* data, size_t size) { body.append(reinterpret_cast<const char*>(data), size); return true; });
    if (r.err.empty()) r.body = std::move(body);
    return r;
}
int http_stream(const HttpReq& req, const std::function<bool(const Resp&)>& on_headers,
                const std::function<bool(const uint8_t*, size_t)>& on_chunk, std::string* err) {
    const auto r = stream_request(req, on_headers, on_chunk);
    if (err) *err = r.err;
    return r.status;
}
Resp http_get_text(const std::string& url, int timeout_ms, const std::string& referer) {
    std::vector<uint8_t> bytes;
    Resp response = fetch(url, bytes, timeout_ms, referer, 32u << 20);
    if (response.ok()) { response.body = decode_text_bytes(bytes); if (bytes.empty()) response.err = "Empty response"; }
    return response;
}
bool http_get_bytes(const std::string& url, std::vector<uint8_t>& out, int timeout_ms, const std::string& referer) {
    return fetch(url, out, timeout_ms, referer, 24u << 20).ok() && !out.empty();
}
int probe_url(const std::string& url, int timeout_ms, const std::string& referer) {
    std::vector<uint8_t> bytes;
    return fetch(url, bytes, timeout_ms, referer, 4096, true).ok() ? classify_probe_bytes({reinterpret_cast<const char*>(bytes.data()), bytes.size()}) : 0;
}
bool url_reachable(const std::string& url, int timeout_ms, const std::string& referer) {
    std::vector<uint8_t> bytes;
    return fetch(url, bytes, timeout_ms, referer, 2048, true).ok() && !bytes.empty();
}
bool decode_image(const std::vector<uint8_t>& bytes, int max_width, RawImage& out) {
    out = {};
    if (bytes.size() < 8) return false;
    const bool ok = bytes[0] == 0xff && bytes[1] == 0xd8 ? decode_jpeg(bytes, max_width, out) :
        bytes[0] == 0x89 && std::memcmp(bytes.data() + 1, "PNG", 3) == 0 && decode_png(bytes, out);
    if (!ok || !out.ok()) { out = {}; return false; }
    if (max_width > 0 && out.w > max_width) {
        const int height = std::max(1, int(double(out.h) * max_width / out.w));
        std::vector<uint8_t> pixels(size_t(max_width) * height * 4);
        for (int y = 0; y < height; ++y) for (int x = 0; x < max_width; ++x)
            std::memcpy(pixels.data() + (size_t(y) * max_width + x) * 4,
                        out.rgba.data() + (size_t(y * out.h / height) * out.w + x * out.w / max_width) * 4, 4);
        out = {max_width, height, std::move(pixels)};
    }
    return true;
}
std::string launch_player(const std::string& url, const std::string& custom, const std::string& referer, const std::string& subtitle) {
    if (!is_safe_player_target(url) || (!referer.empty() && !is_safe_http_url(referer))) return {};
    const auto exe = select_player(custom);
    if (exe.empty()) { spawn({"xdg-open", url}); return {}; }
    return spawn(player_arguments(exe, url, referer, subtitle)) ? player_label(exe) : std::string();
}
bool open_external(const std::string& url) { return is_safe_http_url(url) && spawn({"xdg-open", url}); }
std::string detect_player_label(const std::string& custom) { return player_label(select_player(custom)); }
std::string data_dir() {
    const char *xdg = std::getenv("XDG_DATA_HOME"), *home_dir = std::getenv("HOME");
    const std::string dir = (xdg && *xdg ? std::string(xdg) : home_dir && *home_dir ? std::string(home_dir) + "/.local/share" : "/tmp") + "/JuYing";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}
} // namespace jy
