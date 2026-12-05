// Offline: g++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Isrc
//   tools/cloud_auth_test.cpp src/cloud_auth.cpp src/cloud.cpp src/net_common.cpp -o cloud_auth_test
// Windows live (anonymous generation only, NEVER polls/exchanges real credentials):
//   add -DJY_CLOUD_AUTH_LIVE src/net_win.cpp -lwinhttp -luser32 -lgdi32 -lole32
//   -loleaut32 -lwindowscodecs -lshell32 -ladvapi32 -luuid -ldwmapi -lws2_32
//   then run --live for QR start, or --discover for real temporary loopback DAV listeners.
#if defined(JY_CLOUD_AUTH_LIVE) && defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include "cloud_auth.h"
#include "json.h"
#include "text.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace test {
using namespace jy;
using Clock = std::chrono::steady_clock;
std::atomic<int> assertions{0};
int suites = 0, failures = 0;
void check(bool ok, const char* message) { ++assertions; if (!ok) throw std::runtime_error(message); }
std::string header(const HeaderList& list, const std::string& key) {
    for (const auto& h : list) if (lower_ascii(h.first) == lower_ascii(key)) return h.second;
    return "";
}
std::string form_value(const std::string& body, const char* key) {
    for (const auto& p : split(body, "&")) {
        const auto eq = p.find('='); if (p.substr(0, eq) == key && eq != p.npos) return url_decode(replace_all(p.substr(eq + 1), "+", " "));
    }
    return "";
}
void run(const char* name, const std::function<void()>& fn) {
    ++suites;
    try { fn(); std::cout << "PASS " << name << '\n'; }
    catch (const std::exception& e) { ++failures; std::cout << "FAIL " << name << ": " << e.what() << '\n'; }
}

