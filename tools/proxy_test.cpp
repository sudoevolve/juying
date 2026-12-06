// Windows: g++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Isrc
// tools/proxy_test.cpp src/net_common.cpp src/net_win.cpp src/proxy.cpp -o proxy_test.exe
// -lwinhttp -lwindowscodecs -lole32 -luuid -lshell32 -ldwmapi -lgdi32 -lws2_32 -liphlpapi
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif
#include "platform.h"
#include "proxy.h"
#include "text.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

namespace jy { float playback_speed() { return 1.0f; } }
namespace {
using namespace std::string_literals;
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket invalid = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
void stop_socket(Socket s) { ::shutdown(s, SD_BOTH); }
#else
using Socket = int;
constexpr Socket invalid = -1;
void close_socket(Socket s) { close(s); }
void stop_socket(Socket s) { ::shutdown(s, SHUT_RDWR); }
#endif
int passed = 0, failed = 0;
void check(bool ok, const char* name) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << '\n';
    if (ok) ++passed; else ++failed;
}
bool send_all(Socket s, const std::string& bytes) {
    size_t offset = 0;
    while (offset < bytes.size()) {
#ifdef _WIN32
        int n = send(s, bytes.data() + offset, int(std::min<size_t>(65536, bytes.size() - offset)), 0);
#else
        int n = int(send(s, bytes.data() + offset, std::min<size_t>(65536, bytes.size() - offset), MSG_NOSIGNAL));
#endif
        if (n <= 0) return false;
        offset += size_t(n);
    }
    return true;
}
Socket connect_to(uint16_t port, uint32_t ip = INADDR_LOOPBACK) {
    Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(ip); address.sin_port = htons(port);
#ifdef _WIN32
    DWORD timeout = 2000;
#else
    timeval timeout{2, 0};
#endif
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
    if (connect(s, reinterpret_cast<sockaddr*>(&address), sizeof address)) { close_socket(s); return invalid; }
    return s;
}
struct Request {
    std::string method, path, body;
    std::map<std::string, std::string> headers;
    std::string header(const std::string& key) const { auto found = headers.find(jy::lower_ascii(key)); return found == headers.end() ? "" : found->second; }
};
class Upstream {
    Socket listener = invalid;
    std::thread acceptor;
    std::vector<std::thread> workers;
    std::set<Socket> clients;
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> stop{false};
    int stalls = 0;
    static Request read_request(Socket s) {
        Request request; std::string raw; char buffer[4096];
        size_t end;
        while ((end = raw.find("\r\n\r\n")) == raw.npos) {
            int n = int(recv(s, buffer, sizeof buffer, 0));
            if (n <= 0 || raw.size() > 65536) return request;
            raw.append(buffer, size_t(n));
        }
        auto space = raw.find(' '), next = raw.find(' ', space + 1);
        request.method = raw.substr(0, space); request.path = raw.substr(space + 1, next - space - 1);
        for (size_t at = raw.find("\r\n") + 2; at < end;) {
            auto last = raw.find("\r\n", at), colon = raw.find(':', at);
            if (colon < last) request.headers[jy::lower_ascii(raw.substr(at, colon - at))] = jy::trim(raw.substr(colon + 1, last - colon - 1));
            at = last + 2;
        }
        const auto length = request.header("content-length");
        size_t count = length.empty() ? 0 : size_t(std::stoull(length));
        request.body = raw.substr(end + 4);
        while (request.body.size() < count) {
            int n = int(recv(s, buffer, sizeof buffer, 0));
            if (n <= 0) break;
            request.body.append(buffer, size_t(n));
        }
        return request;
    }
    void reply(Socket s, const Request& req, int status, const std::string& body, const std::string& extra = "") {
        std::string response = "HTTP/1.1 " + std::to_string(status) + " Fixture\r\nConnection: close\r\nContent-Type: application/octet-stream\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + extra + "\r\n";
        if (req.method != "HEAD") response += body;
        send_all(s, response);
    }
    void handle(Socket s) {
        Request req = read_request(s);
        if (req.path.empty()) return;
        if (req.path == "/stall" || req.path == "/stall-body") {
            if (req.path == "/stall-body") send_all(s, "HTTP/1.1 200 OK\r\nContent-Length: 100000000\r\n\r\nx");
            { std::lock_guard<std::mutex> lock(mutex); ++stalls; changed.notify_all(); }
            char byte; (void)recv(s, &byte, 1, 0); return;
        }
        if (req.path == "/redirect") { reply(s, req, 302, "", "Location: " + redirect_url + "\r\n"); return; }
        if (req.path == "/post302" || req.path == "/post303" || req.path == "/post307") { reply(s, req, std::stoi(req.path.substr(5)), "", "Location: /echo\r\n"); return; }
        if (req.path == "/loop") { reply(s, req, 302, "", "Location: /loop\r\n"); return; }
        if (req.path == "/unsafe") { reply(s, req, 302, "", "Location: file:///private\r\n"); return; }
        if (req.path == "/relative") { reply(s, req, 302, "", "Location: ?query=1\r\n"); return; }
        if (req.path == "/relative?query=1") { reply(s, req, 200, "query preserved"); return; }
        if (req.path == "/same-auth") { reply(s, req, 307, "", "Location: /auth\r\n"); return; }
        if (req.path == "/auth") { reply(s, req, 200, req.header("Authorization") + "|" + req.header("Cookie")); return; }
        if (req.path == "/expired") { reply(s, req, 403, "expired"); return; }
        if (req.path == "/empty") { reply(s, req, 200, ""); return; }
        if (req.path == "/no-content") { reply(s, req, 204, ""); return; }
        if (req.path == "/error") { reply(s, req, 401, "{\"error\":\"auth\"}"); return; }
        if (req.path == "/duplicate") { reply(s, req, 200, "ok", "Set-Cookie: a=1\r\nSet-Cookie: b=2\r\n"); return; }
        if (req.path == "/propfind") { reply(s, req, req.method == "PROPFIND" && req.header("Depth") == "1" && req.body == "<propfind/>" ? 207 : 400, "<multistatus/>"); return; }
        if (req.path == "/echo") { reply(s, req, 200, req.method + "|" + req.body); return; }
        if (req.path == "/gzip") { reply(s, req, 200, jy::base64_decode("H4sIAAAAAAAC/8tIzcnJV0ivyiwAABlq0t8KAAAA"), "Content-Encoding: gzip\r\n"); return; }
        if (req.path == "/truncated") { send_all(s, "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nabc"); return; }
        if (req.path == "/chunked") { send_all(s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n3\r\na\0b\r\n0\r\n\r\n"s); return; }
        if (req.path == "/framing") { send_all(s, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\nConnection: close\r\n\r\nab"); return; }
        if (req.path == "/encoding") { reply(s, req, 200, req.header("Accept-Encoding")); return; }
        if (req.path == "/large") {
            constexpr size_t size = 34u << 20;
            send_all(s, "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(size) + "\r\nConnection: close\r\n\r\n");
            std::string block(65536, '\0'); for (size_t i = 0; i < block.size(); ++i) block[i] = char(i % 256);
            for (size_t i = 0; i < size && !stop.load(); i += block.size()) if (!send_all(s, block)) break;
            return;
        }
        std::string range = req.header("range");
        if (range.empty()) { reply(s, req, 200, payload); return; }
        const auto dash = range.find('-');
        size_t first = 0, last = payload.size() - 1;
        if (dash == 6) first = payload.size() - std::min(payload.size(), size_t(std::stoull(range.substr(7))));
        else { first = size_t(std::stoull(range.substr(6, dash - 6))); if (dash + 1 < range.size()) last = std::min(last, size_t(std::stoull(range.substr(dash + 1)))); }
        if (first > last) { reply(s, req, 416, "", "Content-Range: bytes */" + std::to_string(payload.size()) + "\r\n"); return; }
        reply(s, req, 206, payload.substr(first, last - first + 1), "Content-Range: bytes " + std::to_string(first) + "-" + std::to_string(last) + "/" + std::to_string(payload.size()) + "\r\n");
    }
public:
    uint16_t port = 0;
    std::string payload, redirect_url;
    Upstream() {
        for (size_t i = 0; i < 131329; ++i) payload += char(i * 31 % 256);
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#ifdef _WIN32
        int length = sizeof address;
#else
        socklen_t length = sizeof address;
#endif
        if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) || listen(listener, 16) || getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length)) throw std::runtime_error("Fixture bind failed");
        port = ntohs(address.sin_port);
        acceptor = std::thread([this] {
            while (!stop.load()) {
                Socket client = accept(listener, nullptr, nullptr);
                if (client == invalid) break;
                std::lock_guard<std::mutex> lock(mutex);
                if (stop.load()) { close_socket(client); break; }
                clients.insert(client);
                workers.emplace_back([this, client] {
                    try { handle(client); } catch (...) { }
                    std::lock_guard<std::mutex> guard(mutex); clients.erase(client); close_socket(client);
                });
            }
        });
    }
    ~Upstream() {
        stop.store(true); stop_socket(listener); close_socket(listener);
        { std::lock_guard<std::mutex> lock(mutex); for (auto s : clients) stop_socket(s); }
        acceptor.join(); for (auto& worker : workers) worker.join();
    }
    std::string url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port) + path; }
    bool wait_stalls(int count) { std::unique_lock<std::mutex> lock(mutex); return changed.wait_for(lock, std::chrono::seconds(3), [&] { return stalls >= count; }); }
};
jy::Resp get(const std::string& url, const std::string& range = "", const std::string& method = "GET") {
    jy::HttpReq req; req.url = url; req.method = method; req.decode_gzip = false; req.timeout_ms = 4000;
    if (!range.empty()) req.headers.emplace_back("Range", range);
    return jy::http_request(req);
}
bool loopback_only(uint16_t port) {
#ifdef _WIN32
    ULONG size = 0; GetTcpTable(nullptr, &size, FALSE);
    std::vector<uint8_t> storage(size); auto* table = reinterpret_cast<MIB_TCPTABLE*>(storage.data());
    if (GetTcpTable(table, &size, FALSE) != NO_ERROR) return false;
    for (DWORD i = 0; i < table->dwNumEntries; ++i) if (table->table[i].dwState == MIB_TCP_STATE_LISTEN && ntohs(u_short(table->table[i].dwLocalPort)) == port)
        return table->table[i].dwLocalAddr == htonl(INADDR_LOOPBACK);
    return false;
#else
    Socket other = connect_to(port, 0x7f000002);
    if (other != invalid) close_socket(other);
    return other == invalid;
#endif
}
void utilities() {
    check(jy::base64_encode("foobar") == "Zm9vYmFy" && jy::base64_decode("Zm9vYmFy") == "foobar" && jy::base64_decode("Zg") == "f" && jy::base64_decode("Zg==") == "f", "RFC 4648 base64 and missing padding");
    check(jy::base64_decode("-_8") == std::string("\xfb\xff", 2) && jy::base64_decode("A").empty() && jy::base64_decode("Zg==x").empty(), "URL-safe base64 and invalid input");
    check(jy::url_decode("a%20b+c%2F%zz") == "a b+c/%zz", "URL percent decoding preserves plus");
    const std::string base = "https://host/a/b?old=1";
    check(jy::join_http_url(base, "?a=1") == "https://host/a/b?a=1" && jy::join_http_url(base, "../c?q=%2F") == "https://host/c?q=%2F" && jy::join_http_url(base, "/x") == "https://host/x" && jy::join_http_url(base, "//cdn/a") == "https://cdn/a" && jy::join_http_url(base, "http://other/x") == "http://other/x" && jy::join_http_url(base, "file:///x").empty(), "HTTP URL reference resolution");
    auto pot = jy::player_arguments("PotPlayerMini64.exe", "http://host/video", "", "C:/a b.srt");
    auto vlc = jy::player_arguments("vlc", "http://host/video", "", "https://host/sub.srt");
    auto mpv = jy::player_arguments("mpv", "http://host/video", "", "-bad.srt");
    check(std::find(pot.begin(), pot.end(), "/sub=C:/a b.srt") != pot.end() && std::find(vlc.begin(), vlc.end(), "--sub-file=https://host/sub.srt") < std::find(vlc.begin(), vlc.end(), "--") && std::none_of(mpv.begin(), mpv.end(), [](const auto& s) { return s.find("sub-file") != s.npos; }), "Subtitle arguments and unsafe argument rejection");
    check(jy::safe_image_size(256, 256) && !jy::safe_image_size(0, 1) && jy::classify_probe_bytes("#EXTM3U\n") == 1 && jy::classify_probe_bytes("<html>") == 2 && jy::url_encode("a b+") == "a%20b%2B", "Existing utility regression cases");
}
} // namespace

