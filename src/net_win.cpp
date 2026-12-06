#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <winhttp.h>
#include <wincodec.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <mutex>
#include "platform.h"
#include "text.h"
namespace jy {
namespace http_detail {
bool valid_request(const HttpReq&, std::string&);
void add_header(Resp&, std::string_view);
bool finish_headers(Resp&);
bool redirect_status(int);
bool redirect_request(HttpReq&, const Resp&, std::string&);
bool cancelled();
void set_cancel_action(std::function<void()>);
void clear_cancel_action();
}
namespace {
std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    std::wstring result(size_t(n), L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), result.data(), n);
    return result;
}
std::string narrow(const std::wstring& s) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size_t(n), '\0');
    if (n) WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), result.data(), n, nullptr, nullptr);
    return result;
}
struct HttpHandle {
    HINTERNET h = nullptr;
    ~HttpHandle() { if (h) WinHttpCloseHandle(h); }
};
HINTERNET http_session(bool asynchronous = true) {
    struct Session : HttpHandle {
        explicit Session(bool async) {
            h = WinHttpOpen(L"JuYing/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, async ? WINHTTP_FLAG_ASYNC : 0);
            if (!h) h = WinHttpOpen(L"JuYing/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, async ? WINHTTP_FLAG_ASYNC : 0);
        }
    };
    static Session async_session(true);
    return async_session.h;
}
struct AsyncRequest {
    std::atomic<HINTERNET> h;
    std::mutex mutex;
    std::condition_variable changed;
    DWORD event = 0, bytes = 0;
    bool failed = false, closed = false, callback_set = false;
    uint8_t buffer[65536];
    explicit AsyncRequest(HINTERNET handle) : h(handle) {
        if (!handle) return;
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(this);
        if (WinHttpSetOption(handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof context))
            callback_set = WinHttpSetStatusCallback(handle, callback, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0) != WINHTTP_INVALID_STATUS_CALLBACK;
    }
    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD status, void*, DWORD length) {
        if (!context) return;
        auto& self = *reinterpret_cast<AsyncRequest*>(context);
        std::lock_guard<std::mutex> lock(self.mutex);
        if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) self.failed = true;
        else if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) self.closed = true;
        else if (status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE || status == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE || status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) {
            self.event = status; self.bytes = length;
        }
        self.changed.notify_all();
    }
    bool wait(DWORD expected, bool initiated, std::chrono::steady_clock::time_point deadline) {
        if (!initiated && GetLastError() != ERROR_IO_PENDING) return false;
        std::unique_lock<std::mutex> lock(mutex);
        const bool notified = changed.wait_until(lock, deadline, [&] { return failed || closed || event == expected; });
        const bool ok = notified && !failed && !closed && event == expected;
        event = 0;
        return ok;
    }
    void close() { if (auto value = h.exchange(nullptr)) WinHttpCloseHandle(value); }
    ~AsyncRequest() {
        http_detail::clear_cancel_action(); close();
        if (callback_set) { std::unique_lock<std::mutex> lock(mutex); changed.wait(lock, [&] { return closed; }); }
    }
};
Resp stream_request(HttpReq input, const std::function<bool(const Resp&)>& on_headers,
                    const std::function<bool(const uint8_t*, size_t)>& on_chunk) {
    Resp r;
    r.final_url = input.url;
    if (!http_detail::valid_request(input, r.err)) return r;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, input.timeout_ms));
    auto remaining = [&]() { return int(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count())); };
    for (int redirects = 0; ; ++redirects) {
        r = {}; r.final_url = input.url;
        if (http_detail::cancelled()) { r.err = "Request cancelled"; return r; }
        const int timeout = remaining();
        if (!timeout) { r.err = "Request deadline exceeded"; return r; }
        const auto url = widen(url_percent_encode(input.url, false));
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof parts;
        parts.dwSchemeLength = parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
        if (!WinHttpCrackUrl(url.c_str(), DWORD(url.size()), 0, &parts)) { r.err = "Invalid URL"; return r; }
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
        path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        if (const auto hash = path.find(L'#'); hash != path.npos) path.resize(hash);
        if (path.empty()) path = L"/";
        HttpHandle connection{WinHttpConnect(http_session(true), host.c_str(), parts.nPort, 0)};
        if (!connection.h) { r.err = "Connection failed"; return r; }
        AsyncRequest request{WinHttpOpenRequest(connection.h, widen(input.method).c_str(), path.c_str(), nullptr, nullptr, nullptr,
                                                parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)};
        if (!request.h || !request.callback_set) { r.err = "Request creation failed"; return r; }
        http_detail::set_cancel_action([&request] { request.close(); });
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(request.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy) ||
            !WinHttpSetTimeouts(request.h, timeout, timeout, timeout, timeout)) { r.err = "Request options failed"; return r; }
        if (input.decode_gzip) {
            DWORD flags = WINHTTP_DECOMPRESSION_FLAG_ALL;
            if (!WinHttpSetOption(request.h, WINHTTP_OPTION_DECOMPRESSION, &flags, sizeof flags)) { r.err = "Decompression option failed"; return r; }
        }
        HeaderList headers{{"Accept", "*/*"}, {"Accept-Language", "zh-CN,zh;q=0.9"},
            {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/120.0.0.0 Safari/537.36"}};
        if (!input.decode_gzip) headers.emplace_back("Accept-Encoding", "identity");
        headers.insert(headers.end(), input.headers.begin(), input.headers.end());
        for (const auto& header : headers) {
            const auto line = widen(header.first + ": " + header.second);
            if (!WinHttpAddRequestHeaders(request.h, line.c_str(), DWORD(line.size()), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
                r.err = "Request header failed"; return r;
            }
        }
        if (input.body.size() > MAXDWORD) { r.err = "Request body exceeds byte limit"; return r; }
        if (!request.wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE,
                WinHttpSendRequest(request.h, nullptr, 0, input.body.empty() ? nullptr : input.body.data(), DWORD(input.body.size()), DWORD(input.body.size()), reinterpret_cast<DWORD_PTR>(&request)), deadline) ||
            !request.wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, WinHttpReceiveResponse(request.h, nullptr), deadline)) {
            r.err = http_detail::cancelled() ? "Request cancelled" : remaining() ? "HTTP transport failed" : "Request deadline exceeded"; return r;
        }
        DWORD status = 0, length = sizeof status;
        if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &length, nullptr)) { r.err = "Invalid HTTP response"; return r; }
        r.status = int(status);
        length = 0;
        WinHttpQueryHeaders(request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, nullptr, &length, nullptr);
        if (!length || length > (1u << 20)) { r.err = "Invalid response headers"; return r; }
        std::wstring raw(length / sizeof(wchar_t), L'\0');
        if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, raw.data(), &length, nullptr)) { r.err = "Invalid response headers"; return r; }
        raw.resize(length / sizeof(wchar_t));
        const auto text = narrow(raw);
        for (size_t start = 0, end; (end = text.find('\n', start)) != text.npos; start = end + 1)
            http_detail::add_header(r, std::string_view(text).substr(start, end - start));
        if (!http_detail::finish_headers(r)) return r;
        if (input.follow_redirects && http_detail::redirect_status(r.status)) {
            if (redirects >= 8) { r.err = "Too many redirects"; return r; }
            if (!http_detail::redirect_request(input, r, r.err)) return r;
            continue;
        }
        if (on_headers && !on_headers(r)) { r.err = "Request cancelled"; return r; }
        if (input.method == "HEAD" || r.status == 204 || r.status == 304) return r;
        const bool encoded = input.decode_gzip && !r.header("Content-Encoding").empty();
        if (!encoded && r.content_length >= 0 && uint64_t(r.content_length) > input.max_bytes) { r.err = "Response exceeds byte limit"; return r; }
        size_t total = 0;
        for (;;) {
            const int left = remaining();
            if (!left || http_detail::cancelled()) { r.err = left ? "Request cancelled" : "Request deadline exceeded"; return r; }
            WinHttpSetTimeouts(request.h, left, left, left, left);
            if (!request.wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE, WinHttpReadData(request.h, request.buffer, sizeof request.buffer, nullptr), deadline)) { r.err = "Response read failed"; return r; }
            const DWORD got = request.bytes;
            if (!got) break;
            if (got > input.max_bytes - total) { r.err = "Response exceeds byte limit"; return r; }
            total += got;
            if (on_chunk && !on_chunk(request.buffer, got)) { r.err = "Request cancelled"; return r; }
        }
        if (!encoded && r.content_length >= 0 && uint64_t(r.content_length) != total) r.err = "Truncated response";
        return r;
    }
}
std::string select_player(const std::string& custom) {
    auto exists = [](const std::string& path) {
        std::error_code ec;
        return std::filesystem::is_regular_file(std::filesystem::u8path(path), ec);
    };
    if (!custom.empty() && exists(custom)) return custom;
    for (const char* path : {"C:/Program Files/DAUM/PotPlayer/PotPlayerMini64.exe",
         "C:/Program Files (x86)/DAUM/PotPlayer/PotPlayerMini.exe", "C:/Program Files/VideoLAN/VLC/vlc.exe",
         "C:/Program Files (x86)/VideoLAN/VLC/vlc.exe", "C:/Program Files/mpv/mpv.exe", "C:/Program Files/mpv.net/mpvnet.exe"})
        if (exists(path)) return path;
    return {};
}
std::wstring quote_arg(const std::wstring& arg) { // Inverse of CommandLineToArgvW.
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(slashes * (c == L'"' ? 2 : 1), L'\\');
        if (c == L'"') result += L'\\';
        result += c;
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}
template<class T> struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T* operator->() const { return p; }
};
struct WicContext {
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    WicContext() {
        if (SUCCEEDED(com) || com == RPC_E_CHANGED_MODE)
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    }
    ~WicContext() { if (factory) factory->Release(); if (SUCCEEDED(com)) CoUninitialize(); }
};
} // namespace
Resp http_request(const HttpReq& req) {
    std::string body;
    Resp r = stream_request(req, {}, [&](const uint8_t* bytes, size_t count) { body.append(reinterpret_cast<const char*>(bytes), count); return true; });
    if (r.err.empty()) r.body = std::move(body);
    return r;
}
int http_stream(const HttpReq& req, const std::function<bool(const Resp&)>& on_headers,
                const std::function<bool(const uint8_t*, size_t)>& on_chunk, std::string* err) {
    const auto r = stream_request(req, on_headers, on_chunk);
    if (err) *err = r.err;
    return r.status;
}
bool http_fetch_cancellable(const std::string& url, std::vector<uint8_t>& body, int timeout, int& status,
                            std::string& err, const std::string& referer, size_t cap = 32u << 20, bool probe = false) {
    body.clear(); status = 0; err.clear();
    if (!is_safe_http_url(url) || (!referer.empty() && !is_safe_http_url(referer))) { err = "Unsafe URL/Referer"; return false; }
    HttpReq req; req.url = url; req.timeout_ms = timeout; req.decode_gzip = true; req.follow_redirects = true;
    req.max_bytes = probe ? (32u << 20) : cap;
    if (!referer.empty()) req.headers.emplace_back("Referer", referer);
    if (probe) req.headers.emplace_back("Range", "bytes=0-2047");
    bool capped = false;
    Resp r = stream_request(req, {}, [&](const uint8_t* data, size_t n) {
        if (probe) {
            const size_t take = std::min(n, cap - body.size());
            if (take) body.insert(body.end(), data, data + take);
            if (body.size() >= cap) { capped = true; return false; }
            return true;
        }
        body.insert(body.end(), data, data + n);
        return true;
    });
    status = r.status;
    if (capped && status >= 200 && status < 400) return true;
    if (!r.err.empty()) { err = r.err; body.clear(); return false; }
    return true;
}
Resp http_get_text(const std::string& url, int timeout_ms, const std::string& referer) {
    Resp r;
    std::vector<uint8_t> bytes;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (http_detail::cancelled()) { r.err = "Request cancelled"; return r; }
        if (http_fetch_cancellable(url, bytes, timeout_ms, r.status, r.err, referer)) {
            r.body = decode_text_bytes(bytes);
            if (!r.ok()) r.err = "HTTP " + std::to_string(r.status);
            return r;
        }
        if (r.status || http_detail::cancelled()) break;
    }
    return r;
}
bool http_get_bytes(const std::string& url, std::vector<uint8_t>& out, int timeout_ms, const std::string& referer) {
    int status; std::string err;
    return !http_detail::cancelled() &&
           http_fetch_cancellable(url, out, timeout_ms, status, err, referer, 24u << 20) &&
           status >= 200 && status < 300 && !out.empty();
}
int probe_url(const std::string& url, int timeout_ms, const std::string& referer) {
    if (http_detail::cancelled()) return 0;
    std::vector<uint8_t> bytes; int status = 0; std::string err;
    bool ok = http_fetch_cancellable(url, bytes, timeout_ms, status, err, referer, 4096, true) ||
              (!http_detail::cancelled() && http_fetch_cancellable(url, bytes, timeout_ms, status, err, referer, 4096, true));
    if ((status == 401 || status == 403) && !referer.empty() && !http_detail::cancelled())
        ok = http_fetch_cancellable(url, bytes, timeout_ms, status, err, {}, 4096, true);
    return ok && status >= 200 && status < 400 ? classify_probe_bytes({reinterpret_cast<const char*>(bytes.data()), bytes.size()}) : 0;
}
bool url_reachable(const std::string& url, int timeout_ms, const std::string& referer) {
    if (http_detail::cancelled()) return false;
    std::vector<uint8_t> bytes; int status = 0; std::string err;
    return http_fetch_cancellable(url, bytes, timeout_ms, status, err, referer, 2048, true) && status >= 200 && status < 400 && !bytes.empty();
}
bool decode_image(const std::vector<uint8_t>& bytes, int max_width, RawImage& out) {
    out = {};
    if (bytes.empty() || bytes.size() > MAXDWORD) return false;
    thread_local WicContext context;
    auto* factory = context.factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (!factory || FAILED(factory->CreateStream(&stream.p)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), DWORD(bytes.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.p, nullptr, WICDecodeMetadataCacheOnDemand, &decoder.p)) ||
        FAILED(decoder->GetFrame(0, &frame.p))) return false;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || !safe_image_size(w, h)) return false;
    IWICBitmapSource* source = frame.p;
    if (max_width > 0 && w > UINT(max_width)) {
        h = std::max(1u, UINT(std::lround(double(h) * max_width / w)));
        w = UINT(max_width);
        if (FAILED(factory->CreateBitmapScaler(&scaler.p)) ||
            FAILED(scaler->Initialize(frame.p, w, h, WICBitmapInterpolationModeFant))) return false;
        source = scaler.p;
    }
    if (FAILED(factory->CreateFormatConverter(&converter.p)) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                      nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    RawImage image{int(w), int(h), std::vector<uint8_t>(size_t(w) * h * 4)};
    if (FAILED(converter->CopyPixels(nullptr, w * 4, UINT(image.rgba.size()), image.rgba.data()))) return false;
    out = std::move(image);
    return true;
}
std::string launch_player(const std::string& url, const std::string& custom, const std::string& referer, const std::string& subtitle) {
    if (!is_safe_player_target(url) || (!referer.empty() && !is_safe_http_url(referer))) return {};
    const std::string exe = select_player(custom);
    if (exe.empty()) return {};
    std::wstring command;
    for (const auto& arg : player_arguments(exe, url, referer, subtitle)) command += quote_arg(widen(arg)) + L" ";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(widen(exe).c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) return {};
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return player_label(exe);
}
bool open_external(const std::string& url) {
    return is_safe_http_url(url) && reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}