// Independent QR reader: derive reserved regions geometrically, recover both BCH
// copies, unmask, deinterleave, evaluate RS syndromes using log tables, and decode
// the Byte segment. No access to encoder helpers or intermediate codewords.
int remainder(int word, int polynomial, int degree) {
    for (int bit = 30; bit >= degree; --bit) if ((word >> bit) & 1) word ^= polynomial << (bit - degree);
    return word;
}
bool mask(int m, int row, int col) {
    switch (m) {
    case 0: return !((row + col) & 1);
    case 1: return !(row & 1);
    case 2: return col % 3 == 0;
    case 3: return (row + col) % 3 == 0;
    case 4: return !((row / 2 + col / 3) & 1);
    case 5: return (row * col % 2) + (row * col % 3) == 0;
    case 6: return ((row * col % 2) + (row * col % 3)) % 2 == 0;
    default: return ((row + col) % 2 + row * col % 3) % 2 == 0;
    }
}
struct Galois {
    int exp[510]{}, log[256]{};
    Galois() {
        int n = 1;
        for (int i = 0; i < 255; ++i) { exp[i] = n; log[n] = i; n *= 2; if (n >= 256) n ^= 285; }
        for (int i = 255; i < 510; ++i) exp[i] = exp[i - 255];
    }
    int mul(int a, int b) const { return a && b ? exp[log[a] + log[b]] : 0; }
};
std::string decode_qr(const QrMatrix& q) {
    check(q.ok(), "matrix storage valid");
    const int n = q.size, version = (n - 17) / 4;
    check(version >= 1 && version <= 10 && n == version * 4 + 17, "version dimension");
    for (auto v : q.modules) check(v <= 1, "binary modules");
    for (const auto center : {std::pair<int, int>{3, 3}, {n - 4, 3}, {3, n - 4}}) {
        for (int y = -4; y <= 4; ++y) for (int x = -4; x <= 4; ++x) {
            const int xx = center.first + x, yy = center.second + y, d = std::max(std::abs(x), std::abs(y));
            if (xx >= 0 && yy >= 0 && xx < n && yy < n) check(q.at(xx, yy) == (d != 2 && d != 4), "finder and separator");
        }
    }
    const int centers[10][3] = {{0, 0, 0}, {6, 18, 0}, {6, 22, 0}, {6, 26, 0}, {6, 30, 0}, {6, 34, 0}, {6, 22, 38}, {6, 24, 42}, {6, 26, 46}, {6, 28, 50}};
    std::vector<bool> reserved(size_t(n * n));
    for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x)
        reserved[size_t(y * n + x)] = (x <= 8 && y <= 8) || (x >= n - 8 && y <= 8) || (x <= 8 && y >= n - 8) || x == 6 || y == 6;
    if (version > 1) {
        const int count = version < 7 ? 2 : 3;
        for (int i = 0; i < count; ++i) for (int j = 0; j < count; ++j) {
            if ((i == 0 && (j == 0 || j == count - 1)) || (i == count - 1 && j == 0)) continue;
            const int cx = centers[version - 1][i], cy = centers[version - 1][j];
            for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
                reserved[size_t((cy + y) * n + cx + x)] = true;
                check(q.at(cx + x, cy + y) == (std::abs(x) == 2 || std::abs(y) == 2 || (x == 0 && y == 0)), "alignment pattern");
            }
        }
    }
    for (int i = 8; i < n - 8; ++i) { check(q.at(i, 6) == (i % 2 == 0), "horizontal timing"); check(q.at(6, i) == (i % 2 == 0), "vertical timing"); }
    const std::pair<int, int> first_format[] = {{8, 0}, {8, 1}, {8, 2}, {8, 3}, {8, 4}, {8, 5}, {8, 7}, {8, 8}, {7, 8}, {5, 8}, {4, 8}, {3, 8}, {2, 8}, {1, 8}, {0, 8}};
    int format1 = 0, format2 = 0;
    for (int bit = 0; bit < 15; ++bit) {
        format1 |= int(q.at(first_format[bit].first, first_format[bit].second)) << bit;
        format2 |= int(bit < 8 ? q.at(n - bit - 1, 8) : q.at(8, n - 15 + bit)) << bit;
    }
    check(format1 == format2, "both format copies match");
    const int unmasked = format1 ^ 0x5412;
    check(remainder(unmasked, 0x537, 10) == 0 && (unmasked >> 13) == 1, "BCH(15,5) format and ECC L");
    const int selected_mask = (unmasked >> 10) & 7;
    check(q.at(8, n - 8), "fixed dark module");
    if (version >= 7) {
        int v1 = 0, v2 = 0;
        for (int i = 0; i < 18; ++i) {
            const int x = n - 11 + i % 3, y = i / 3;
            v1 |= int(q.at(x, y)) << i; v2 |= int(q.at(y, x)) << i;
            reserved[size_t(y * n + x)] = reserved[size_t(x * n + y)] = true;
        }
        check(v1 == v2 && (v1 >> 12) == version && remainder(v1, 0x1f25, 12) == 0, "both BCH(18,6) version fields");
    }
    std::vector<int> bits; bool upward = true;
    for (int col = n - 1; col > 0; col -= 2) {
        if (col == 6) col = 5;
        for (int row = upward ? n - 1 : 0; row >= 0 && row < n; row += upward ? -1 : 1) for (int x : {col, col - 1}) {
            if (!reserved[size_t(row * n + x)]) bits.push_back(int(q.at(x, row)) ^ int(mask(selected_mask, row, x)));
        }
        upward = !upward;
    }
    const int data_lengths[10][4] = {{19, 0, 0, 0}, {34, 0, 0, 0}, {55, 0, 0, 0}, {80, 0, 0, 0}, {108, 0, 0, 0}, {68, 68, 0, 0}, {78, 78, 0, 0}, {97, 97, 0, 0}, {116, 116, 0, 0}, {68, 68, 69, 69}};
    const int parity_lengths[] = {7, 10, 15, 20, 26, 18, 20, 24, 30, 18};
    std::vector<std::vector<int>> blocks; int total = 0;
    for (int len : data_lengths[version - 1]) if (len) { blocks.emplace_back(size_t(len + parity_lengths[version - 1])); total += len + parity_lengths[version - 1]; }
    check(bits.size() >= size_t(total * 8) && bits.size() < size_t(total * 8 + 8), "raw module/codeword count");
    for (size_t i = size_t(total * 8); i < bits.size(); ++i) check(bits[i] == 0, "zero remainder bits");
    size_t pos = 0;
    const auto byte = [&] { int value = 0; for (int i = 0; i < 8; ++i) value = value * 2 + bits[pos++]; return value; };
    for (int i = 0; i < 116; ++i) for (size_t b = 0; b < blocks.size(); ++b) if (i < data_lengths[version - 1][b]) blocks[b][size_t(i)] = byte();
    for (int i = 0; i < parity_lengths[version - 1]; ++i) for (size_t b = 0; b < blocks.size(); ++b) blocks[b][size_t(data_lengths[version - 1][b] + i)] = byte();
    check(pos == size_t(total * 8), "all data and parity deinterleaved");
    const Galois gf; std::vector<int> data;
    for (size_t b = 0; b < blocks.size(); ++b) {
        for (int root = 0; root < parity_lengths[version - 1]; ++root) {
            int syndrome = 0;
            for (int value : blocks[b]) syndrome = gf.mul(syndrome, gf.exp[root]) ^ value;
            check(syndrome == 0, "RS block syndrome must be zero");
        }
        data.insert(data.end(), blocks[b].begin(), blocks[b].begin() + data_lengths[version - 1][b]);
    }
    pos = 0;
    const auto read = [&](int count) { int value = 0; for (int i = 0; i < count; ++i) { check(pos < data.size() * 8, "segment length bounded"); value = value * 2 + ((data[pos / 8] >> (7 - pos % 8)) & 1); ++pos; } return value; };
    check(read(4) == 4, "Byte mode indicator"); const int count = read(version == 10 ? 16 : 8);
    std::string text;
    for (int i = 0; i < count; ++i) text += char(read(8));
    for (int i = 0; i < 4 && pos < data.size() * 8; ++i) check(read(1) == 0, "terminator");
    while (pos % 8) check(read(1) == 0, "byte alignment padding");
    for (int i = 0; pos < data.size() * 8; ++i) check(read(8) == (i % 2 ? 0x11 : 0xec), "alternating pad codewords");
    return text;
}
void qr_cases() {
    const int capacity[] = {17, 32, 53, 78, 106, 134, 154, 192, 230, 271};
    for (int version = 1; version <= 10; ++version) {
        for (int length : {version == 1 ? 1 : capacity[version - 2] + 1, capacity[version - 1]}) {
            std::string text;
            for (int i = 0; i < length; ++i) text += char(32 + (i * 37 + version) % 94);
            QrMatrix q; check(qr_encode(text, q), "encode capacity boundary"); check(q.size == 17 + 4 * version, "smallest fitting version");
            check(decode_qr(q) == text, "decoded QR payload round trip");
        }
    }
    for (const auto& text : {std::string(), std::string("天翼云盘 / 夸克"), std::string("binary\0bytes", 12), std::string("https://su.quark.cn/4_eMHBJ?token=test&client_id=532")}) {
        QrMatrix q; check(qr_encode(text, q) && decode_qr(q) == text, "arbitrary bytes and UTF-8");
    }
    QrMatrix q; check(qr_encode("a", q), "valid QR before failure"); check(!qr_encode(std::string(272, 'a'), q) && !q.ok() && q.modules.empty(), "overcapacity clears output");
    check(!q.at(-1, -1), "invalid coordinate safe");
    check(qr_encode("damage", q), "valid QR before mutation"); q.modules.back() ^= 1;
    bool rejected = false; try { (void)decode_qr(q); } catch (const std::runtime_error&) { rejected = true; }
    check(rejected, "independent decoder detects damaged RS data");
}
void parser_cases() {
    auto parse = [](const std::string& s, DriveKind k = DriveKind::WebDav) { auto p = cloud_parse_quick_input(s, k); check(p.ok && p.ready_to_connect, "quick input ready"); return p.account; };
    auto a = parse("http://admin:pass@192.168.1.5:5244/dav");
    check(a.kind == DriveKind::WebDav && a.url == "http://192.168.1.5:5244/dav" && a.user == "admin" && a.secret == "pass" && a.name == "AList", "embedded WebDAV credentials");
    a = parse("davs://u:p@nas.local/media"); check(a.url == "https://nas.local/media" && a.user == "u" && a.secret == "p" && a.name == "nas.local", "davs conversion");
    a = parse("dav://u%40mail:p%3Ass%2B%40@nas.local/dav"); check(a.user == "u@mail" && a.secret == "p:ss+@", "percent-decoded userinfo");
    a = parse("u:p@nas.local:19798/media"); check(a.name == "CloudDrive2" && a.url == "http://nas.local:19798/media", "bare userinfo URL");
    a = parse("user:pass@host:5244/dav"); check(a.user == "user" && a.secret == "pass" && a.url == "http://host:5244/dav", "bare userinfo is not a user label");
    a = parse("host:5244"); check(a.url == "http://host:5244", "bare hostname is not a host label");
    a = parse("nas.local:5244/dav?x=1", DriveKind::Quark); check(a.kind == DriveKind::WebDav && a.url == "http://nas.local:5244/dav?x=1", "bare URL query is not a raw Cookie");
    a = parse("192.168.1.5:5244"); check(a.url == "http://192.168.1.5:5244" && a.secret.empty(), "bare IP and port");
    a = parse("http://192.168.1.5:5244/dav"); check(a.kind == DriveKind::WebDav, "plain HTTP DAV");
    a = parse("　地址：https://nas.local/dav\r\n账号：admin\r\n密码：p:a=ss\r\n备注：家庭媒体　");
    check(a.url == "https://nas.local/dav" && a.user == "admin" && a.secret == "p:a=ss" && a.name == "家庭媒体", "Chinese multiline labels");
    a = parse("server: nas.local:5005/media\nusername: alice\npassword: secret\nname: Home NAS"); check(a.user == "alice" && a.secret == "secret" && a.name == "Home NAS", "English share block");
    a = parse("https://nas.local/dav\n用户名：alice\n口令：secret\n名称：媒体"); check(a.secret == "secret" && a.name == "媒体", "unlabelled URL with labelled credentials");
    for (const auto& pair : std::vector<std::pair<std::string, DriveKind>>{{"https://drive.quark.cn/api", DriveKind::Quark}, {"https://pc-api.uc.cn/api", DriveKind::UC}, {"https://webapi.115.com/files", DriveKind::Pan115}, {"https://cloud.189.cn/api", DriveKind::Cloud189}, {"https://openapi.alipan.com/api", DriveKind::Alipan}, {"https://api.aliyundrive.com/", DriveKind::Alipan}, {"https://pan.baidu.com/api", DriveKind::Baidu}, {"https://open-api.123pan.com/api", DriveKind::Pan123}, {"https://api-drive.mypikpak.net/api", DriveKind::PikPak}, {"https://graph.microsoft.com/v1.0/me", DriveKind::OneDrive}, {"https://onedrive.live.com/", DriveKind::OneDrive}}) {
        const bool bearer = pair.second == DriveKind::Alipan || pair.second == DriveKind::Pan115 || pair.second == DriveKind::Baidu || pair.second == DriveKind::Pan123 || pair.second == DriveKind::PikPak || pair.second == DriveKind::OneDrive;
        for (bool cmd : {false, true}) {
            const std::string q = cmd ? "\"" : "'", cont = cmd ? " ^\r\n  " : " \\\n  ";
            const auto command = "curl " + q + pair.first + (cmd ? "?a=1^&b=2" : "?a=1&b=2") + q + cont + "-H " + q + "Cookie: copied=value; other=2" + q + cont + "-H " + q + "Authorization: Bearer api-token" + q + cont + "-H " + q + "User-Agent: Desktop Browser" + q;
            a = parse(command); check(a.kind == pair.second && a.secret == (bearer ? "api-token" : "copied=value; other=2") && a.extra == "Desktop Browser" && a.url.empty(), "cURL provider and credentials");
        }
    }
    a = parse("curl 'https://nas.local/dav' -H 'Authorization: Basic YWRtaW46cGFzcw==' -H 'User-Agent: Test Browser'"); check(a.user == "admin" && a.secret == "pass" && a.extra == "Test Browser", "cURL Basic WebDAV");
    a = parse("curl \"http://127.0.0.1:5244/dav\" ^\r\n -H \"Authorization: Bearer dav-token\""); check(a.kind == DriveKind::WebDav && a.secret == "dav-token", "CMD cURL DAV Bearer");
    a = parse("curl 'http://admin:pass@nas.local/dav' --header='Accept: */*'"); check(a.user == "admin" && a.secret == "pass", "cURL embedded userinfo");
    a = parse("curl.exe\t'https://webapi.115.com/files' -b 'UID=a; CID=b; SEID=c' --data-raw '{\"url\":\"https://irrelevant.example/\"}'"); check(a.kind == DriveKind::Pan115 && a.secret == "UID=a; CID=b; SEID=c", "cURL Cookie argument and ignored request body");
    a = parse("http://[::1]:5005/media"); check(a.url == "http://[::1]:5005/media" && a.name == "[::1]", "IPv6 WebDAV");
    a = parse("Cookie: __puus=one; __pus=two"); check(a.kind == DriveKind::Quark && a.secret == "__puus=one; __pus=two", "Quark Cookie header");
    a = parse("__pus=one; x=2"); check(a.kind == DriveKind::Quark, "raw Quark Cookie");
    for (const auto* cookie : {"COOKIE_LOGIN_USER=one; x=2", "SSON=one"}) check(parse(cookie).kind == DriveKind::Cloud189, "raw Cloud189 cookie");
    a = parse("UID=one; CID=two; SEID=three"); check(a.kind == DriveKind::Pan115, "raw 115 cookie");
    check(parse("eyJhbGciOiJub25lIn0.payload.sig").kind == DriveKind::Alipan, "JWT default");
    a = parse("Bearer eyJtest.payload.sig", DriveKind::OneDrive); check(a.kind == DriveKind::OneDrive && a.secret == "eyJtest.payload.sig", "JWT Bearer fallback");
    check(parse("eyJtest.payload.sig", DriveKind::UC).kind == DriveKind::Alipan, "Cookie-only fallback is not Bearer");
    check(parse("Bearer eyJtest.payload.sig=", DriveKind::UC).kind == DriveKind::Alipan, "JWT padding is not a Cookie");
    a = parse("token: Bearer eyJtest.payload.sig=", DriveKind::Quark); check(a.kind == DriveKind::Alipan && a.secret == "eyJtest.payload.sig=", "labelled JWT fallback");
    a = {}; a.id = " id "; a.url = " davs://u:p@host.local/dav "; a.name = " "; a.user = " u "; a.secret = " p "; a.extra = " x "; a.root_id = " root ";
    cloud_normalize_account(a); check(a.id == "id" && a.name == "host.local" && a.extra == "x" && a.root_id == "root", "all account fields trimmed");
    for (const auto* invalid : {"", "hello", "javascript:alert(1)", "file:///C:/secret", "ftp://nas.local/dav", "data:text/html,x", "http://", "http://u:p%0D%0AX:evil@host/dav", "192.168.1.5:99999", "http://nas.local:99999/dav", "http://nas.local:invalid/dav", "http://[bad:ipv6]/dav", "curl 'file:///x' -H 'Authorization: Bearer token'", "curl 'https://x' -H 'Cookie: a=b\r\nInjected: x'", "curl 'https://x"})
        check(!cloud_parse_quick_input(invalid).ok, "unsafe or incomplete paste rejected");
    a = parse("curl 'https://quark.cn.evil.example/path' -H 'Authorization: Bearer test'"); check(a.kind == DriveKind::WebDav, "host detection uses domain boundary");
}
void portal_cases() {
    const char* portals[] = {"", "https://www.alipan.com/", "https://pan.quark.cn/", "https://drive.uc.cn/", "https://115.com/", "https://cloud.189.cn/", "https://pan.baidu.com/", "https://www.123pan.com/", "https://mypikpak.com/", "https://onedrive.live.com/"};
    for (int i = 0; i < kDriveKindCount; ++i) {
        const auto k = static_cast<DriveKind>(i);
        check(std::string(cloud_login_portal_url(k)) == portals[i], "official portal");
        check(cloud_qr_supported(k) == (i == 2 || i == 3 || i == 5), "only supported QR providers");
    }
    check(!cloud_qr_supported(static_cast<DriveKind>(99)) && std::string(cloud_login_portal_url(static_cast<DriveKind>(99))).empty(), "unknown kind safe");
}