int main(int argc, char** argv) {
    using namespace std::string_literals;
#ifdef _WIN32
    WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data)) return 2;
#endif
    try {
        if (argc == 2 && std::string(argv[1]) == "--fixture") {
            Upstream origin, cdn; origin.redirect_url = cdn.url("/auth");
            std::cout << origin.url("") << " " << cdn.url("") << std::endl;
            std::string quit; std::getline(std::cin, quit); return 0;
        }
        utilities();
        Upstream origin, cdn;
        origin.redirect_url = cdn.url("/auth");
        jy::StreamProxy proxy; std::string error;
        check(proxy.start(&error) && proxy.running() && proxy.port() && loopback_only(proxy.port()), "Proxy binds strictly to 127.0.0.1");
        jy::ProxyTarget target; target.url = origin.url("/file"); target.filename = "video space.mp4";
        const auto url = proxy.register_target(target), root = "http://127.0.0.1:" + std::to_string(proxy.port());
        const auto token_start = url.find("/s/") + 3;
        std::string wrong = url; wrong[token_start] = wrong[token_start] == '0' ? '1' : '0';
        check(url.find('/', token_start) - token_start == 32 && url.find("video%20space.mp4") != url.npos && get(root + "/").status == 403 && get(wrong).status == 403, "Capability token and escaped filename");
        auto response = get(url, "", "HEAD");
        check(response.ok() && response.body.empty() && response.content_length == int64_t(origin.payload.size()) && response.header("aCcEpT-rAnGeS") == "bytes", "HEAD preserves representation length");
        response = get(url);
        check(response.ok() && response.body == origin.payload, "GET relays byte-identical binary payload");
        for (const auto& r : std::vector<std::pair<std::string, std::pair<size_t, size_t>>>{{"bytes=10-49", {10, 49}}, {"bytes=100-", {100, origin.payload.size() - 1}}, {"bytes=-25", {origin.payload.size() - 25, origin.payload.size() - 1}}}) {
            response = get(url, r.first); const auto first = r.second.first, last = r.second.second;
            check(response.status == 206 && response.err.empty() && response.body == origin.payload.substr(first, last - first + 1) && response.header("Content-Range") == "bytes " + std::to_string(first) + "-" + std::to_string(last) + "/" + std::to_string(origin.payload.size()), r.first.c_str());
        }
        response = get(url, "bytes=999999-");
        check(response.status == 416 && response.err.empty() && response.header("Content-Range") == "bytes */" + std::to_string(origin.payload.size()), "Out-of-bounds range returns 416");
        check(get(url, "bytes=0-2,5-8").status == 416 && get(url, "bytes=20-10").status == 416 && get(url, "bytes=-0").status == 416 && get(url, "bytes=18446744073709551616-").status == 416, "Malformed and multipart ranges rejected");
        check(get(url, "", "POST").status == 405 && get(root + url.substr(root.size(), url.find('/', token_start) - root.size() + 1) + "99999/file").status == 404, "Invalid method and unknown target rejected");
        target.url = origin.url("/redirect"); target.headers = {{"Authorization", "Bearer test"}, {"Cookie", "sid=demo"}};
        response = get(proxy.register_target(target));
        check(response.ok() && response.body == "|", "Proxy strips cross-origin Authorization and Cookie");
        target.send_auth_on_redirect = true; response = get(proxy.register_target(target));
        check(response.ok() && response.body == "Bearer test|sid=demo", "Provider opt-in preserves CDN credentials");
        std::atomic<int> refreshes{0}; target.url = origin.url("/expired");
        target.refresh = [&](jy::ProxyTarget& updated, std::string&) { ++refreshes; updated.url = origin.url("/file"); return true; };
        auto refreshed = proxy.register_target(target); response = get(refreshed, "bytes=10-49");
        check(response.status == 206 && response.body == origin.payload.substr(10, 40) && refreshes == 1 && get(refreshed, "", "HEAD").status == 200 && refreshes == 1, "403 refresh retries exact Range and updates cached target once");
        target.expires_at = int64_t(std::time(nullptr)) + 30; response = get(proxy.register_target(target));
        check(response.ok() && response.body == origin.payload && refreshes == 2, "Expiring link refreshed before headers");
        jy::HttpReq req; req.url = origin.url("/propfind"); req.method = "PROPFIND"; req.headers = {{"Depth", "1"}, {"Content-Type", "application/xml"}}; req.body = "<propfind/>";
        response = jy::http_request(req);
        check(response.status == 207 && response.err.empty() && response.body == "<multistatus/>", "PROPFIND carries Depth and XML body through transport");
        req = {}; req.url = origin.url("/echo"); req.method = "POST"; req.body = "a\0b"s;
        response = jy::http_request(req); check(response.ok() && response.body == "POST|a\0b"s, "Binary-safe POST body");
        for (int redirect : {302, 303, 307}) {
            req.url = origin.url("/post" + std::to_string(redirect)); response = jy::http_request(req);
            check(response.ok() && response.body == (redirect == 307 ? "POST|a\0b"s : "GET|"), ("POST redirect semantics " + std::to_string(redirect)).c_str());
        }
        req = {}; req.url = origin.url("/redirect"); req.headers = target.headers;
        response = jy::http_request(req); check(response.ok() && response.body == "|" && response.final_url == cdn.url("/auth"), "Generic redirect strips cross-origin credentials");
        req.url = origin.url("/same-auth"); response = jy::http_request(req); check(response.body == "Bearer test|sid=demo", "Same-origin redirect preserves credentials");
        req.url = origin.url("/redirect"); req.follow_redirects = false; response = jy::http_request(req);
        check(response.status == 302 && response.err.empty() && response.location == cdn.url("/auth"), "Redirect disabled exposes Location");
        check(get(origin.url("/relative")).body == "query preserved" && !get(origin.url("/unsafe")).err.empty() && !get(origin.url("/loop")).err.empty(), "Checked relative, unsafe and bounded redirects");
        check(get(origin.url("/empty")).ok() && get(origin.url("/no-content")).status == 204 && get(origin.url("/error")).err.empty() && get(origin.url("/error")).body == "{\"error\":\"auth\"}", "Empty successes and HTTP error bodies remain valid transport results");
        response = get(origin.url("/duplicate"));
        check(response.header("set-cookie") == "a=1" && std::count_if(response.headers.begin(), response.headers.end(), [](const auto& h) { return jy::lower_ascii(h.first) == "set-cookie"; }) == 2, "Repeated response headers preserved and lookup returns first");
        req = {}; req.url = origin.url("/gzip"); response = jy::http_request(req);
        check(response.ok() && response.body == "hello gzip", "Explicit gzip decoding");
        req.decode_gzip = false; response = jy::http_request(req);
        check(response.ok() && response.body == jy::base64_decode("H4sIAAAAAAAC/8tIzcnJV0ivyiwAABlq0t8KAAAA") && response.content_length == int64_t(response.body.size()), "Raw gzip bytes and length when decompression disabled");
        check(get(origin.url("/chunked")).body == "a\0b"s && !get(origin.url("/truncated")).err.empty() && !get(origin.url("/framing")).err.empty(), "Chunked binary data, truncated and conflicting lengths");
        req = {}; req.url = origin.url("/file"); req.max_bytes = 12;
        check(!jy::http_request(req).err.empty(), "Buffered response byte cap");
        req.headers = {{"X-Test", "bad\r\nInjected: yes"}};
        check(!jy::http_request(req).err.empty(), "Header injection rejected before transport");
        req = {}; req.url = origin.url("/file"); int headers = 0, chunks = 0;
        jy::http_stream(req, [&](const jy::Resp&) { ++headers; return false; }, [&](const uint8_t*, size_t) { ++chunks; return true; }, &error);
        check(headers == 1 && chunks == 0 && !error.empty(), "Headers callback can cancel before body");
        headers = 0;
        jy::http_stream(req, [&](const jy::Resp&) { ++headers; return true; }, [&](const uint8_t*, size_t n) { ++chunks; return n == 0; }, &error);
        check(headers == 1 && chunks == 1 && !error.empty(), "Chunk callback cancels immediately");
        jy::ProxyTarget large; large.url = origin.url("/large");
        req = {}; req.url = proxy.register_target(large); req.decode_gzip = false; req.max_bytes = SIZE_MAX;
        size_t received = 0; bool identical = true; headers = 0;
        jy::http_stream(req, [&](const jy::Resp& r) { ++headers; return r.content_length == (34u << 20); }, [&](const uint8_t* p, size_t n) {
            for (size_t i = 0; i < n; ++i) if (p[i] != uint8_t((received + i) % 256)) identical = false;
            received += n; return true;
        }, &error);
        check(error.empty() && identical && headers == 1 && received == (34u << 20), "Proxy streams more than 32MiB without a buffered response cap");
        req = {}; req.url = origin.url("/stall"); req.timeout_ms = 80;
        auto before = std::chrono::steady_clock::now(); response = jy::http_request(req);
        check(!response.err.empty() && std::chrono::steady_clock::now() - before < std::chrono::seconds(1), "HTTP request deadline enforced");
        jy::ProxyTarget stalled; stalled.url = origin.url("/stall"); auto stalled_url = proxy.register_target(stalled);
        Socket active = connect_to(proxy.port()), idle = connect_to(proxy.port());
        send_all(active, "GET " + stalled_url.substr(root.size()) + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(proxy.port()) + "\r\n\r\n");
        send_all(idle, "GET /");
        check(origin.wait_stalls(2), "Fixture observes active upstream wait");
        before = std::chrono::steady_clock::now(); proxy.shutdown();
        const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before).count();
        char byte; const int closed = int(recv(active, &byte, 1, 0)), idle_closed = int(recv(idle, &byte, 1, 0));
        close_socket(active); close_socket(idle);
        std::cout << "shutdown_ms=" << milliseconds << '\n';
        check(milliseconds < 200 && closed <= 0 && idle_closed <= 0 && !proxy.running(), "Shutdown cancels upstream and active/idle clients under 200ms");
        check(proxy.start() && get(url).status != 200, "Restart invalidates old capability");
        jy::ProxyTarget next; next.url = origin.url("/file");
        const auto oldest = proxy.register_target(next);
        for (int i = 0; i < 64; ++i) proxy.register_target(next);
        check(get(oldest).status == 404, "Target registry evicts oldest beyond 64 entries");
        next.url = origin.url("/encoding");
        check(get(proxy.register_target(next)).body == "identity", "Proxy forces identity transfer encoding");
        next.url = origin.url("/stall-body"); const auto body_url = proxy.register_target(next);
        const auto new_root = "http://127.0.0.1:" + std::to_string(proxy.port());
        Socket reading = connect_to(proxy.port());
        send_all(reading, "GET " + body_url.substr(new_root.size()) + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(proxy.port()) + "\r\n\r\n");
        check(origin.wait_stalls(3), "Fixture observes stalled response body");
        before = std::chrono::steady_clock::now(); proxy.shutdown();
        const auto body_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before).count();
        std::cout << "body_shutdown_ms=" << body_ms << '\n'; close_socket(reading);
        check(body_ms < 200, "Shutdown cancels a blocked upstream body read under 200ms");
        proxy.shutdown();
    } catch (const std::exception& error) { std::cerr << "HARNESS ERROR " << error.what() << '\n'; return 2; }
    std::cout << "RESULT " << passed << " PASS / " << failed << " FAIL\n";
    return failed ? 1 : 0;
}
