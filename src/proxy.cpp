#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif
#include "proxy.h"
#include "text.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>

namespace jy {
namespace http_detail {
std::string origin(std::string_view);
bool redirect_status(int);
void strip_credentials(HeaderList&);
void set_cancel_scope(const std::atomic<bool>*);
void cancel_scope(const std::atomic<bool>*);
}
namespace {
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket invalid_socket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
void stop_socket(Socket s) { ::shutdown(s, SD_BOTH); }
#else
using Socket = int;
constexpr Socket invalid_socket = -1;
void close_socket(Socket s) { close(s); }
void stop_socket(Socket s) { ::shutdown(s, SHUT_RDWR); }
#endif
bool decimal(std::string_view s, uint64_t& value) {
    const auto parsed = std::from_chars(s.data(), s.data() + s.size(), value);
    return !s.empty() && parsed.ec == std::errc() && parsed.ptr == s.data() + s.size() && value <= INT64_MAX;
}
bool valid_range(std::string_view s) {
    if (s.substr(0, 6) != "bytes=") return false;
    s.remove_prefix(6);
    const auto dash = s.find('-');
    uint64_t first = 0, last = 0;
    if (dash == s.npos) return false;
    if (dash == 0) return decimal(s.substr(1), last) && last > 0;
    return decimal(s.substr(0, dash), first) && (dash + 1 == s.size() || (decimal(s.substr(dash + 1), last) && first <= last));
}
bool clean_header(const std::string& value) {
    return std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
bool valid_content_range(const Resp& r) {
    const auto value = r.header("Content-Range"); const std::string_view s(value);
    uint64_t first = 0, last = 0, total = 0;
    if (r.status == 416) return value.empty() || (s.substr(0, 8) == "bytes */" && decimal(s.substr(8), total));
    if (r.status != 206) return true;
    const auto dash = s.find('-'), slash = s.find('/');
    return s.substr(0, 6) == "bytes " && dash != s.npos && slash != s.npos && dash < slash &&
        decimal(s.substr(6, dash - 6), first) && decimal(s.substr(dash + 1, slash - dash - 1), last) && first <= last &&
        (s.substr(slash + 1) == "*" || (decimal(s.substr(slash + 1), total) && last < total)) &&
        (r.content_length < 0 || uint64_t(r.content_length) == last - first + 1);
}
const char* reason(int status) {
    switch (status) {
    case 200: return "OK"; case 206: return "Partial Content"; case 400: return "Bad Request";
    case 401: return "Unauthorized"; case 403: return "Forbidden"; case 404: return "Not Found";
    case 405: return "Method Not Allowed"; case 410: return "Gone"; case 416: return "Range Not Satisfiable";
    case 503: return "Service Unavailable"; default: return "Bad Gateway";
    }
}
} // namespace
struct StreamProxy::Impl {
    std::atomic<bool> stopping{true};
    std::atomic<uint16_t> bound_port{0};
    Socket listener = invalid_socket;
    std::thread acceptor;
    std::array<std::thread, 8> workers;
    std::mutex lifecycle, mutex;
    std::condition_variable ready;
    std::deque<Socket> queue;
    std::set<Socket> clients;
    std::map<uint64_t, ProxyTarget> targets;
    uint64_t next_id = 1;
    std::string token;
    bool write(Socket s, const void* bytes, size_t count) {
        auto* data = static_cast<const char*>(bytes);
        while (count && !stopping.load()) {
#ifdef _WIN32
            int n = send(s, data, int(std::min<size_t>(count, 65536)), 0);
#else
            ssize_t n = send(s, data, std::min<size_t>(count, 65536), MSG_NOSIGNAL);
#endif
            if (n <= 0) return false;
            data += n; count -= size_t(n);
        }
        return count == 0 && !stopping.load();
    }
    void reject(Socket s, int status) {
        const std::string text = "HTTP/1.1 " + std::to_string(status) + " " + reason(status) +
            "\r\nContent-Length: 0\r\nConnection: close\r\n" + (status == 405 ? "Allow: GET, HEAD\r\n" : "") + "\r\n";
        write(s, text.data(), text.size());
    }
    bool refresh(uint64_t id, ProxyTarget& target) {
        ProxyTarget updated = target; std::string error;
        if (!target.refresh || !target.refresh(updated, error) || http_detail::origin(updated.url).empty() || stopping.load()) return false;
        target = std::move(updated);
        std::lock_guard<std::mutex> lock(mutex);
        auto found = targets.find(id);
        if (found != targets.end()) found->second = target;
        return true;
    }
    void serve(Socket client) {
        std::string request; char buffer[4096];
        while (!stopping.load() && request.find("\r\n\r\n") == request.npos) {
            int n = int(recv(client, buffer, sizeof buffer, 0));
            if (n <= 0 || stopping.load()) return;
            request.append(buffer, size_t(n));
            if (request.size() > 16384) { reject(client, 400); return; }
        }
        if (stopping.load()) return;
        const auto line_end = request.find("\r\n"), space = request.find(' '), version = request.find(' ', space + 1);
        if (space == request.npos || version == request.npos || version >= line_end ||
            (request.substr(version + 1, line_end - version - 1) != "HTTP/1.1" && request.substr(version + 1, line_end - version - 1) != "HTTP/1.0")) { reject(client, 400); return; }
        const std::string method = request.substr(0, space), path = request.substr(space + 1, version - space - 1);
        if (method != "GET" && method != "HEAD") { reject(client, 405); return; }
        const std::string prefix = "/s/" + token + "/";
        unsigned mismatch = unsigned(path.size() < prefix.size());
        for (size_t i = 0; i < prefix.size(); ++i) mismatch |= unsigned(static_cast<unsigned char>(prefix[i]) ^ (i < path.size() ? static_cast<unsigned char>(path[i]) : 0));
        if (mismatch) { reject(client, 403); return; }
        const auto slash = path.find('/', prefix.size());
        uint64_t id = 0;
        if (slash == path.npos || !decimal(std::string_view(path).substr(prefix.size(), slash - prefix.size()), id)) { reject(client, 404); return; }
        std::string range, host, origin;
        for (size_t start = line_end + 2, end; (end = request.find("\r\n", start)) != request.npos && end > start; start = end + 2) {
            const auto colon = request.find(':', start);
            if (colon == request.npos || colon >= end) { reject(client, 400); return; }
            const auto name = lower_ascii(request.substr(start, colon - start));
            const auto value = trim(request.substr(colon + 1, end - colon - 1));
            if (!clean_header(value)) { reject(client, 400); return; }
            if (name == "range") { if (!range.empty() || !valid_range(value)) { reject(client, 416); return; } range = value; }
            else if (name == "host") { if (!host.empty()) { reject(client, 403); return; } host = value; }
            else if (name == "origin") { if (!origin.empty()) { reject(client, 403); return; } origin = value; }
        }
        const auto authority = "127.0.0.1:" + std::to_string(bound_port.load());
        if (host != authority || (!origin.empty() && origin != "http://" + authority)) { reject(client, 403); return; }
        ProxyTarget target;
        { std::lock_guard<std::mutex> lock(mutex);
          auto found = targets.find(id);
          if (found == targets.end()) { reject(client, 404); return; }
          target = found->second; }
        bool refreshed = false, sent = false;
        if (target.refresh && target.expires_at > 0 && std::time(nullptr) >= target.expires_at - 60) {
            refreshed = true;
            if (!refresh(id, target)) { reject(client, 502); return; }
        }
        auto build_request = [&] {
            HttpReq req; req.method = method; req.url = target.url; req.headers = target.headers;
            req.headers.erase(std::remove_if(req.headers.begin(), req.headers.end(), [](const auto& h) { const auto name = lower_ascii(h.first); return name == "range" || name == "accept-encoding"; }), req.headers.end());
            if (!range.empty()) req.headers.emplace_back("Range", range);
            req.headers.emplace_back("Accept-Encoding", "identity");
            req.follow_redirects = false; req.decode_gzip = false; req.max_bytes = SIZE_MAX;
            req.timeout_ms = 24 * 60 * 60 * 1000; // Streaming budget; shutdown cancels blocked upstream I/O.
            return req;
        };
        HttpReq req = build_request();
        for (int redirects = 0; !stopping.load();) {
            Resp response; bool retry = false, redirect = false;
            std::string error;
            http_stream(req, [&](const Resp& r) {
                response = r;
                if (stopping.load()) return false;
                redirect = http_detail::redirect_status(r.status);
                retry = !refreshed && target.refresh && (r.status == 401 || r.status == 403 || r.status == 410);
                if (redirect || retry) return false;
                if (!r.err.empty() || !valid_content_range(r)) return false;
                const auto type = !r.content_type.empty() ? r.content_type : !target.mime.empty() ? target.mime : "application/octet-stream";
                const auto content_range = r.header("Content-Range");
                if (!clean_header(type) || !clean_header(content_range)) return false;
                const int status = r.status >= 200 && r.status <= 599 ? r.status : 502;
                std::string headers = "HTTP/1.1 " + std::to_string(status) + " " + reason(status) + "\r\nAccept-Ranges: bytes\r\nContent-Type: " + type + "\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n";
                if (r.content_length >= 0) headers += "Content-Length: " + std::to_string(r.content_length) + "\r\n";
                if (!content_range.empty()) headers += "Content-Range: " + content_range + "\r\n";
                headers += "\r\n"; sent = true;
                return write(client, headers.data(), headers.size());
            }, [&](const uint8_t* data, size_t count) { return method == "HEAD" || write(client, data, count); }, &error);
            if (retry) {
                refreshed = true;
                if (!refresh(id, target)) break;
                req = build_request(); redirects = 0; continue;
            }
            if (redirect) {
                const auto next = join_http_url(req.url, response.location), before = http_detail::origin(req.url), after = http_detail::origin(next);
                if (++redirects > 8 || response.location.empty() || after.empty() || (before.compare(0, 6, "https:") == 0 && after.compare(0, 6, "https:") != 0)) break;
                if (before != after && !target.send_auth_on_redirect) http_detail::strip_credentials(req.headers);
                req.url = next; continue;
            }
            break;
        }
        if (!sent && !stopping.load()) reject(client, 502);
    }
    void worker() {
        http_detail::set_cancel_scope(&stopping);
        for (;;) {
            Socket client;
            { std::unique_lock<std::mutex> lock(mutex);
              ready.wait(lock, [&] { return stopping.load() || !queue.empty(); });
              if (queue.empty()) break;
              client = queue.front(); queue.pop_front(); }
            if (!stopping.load()) try { serve(client); } catch (...) { reject(client, 502); }
            { std::lock_guard<std::mutex> lock(mutex); if (clients.erase(client)) close_socket(client); }
        }
        http_detail::set_cancel_scope(nullptr);
    }
    void accept_loop() {
        while (!stopping.load()) {
            Socket client = accept(listener, nullptr, nullptr);
            if (client == invalid_socket) break;
#ifdef _WIN32
            DWORD timeout = 5000;
#else
            timeval timeout{5, 0};
#endif
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
            setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping.load() || clients.size() >= workers.size()) { reject(client, 503); close_socket(client); continue; }
            clients.insert(client); queue.push_back(client); ready.notify_one();
        }
    }
    void stop() {
        stopping.store(true);
        if (listener != invalid_socket) { stop_socket(listener); close_socket(listener); }
        { std::lock_guard<std::mutex> lock(mutex);
          for (Socket client : clients) { stop_socket(client); close_socket(client); }
          clients.clear(); }
        ready.notify_all(); http_detail::cancel_scope(&stopping);
        if (acceptor.joinable()) acceptor.join();
        for (auto& worker : workers) if (worker.joinable()) worker.join();
        listener = invalid_socket; bound_port.store(0);
        std::lock_guard<std::mutex> lock(mutex); targets.clear(); queue.clear();
    }
};
StreamProxy::StreamProxy() : impl_(std::make_unique<Impl>()) {}
StreamProxy::~StreamProxy() { shutdown(); }
bool StreamProxy::start(std::string* err) {
    if (err) err->clear();
    auto& p = *impl_; std::lock_guard<std::mutex> lock(p.lifecycle);
    if (!p.stopping.load()) return true;
#ifdef _WIN32
    struct Winsock { bool ok; Winsock() { WSADATA data{}; ok = WSAStartup(MAKEWORD(2, 2), &data) == 0; } ~Winsock() { if (ok) WSACleanup(); } };
    static Winsock winsock;
    if (!winsock.ok) { if (err) *err = "Winsock initialization failed"; return false; }
#endif
    p.listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#ifdef _WIN32
    int length = sizeof address;
#else
    socklen_t length = sizeof address;
#endif
    if (p.listener == invalid_socket || bind(p.listener, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 ||
        listen(p.listener, 8) != 0 || getsockname(p.listener, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        if (p.listener != invalid_socket) close_socket(p.listener);
        p.listener = invalid_socket; if (err) *err = "Loopback listener failed"; return false;
    }
    try {
        std::random_device random; p.token.clear();
        for (int i = 0; i < 16; ++i) { const unsigned byte = random() & 255; p.token += "0123456789abcdef"[byte >> 4]; p.token += "0123456789abcdef"[byte & 15]; }
        p.bound_port.store(ntohs(address.sin_port)); p.stopping.store(false);
        for (auto& worker : p.workers) worker = std::thread([&p] { p.worker(); });
        p.acceptor = std::thread([&p] { p.accept_loop(); });
    } catch (...) { p.stop(); if (err) *err = "Proxy startup failed"; return false; }
    return true;
}
void StreamProxy::shutdown() { std::lock_guard<std::mutex> lock(impl_->lifecycle); impl_->stop(); }
bool StreamProxy::running() const { return !impl_->stopping.load(); }
uint16_t StreamProxy::port() const { return impl_->bound_port.load(); }
std::string StreamProxy::register_target(ProxyTarget target) {
    if (http_detail::origin(target.url).empty() || !start()) return {};
    auto& p = *impl_; std::lock_guard<std::mutex> lock(p.mutex);
    if (p.stopping.load()) return {};
    if (p.targets.size() == 64) p.targets.erase(p.targets.begin());
    const auto id = p.next_id++;
    const auto filename = url_encode(target.filename.empty() ? "media" : target.filename);
    p.targets.emplace(id, std::move(target));
    return "http://127.0.0.1:" + std::to_string(p.bound_port.load()) + "/s/" + p.token + "/" + std::to_string(id) + "/" + filename;
}
void StreamProxy::clear_targets() { std::lock_guard<std::mutex> lock(impl_->mutex); impl_->targets.clear(); }
} // namespace jy