#ifndef JY_CLOUD_AUTH_LIVE
struct Expected { std::string method, prefix; Resp response; std::function<void(const HttpReq&)> inspect; };
std::deque<Expected> pending;
std::function<Resp(const HttpReq&)> discovery;
void expect(std::string method, std::string url, std::string body, HeaderList headers = {}, std::function<void(const HttpReq&)> inspect = {}, int status = 200) {
    Resp r; r.status = status; r.body = std::move(body); r.headers = std::move(headers);
    pending.push_back({std::move(method), std::move(url), std::move(r), std::move(inspect)});
}
void drained() { check(pending.empty(), "all expected HTTP requests consumed"); }
void cookie_contains(const HttpReq& req, const char* value) { check(header(req.headers, "Cookie").find(value) != std::string::npos, "same-session Cookie forwarded"); }
void quark_uc_case(DriveKind kind) {
    const bool uc = kind == DriveKind::UC;
    const std::string base = uc ? "https://api.open.uc.cn" : "https://uop.quark.cn", portal = uc ? "https://drive.uc.cn" : "https://pan.quark.cn", drive = uc ? "https://pc-api.uc.cn" : "https://drive.quark.cn";
    const std::string id = uc ? "381" : "532", token = "token+ /?";
    expect("GET", base + "/cas/ajax/getTokenForQrcodeLogin?client_id=" + id + "&v=1.2&request_id=", R"({"status":2000000,"data":{"members":{"token":"token+ /?"}}})", {{"Set-Cookie", "login=anon; Path=/; HttpOnly"}, {"set-cookie", "keep=first; Secure"}}, [&](const HttpReq& req) {
        check(header(req.headers, "Referer") == portal + '/', "provider Referer"); check(header(req.headers, "Cookie").empty(), "new login jar empty");
    });
    CloudQrSession s; std::string note; CloudAccount a; a.secret = "preserve";
    check(cloud_qr_start(kind, s, note) && note.empty() && s.kind == kind && s.token == token, "QR start");
    check(decode_qr(s.qr) == s.qr_url && s.qr_url.find("token=token%2B%20%2F%3F") != s.qr_url.npos, "exact escaped scan content");
    check(s.poll_interval_ms == (uc ? 1000 : 2000), "provider polling interval");
    const auto inspect_poll = [&](const HttpReq& req) {
        cookie_contains(req, "login=anon"); const auto args = uc ? req.body : req.url.substr(req.url.find('?') + 1);
        check(form_value(args, "client_id") == id && form_value(args, "token") == token && !form_value(args, "request_id").empty(), "poll exact fields");
        if (uc) check(header(req.headers, "Content-Type") == "application/x-www-form-urlencoded", "UC form POST");
    };
    expect(uc ? "POST" : "GET", base + "/cas/ajax/getServiceTicketByQrcodeToken", R"({"status":50004001})", {}, inspect_poll);
    check(cloud_qr_poll(s, a, note) == QrPollState::Waiting && a.secret == "preserve", "waiting preserves account");
    expect(uc ? "POST" : "GET", base + "/cas/ajax/getServiceTicketByQrcodeToken", R"({"status":2000000,"data":{"members":{"service_ticket":"ticket+/"}}})", {}, inspect_poll);
    expect("GET", portal + "/account/info?st=ticket%2B%2F", R"({"success":true})", {{"Set-Cookie", "login=confirmed; HttpOnly"}, {"Set-Cookie", "__pus=account; Path=/"}}, [](const HttpReq& req) { cookie_contains(req, "keep=first"); });
    expect("GET", drive + "/1/clouddrive/file/sort?pr=" + (uc ? "UCBrowser" : "ucpro") + "&fr=pc&pdir_fid=0&_page=1&_size=1", R"({"status":200,"code":0,"data":{"list":[]}})", {{"Set-Cookie", "__puus=drive-session; Secure"}}, [](const HttpReq& req) { cookie_contains(req, "login=confirmed"); cookie_contains(req, "__pus=account"); check(header(req.headers, "Cookie").find("login=anon") == std::string::npos, "updated cookie replaces earlier value"); });
    check(cloud_qr_poll(s, a, note) == QrPollState::Confirmed && a.kind == kind && a.secret == "login=confirmed; keep=first; __pus=account; __puus=drive-session", "confirmed complete Cookie jar");
    check(a.name == (uc ? "UC网盘" : "夸克网盘"), "confirmed account name");
    expect(uc ? "POST" : "GET", base + "/cas/ajax/getServiceTicketByQrcodeToken", R"({"status":50004002})");
    check(cloud_qr_poll(s, a, note) == QrPollState::Expired, "provider expiry"); drained();
}
CloudQrSession start189() {
    expect("GET", "https://cloud.189.cn/api/portal/loginUrl.action?redirectURL=", "", {{"Location", "https://open.e.189.cn/first"}, {"Set-Cookie", "route=one; Path=/"}}, {}, 302);
    expect("GET", "https://open.e.189.cn/first", "", {{"Location", "/api/logbox/separate/web/index.html?appId=cloud&lt=LT%2B%2F&reqId=old"}, {"Set-Cookie", "session=anonymous; HttpOnly"}}, [](const HttpReq& req) { cookie_contains(req, "route=one"); }, 302);
    expect("GET", "https://open.e.189.cn/api/logbox/separate/web/index.html?appId=cloud", "<html>login</html>", {}, [](const HttpReq& req) { cookie_contains(req, "session=anonymous"); });
    expect("POST", "https://open.e.189.cn/api/logbox/oauth2/appConf.do", R"({"result":0,"data":{"appKey":"cloud","reqId":"configured","returnUrl":"https://cloud.189.cn/callback?a=b&c=d","paramId":"param+/","state":"s&1","isOauth2":true}})", {}, [](const HttpReq& req) {
        check(req.body == "version=2.0&appKey=cloud" && header(req.headers, "lt") == "LT+/" && header(req.headers, "reqId") == "old", "Cloud189 appConf and session headers");
    });
    expect("POST", "https://open.e.189.cn/api/logbox/oauth2/getUUID.do", R"({"result":0,"uuid":"https://open.e.189.cn/scan?uuid=exact+raw","encryuuid":"encrypted+/","encodeuuid":"WRONG-URL-ENCODED-VALUE"})", {}, [](const HttpReq& req) {
        check(req.body == "appId=cloud" && header(req.headers, "lt") == "LT+/" && header(req.headers, "reqId") == "old", "Cloud189 UUID landing-page session");
    });
    CloudQrSession s; std::string err;
    check(cloud_qr_start(DriveKind::Cloud189, s, err), "Cloud189 start"); check(s.poll_interval_ms == 3000 && s.qr_url == "https://open.e.189.cn/scan?uuid=exact+raw" && decode_qr(s.qr) == s.qr_url, "encode exact uuid, not image endpoint or encodeuuid");
    return s;
}
void inspect189(const HttpReq& req) {
    check(header(req.headers, "REQID") == "configured", "Cloud189 polling REQID");
    check(form_value(req.body, "uuid") == "https://open.e.189.cn/scan?uuid=exact+raw" && form_value(req.body, "encryuuid") == "encrypted+/", "Cloud189 UUID form");
    check(form_value(req.body, "returnUrl") == "https%3A%2F%2Fcloud.189.cn%2Fcallback%3Fa%3Db%26c%3Dd", "Cloud189 returnUrl double encoding");
    check(form_value(req.body, "appId") == "cloud" && form_value(req.body, "state") == "s&1" && form_value(req.body, "paramId") == "param+/", "Cloud189 app configuration fields");
    check(form_value(req.body, "clientType") == "1" && form_value(req.body, "isOauth2") == "true" && form_value(req.body, "cb_SaveName") == "0", "Cloud189 flags and JS boolean serialization");
    check(form_value(req.body, "timeStamp").size() == 13 && form_value(req.body, "date").size() >= 19, "Cloud189 time fields");
    cookie_contains(req, "route=one"); cookie_contains(req, "session=anonymous");
}
void cloud189_case() {
    auto s = start189(); CloudAccount a; std::string note;
    const std::string endpoint = "https://open.e.189.cn/api/logbox/oauth2/qrcodeLoginState.do";
    for (const auto& p : std::vector<std::pair<int, QrPollState>>{{-10600, QrPollState::Waiting}, {-11002, QrPollState::Scanned}, {-11001, QrPollState::Expired}, {-20099, QrPollState::Expired}, {-134, QrPollState::Error}}) {
        expect("POST", endpoint, '{' + std::string(p.first == -20099 ? "\"result\":" : "\"status\":") + std::to_string(p.first) + '}', {}, inspect189);
        check(cloud_qr_poll(s, a, note) == p.second, "Cloud189 poll state mapping");
        if (p.first == -134) check(note == "需要额外安全验证，请改用浏览器登录", "extra verification actionable error");
    }
    expect("POST", endpoint, R"({"status":0,"redirectUrl":"https://open.e.189.cn/exchange?ticket=opaque"})", {}, inspect189);
    expect("GET", "https://open.e.189.cn/exchange?ticket=opaque", "", {{"Location", "https://cloud.189.cn/callback"}, {"Set-Cookie", "SSON=confirmed; Domain=.189.cn"}}, [](const HttpReq& req) { cookie_contains(req, "route=one"); }, 302);
    expect("GET", "https://cloud.189.cn/callback", "", {{"Location", "/web/main/"}, {"Set-Cookie", "COOKIE_LOGIN_USER=user; Path=/"}}, [](const HttpReq& req) { cookie_contains(req, "SSON=confirmed"); }, 302);
    expect("GET", "https://cloud.189.cn/web/main/", "<html>drive</html>", {{"Set-Cookie", "route=two; Path=/"}}, [](const HttpReq& req) { cookie_contains(req, "COOKIE_LOGIN_USER=user"); });
    check(cloud_qr_poll(s, a, note) == QrPollState::Confirmed && a.kind == DriveKind::Cloud189 && a.name == "天翼云盘", "Cloud189 confirmed");
    check(a.secret == "route=two; session=anonymous; SSON=confirmed; COOKIE_LOGIN_USER=user", "all redirect cookies merged");
    s.aux5 = "1"; check(cloud_qr_poll(s, a, note) == QrPollState::Expired, "Cloud189 240s lifetime local bound"); drained();
}
void error_cases() {
    CloudQrSession s; CloudAccount a; std::string note;
    check(!cloud_qr_start(DriveKind::Pan115, s, note) && !s.qr.ok(), "unsupported QR provider");
    check(cloud_qr_poll(s, a, note) == QrPollState::Error, "empty login session");
    expect("GET", "https://uop.quark.cn/", "<html>blocked</html>"); check(!cloud_qr_start(DriveKind::Quark, s, note), "malformed login response");
    expect("GET", "https://uop.quark.cn/", R"({"status":123,"message":"secret-server-detail"})"); check(!cloud_qr_start(DriveKind::Quark, s, note) && note.find("secret-server-detail") == note.npos, "provider error not echoed");
    expect("GET", "https://cloud.189.cn/", "", {{"Location", "https://attacker.example/steal"}, {"Set-Cookie", "secret=token; Path=/"}}, {}, 302);
    check(!cloud_qr_start(DriveKind::Cloud189, s, note) && s.cookies.empty(), "external redirect rejected before cookie forwarding");
    expect("GET", "https://cloud.189.cn/", "", {{"Location", "http://cloud.189.cn/unsafe"}}, {}, 302);
    check(!cloud_qr_start(DriveKind::Cloud189, s, note), "HTTPS downgrade rejected");
    s.kind = DriveKind::Quark; s.token = "pending";
    expect("GET", "https://uop.quark.cn/", R"({"status":2000000,"data":{"members":{"service_ticket":"bad"}}})");
    expect("GET", "https://pan.quark.cn/account/info?st=bad", R"({"success":false})", {{"Set-Cookie", "anonymous=not-authenticated"}});
    a.secret = "original"; check(cloud_qr_poll(s, a, note) == QrPollState::Error && a.secret == "original", "failed exchange never returns anonymous credentials");
    platform_set_io_cancelled(true);
    check(!cloud_qr_start(DriveKind::UC, s, note) && note == "操作已取消", "start cancellation");
    check(cloud_discover_local_webdav().empty(), "discovery cancellation");
    platform_set_io_cancelled(false); drained();
}
void discovery_case() {
    std::atomic<int> active{0}, peak{0}, calls{0}; std::atomic<bool> fields_ok{true};
    discovery = [&](const HttpReq& req) {
        ++calls; const int n = ++active; int previous = peak.load(); while (previous < n && !peak.compare_exchange_weak(previous, n)) {}
        if (req.method != "PROPFIND" || header(req.headers, "Depth") != "0" || req.follow_redirects || req.timeout_ms != 500 || req.url.find("http://127.0.0.1:") != 0) fields_ok = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(480)); --active;
        Resp r; r.status = req.url.find(":5244/") != req.url.npos ? 207 : req.url.find(":19798/") != req.url.npos ? 401 : req.url.find(":5005/") != req.url.npos ? 200 : 404; return r;
    };
    const auto start = Clock::now(); const auto hits = cloud_discover_local_webdav(); const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count(); discovery = {};
    check(fields_ok && calls == 5 && peak == 5, "all five probes concurrent with strict request settings");
    check(ms < 600 && hits.size() == 3, "discovery completes below 600ms");
    check(!hits[0].needs_auth && hits[1].needs_auth && !hits[2].needs_auth && hits[0].name == "本机 AList / OpenList", "207/401/200 hits and stable order");
    std::cout << "  discovery mock latency=" << ms << "ms\n";
}
void fallback_case() {
    CloudAccount a; a.kind = DriveKind::WebDav; a.url = "http://nas.local:5244"; a.user = "admin"; a.secret = "secret"; int count = -1; std::string err;
    for (int status : {404, 405, 200}) {
        expect("PROPFIND", a.url + '/', status == 200 ? "" : "not found", {}, {}, status);
        expect("PROPFIND", a.url + "/dav/", "<d:multistatus xmlns:d=\"DAV:\"/>", {}, [](const HttpReq& req) { check(header(req.headers, "Authorization") == "Basic YWRtaW46c2VjcmV0", "DAV fallback keeps credentials"); }, 207);
        check(cloud_test(a, count, err) && count == 0 && err.empty(), "bare-host test discovers /dav after 404/405/empty XML");
    }
    expect("PROPFIND", a.url + '/', "", {}, {}, 401); check(!cloud_test(a, count, err) && count == 0, "no fallback on authentication failure");
    expect("PROPFIND", a.url + '/', "", {}, {}, 404); check(!cloud_list(a, "", true).ok(), "cloud_list remains strict");
    a.url += "/custom/"; expect("PROPFIND", a.url, "", {}, {}, 404); check(!cloud_test(a, count, err), "explicit mount never changed"); drained();
}
#else
void live_start() {
    for (auto k : {DriveKind::Quark, DriveKind::UC, DriveKind::Cloud189}) run(drive_meta(k).id, [k] {
        CloudQrSession s; std::string err; const auto start = Clock::now();
        const bool ok = cloud_qr_start(k, s, err);
        std::cout << "  anonymous start=" << (ok ? "ok" : "failed") << " elapsed=" << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count() << "ms";
        if (!ok) std::cout << " error=" << err;
        std::cout << '\n'; check(ok, "live QR start");
        check(decode_qr(s.qr) == s.qr_url, "live scan payload decodes");
        std::cout << "  QR version=" << (s.qr.size - 17) / 4 << " payload_bytes=" << s.qr_url.size() << " cookies=" << s.cookies.size() << '\n';
    });
}
#ifdef _WIN32
struct Listener {
    SOCKET sock = INVALID_SOCKET; std::thread worker; std::atomic<bool> valid{false};
    bool start(int port, int status) {
        sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); if (sock == INVALID_SOCKET) return false;
        BOOL exclusive = TRUE; setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof exclusive);
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); addr.sin_port = htons(static_cast<u_short>(port));
        if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(sock, 1) != 0) { closesocket(sock); sock = INVALID_SOCKET; return false; }
        worker = std::thread([this, status] {
            fd_set set; FD_ZERO(&set); FD_SET(sock, &set); timeval deadline{3, 0};
            if (select(0, &set, nullptr, nullptr, &deadline) <= 0) return;
            const SOCKET peer = accept(sock, nullptr, nullptr); if (peer == INVALID_SOCKET) return;
            DWORD timeout = 1000; setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
            std::string request; char buf[4096];
            while (request.find("\r\n\r\n") == request.npos) { const int n = recv(peer, buf, sizeof buf, 0); if (n <= 0) break; request.append(buf, size_t(n)); }
            const auto low = lower_ascii(request); valid = starts_with(request, "PROPFIND ") && low.find("depth: 0") != low.npos;
            const std::string response = "HTTP/1.1 " + std::to_string(status) + (status == 207 ? " Multi-Status" : " Unauthorized") + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(peer, response.data(), int(response.size()), 0); shutdown(peer, SD_BOTH); closesocket(peer);
        });
        return true;
    }
    ~Listener() { if (worker.joinable()) worker.join(); if (sock != INVALID_SOCKET) closesocket(sock); }
};
void real_discovery() {
    WSADATA data{}; check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock startup");
    {
        Listener open, auth;
        check(open.start(5244, 207) && auth.start(19798, 401), "temporary loopback ports available");
        const auto begin = Clock::now(); const auto hits = cloud_discover_local_webdav(); const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count();
        bool found_open = false, found_auth = false;
        for (const auto& h : hits) { if (h.url == "http://127.0.0.1:5244/dav/") found_open = !h.needs_auth; if (h.url == "http://127.0.0.1:19798/dav/") found_auth = h.needs_auth; }
        std::cout << "  real loopback latency=" << ms << "ms hits=" << hits.size() << '\n';
        check(found_open && found_auth && open.valid && auth.valid, "real PROPFIND listeners discovered 207 and 401");
        check(ms < 600, "real loopback discovery below 600ms");
    }
    WSACleanup();
}
#endif
#endif
} // namespace test