std::string data_dir() {
    wchar_t buf[32768]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 32768);
    if (!n || n >= 32768) n = GetTempPathW(32768, buf);
    if (!n || n >= 32768) return {};
    const std::wstring dir = std::wstring(buf, n) + L"\\JuYing";
    CreateDirectoryW(dir.c_str(), nullptr);
    return narrow(dir);
}
bool set_clipboard(const std::string& text) {
    const auto wide = widen(text);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t));
    if (!mem) return false;
    void* dst = GlobalLock(mem);
    if (!dst) { GlobalFree(mem); return false; }
    std::memcpy(dst, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    HWND owner = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (!owner || !OpenClipboard(owner)) { if (owner) DestroyWindow(owner); GlobalFree(mem); return false; }
    const bool ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, mem);
    CloseClipboard();
    DestroyWindow(owner);
    if (!ok) GlobalFree(mem); // Windows owns the allocation only after success.
    return ok;
}
std::string get_clipboard() {
    if (!OpenClipboard(nullptr)) return {};
    std::string out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
            const size_t cap = std::min<size_t>(std::wcslen(w), 65536u);
            out = narrow(std::wstring(w, cap));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}
namespace {
HWND g_frameless_hwnd = nullptr;
WNDPROC g_orig_wndproc = nullptr;
float g_drag_bar_h = 64.0f, g_drag_dpi = 1.0f;
std::vector<DragExcludeRect> g_drag_excludes;
BOOL CALLBACK find_aino_hwnd(HWND h, LPARAM lp) {
    wchar_t cls[64] = {};
    if (GetClassNameW(h, cls, 64) > 0 && std::wcscmp(cls, L"AinoWindowClass") == 0) {
        *reinterpret_cast<HWND*>(lp) = h;
        return FALSE;
    }
    return TRUE;
}
LRESULT CALLBACK frameless_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCALCSIZE && w == TRUE) {
        if (IsZoomed(h)) {
            auto& rc = reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0];
            const int pad = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            rc.left += pad; rc.top += pad; rc.right -= pad; rc.bottom -= pad;
        }
        return 0;
    }
    if (m == WM_NCHITTEST) {
        POINT pt{int(short(LOWORD(l))), int(short(HIWORD(l)))};
        RECT wr{}; GetWindowRect(h, &wr);
        const float dpi = g_drag_dpi > 0.25f ? g_drag_dpi : 1.0f;
        const int border = int(std::round(6.0f * dpi));
        if (!IsZoomed(h)) {
            const int x = pt.x < wr.left + border ? 0 : pt.x >= wr.right - border ? 2 : 1;
            const int y = pt.y < wr.top + border ? 0 : pt.y >= wr.bottom - border ? 2 : 1;
            const int hits[3][3] = {{HTTOPLEFT, HTTOP, HTTOPRIGHT}, {HTLEFT, HTCLIENT, HTRIGHT}, {HTBOTTOMLEFT, HTBOTTOM, HTBOTTOMRIGHT}};
            if (x != 1 || y != 1) return hits[y][x];
        }
        POINT cl = pt; ScreenToClient(h, &cl);
        const float lx = float(cl.x) / dpi, ly = float(cl.y) / dpi;
        if (ly >= 0.0f && ly < g_drag_bar_h &&
            std::none_of(g_drag_excludes.begin(), g_drag_excludes.end(), [&](const auto& r) {
                return lx >= r.x && lx <= r.x + r.w && ly >= r.y && ly <= r.y + r.h;
            })) return HTCAPTION;
        return HTCLIENT;
    }
    if (m == WM_NCDESTROY) {
        WNDPROC orig = g_orig_wndproc;
        if (orig) SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
        g_frameless_hwnd = nullptr; g_orig_wndproc = nullptr;
        return orig ? CallWindowProcW(orig, h, m, w, l) : DefWindowProcW(h, m, w, l);
    }
    return g_orig_wndproc ? CallWindowProcW(g_orig_wndproc, h, m, w, l) : DefWindowProcW(h, m, w, l);
}
int CALLBACK font_exists_cb(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) { *reinterpret_cast<bool*>(lp) = true; return 0; }
bool has_font_family(const wchar_t* name) {
    HDC dc = GetDC(nullptr);
    if (!dc) return false;
    LOGFONTW lf{}; lf.lfCharSet = DEFAULT_CHARSET; std::wcsncpy(lf.lfFaceName, name, LF_FACESIZE - 1);
    bool found = false;
    EnumFontFamiliesExW(dc, &lf, font_exists_cb, reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, dc);
    return found;
}
}  // namespace
bool window_enable_frameless() {
    if (g_frameless_hwnd && IsWindow(g_frameless_hwnd)) return true;
    EnumThreadWindows(GetCurrentThreadId(), find_aino_hwnd, reinterpret_cast<LPARAM>(&g_frameless_hwnd));
    HWND hwnd = g_frameless_hwnd;
    if (!hwnd) return false;
    g_orig_wndproc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(frameless_wndproc)));
    const MARGINS margins = {0, 0, 0, 1}; const DWORD dark = 1, corner_round = 2;
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, 33, &corner_round, sizeof(corner_round));
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    return true;
}
bool window_is_frameless() { return g_frameless_hwnd && IsWindow(g_frameless_hwnd); }
void window_set_drag_region(float bar_h, float dpi_scale, const std::vector<DragExcludeRect>& excludes) {
    g_drag_bar_h = bar_h; g_drag_dpi = dpi_scale > 0.25f ? dpi_scale : 1.0f; g_drag_excludes = excludes;
}
void window_minimize() { if (g_frameless_hwnd) ShowWindow(g_frameless_hwnd, SW_MINIMIZE); }
void window_toggle_maximize() { if (g_frameless_hwnd) ShowWindow(g_frameless_hwnd, IsZoomed(g_frameless_hwnd) ? SW_RESTORE : SW_MAXIMIZE); }
bool window_is_maximized() { return g_frameless_hwnd && IsZoomed(g_frameless_hwnd); }
void window_close_native() { if (g_frameless_hwnd) PostMessageW(g_frameless_hwnd, WM_CLOSE, 0, 0); }
void window_hide_native() { if (g_frameless_hwnd && IsWindow(g_frameless_hwnd)) ShowWindow(g_frameless_hwnd, SW_HIDE); }
std::string pick_ui_font(bool serif) {
    const wchar_t* sans[] = {L"Noto Sans SC", L"Microsoft YaHei UI", L"Segoe UI Variable Text", L"Segoe UI", nullptr};
    const wchar_t* serifs[] = {L"Noto Serif SC", L"STSong", L"Songti SC", L"SimSun", L"FangSong", nullptr};
    for (auto font = serif ? serifs : sans; *font; ++font) if (has_font_family(*font)) return narrow(*font);
    return {};
}
std::string detect_player_label(const std::string& custom) { return player_label(select_player(custom)); }
} // namespace jy