namespace jy { float playback_speed() { return 1.0f; } }
#ifndef JY_CLOUD_AUTH_LIVE
namespace jy {
Resp http_request(const HttpReq& req) {
    if (test::discovery) return test::discovery(req);
    test::check(!test::pending.empty(), "unexpected HTTP request");
    auto expected = std::move(test::pending.front()); test::pending.pop_front();
    test::check(req.method == expected.method && req.url.compare(0, expected.prefix.size(), expected.prefix) == 0, "HTTP method and URL");
    test::check(!req.follow_redirects && req.max_bytes <= 8u * 1024u * 1024u && req.timeout_ms <= 15000, "explicit redirects and bounded request");
    if (expected.inspect) expected.inspect(req);
    return expected.response;
}
std::string data_dir() { return std::filesystem::temp_directory_path().u8string(); }
} // namespace jy
#endif
int main(int argc, char** argv) {
    using namespace test;
#ifdef _WIN32
    _putenv_s("JY_CLOUD_MIN_INTERVAL_MS", "0");
#else
    setenv("JY_CLOUD_MIN_INTERVAL_MS", "0", 1);
#endif
    if (argc > 2 && std::string(argv[1]) == "--dump-qr") {
        for (int v = 1; v <= 10; ++v) {
            const int lengths[] = {1, 18, 33, 54, 79, 107, 135, 155, 193, 231};
            const std::string payload(size_t(lengths[v - 1]), 'Q'); QrMatrix q; qr_encode(payload, q);
            std::ofstream file(std::filesystem::u8path(argv[2]) / ("v" + std::to_string(v) + ".pbm"));
            const int dim = q.size + 8; file << "P1\n" << dim << ' ' << dim << '\n';
            for (int y = -4; y < q.size + 4; ++y) { for (int x = -4; x < q.size + 4; ++x) file << (q.at(x, y) ? '1' : '0') << ' '; file << '\n'; }
            check(bool(file), "write optional QR verification artifact");
        }
        return 0;
    }
#ifdef JY_CLOUD_AUTH_LIVE
    if (argc > 1 && std::string(argv[1]) == "--live") live_start();
#ifdef _WIN32
    else if (argc > 1 && std::string(argv[1]) == "--discover") run("real loopback discovery", real_discovery);
#endif
    else { std::cout << "Choose --live (anonymous QR generation) or --discover (temporary loopback DAV).\n"; return 2; }
#else
    run("QR versions 1..10 BCH, RS syndromes, payload and boundaries", qr_cases);
    run("smart paste, normalization and unsafe inputs", parser_cases);
    run("official portals and provider support", portal_cases);
    run("Quark Waiting -> Confirmed and Cookie bootstrap", [] { quark_uc_case(DriveKind::Quark); });
    run("UC POST Waiting -> Confirmed and Cookie bootstrap", [] { quark_uc_case(DriveKind::UC); });
    run("Cloud189 Waiting -> Scanned -> Confirmed redirects", cloud189_case);
    run("login failures, redirect isolation and cancellation", error_cases);
    run("five parallel discovery probes", discovery_case);
    run("bare-host DAV fallback and strict listings", fallback_case);
#endif
    std::cout << suites - failures << '/' << suites << " suites passed; " << assertions << " assertions; " << failures << " failures\n";
    return failures ? 1 : 0;
}
