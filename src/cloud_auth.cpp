#include "cloud_auth.h"
#include "json.h"
#include "text.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <future>
#include <limits>
#include <random>

namespace jy {
namespace {
// ISO/IEC 18004, level L. V10 has two 68-byte and two 69-byte data blocks.
constexpr int qr_data[] = {0, 19, 34, 55, 80, 108, 136, 156, 194, 232, 274};
constexpr int qr_ecc[] = {0, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18};
constexpr int qr_blocks[] = {0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4};
uint8_t gf_mul(uint8_t a, uint8_t b) {
    unsigned x = a, y = b, product = 0;
    while (y) { if (y & 1) product ^= x; y >>= 1; x <<= 1; if (x & 256) x ^= 0x11d; }
    return uint8_t(product);
}
std::vector<uint8_t> rs_parity(const std::vector<uint8_t>& data, int degree) {
    std::vector<uint8_t> generator{1}; uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        std::vector<uint8_t> next(generator.size() + 1);
        for (size_t j = 0; j < generator.size(); ++j) { next[j] ^= generator[j]; next[j + 1] ^= gf_mul(generator[j], root); }
        generator = std::move(next); root = gf_mul(root, 2);
    }
    auto remainder = data; remainder.resize(data.size() + size_t(degree));
    for (size_t i = 0; i < data.size(); ++i) {
        const uint8_t factor = remainder[i];
        for (size_t j = 0; j < generator.size(); ++j) remainder[i + j] ^= gf_mul(generator[j], factor);
    }
    return {remainder.end() - degree, remainder.end()};
}
bool mask_bit(int mask, int x, int y) {
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}
struct QrBuilder {
    int size;
    std::vector<uint8_t> modules, reserved;
    explicit QrBuilder(int version) : size(17 + version * 4), modules(size_t(size * size)), reserved(modules.size()) {}
    void set(int x, int y, bool dark) { const size_t i = size_t(y * size + x); modules[i] = uint8_t(dark); reserved[i] = 1; }
    void finder(int cx, int cy) {
        for (int dy = -4; dy <= 4; ++dy) for (int dx = -4; dx <= 4; ++dx) {
            const int x = cx + dx, y = cy + dy, d = std::max(std::abs(dx), std::abs(dy));
            if (x >= 0 && x < size && y >= 0 && y < size) set(x, y, d != 2 && d != 4);
        }
    }
    void format(int mask) {
        const int data = 8 | mask; int rem = data;
        for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        const int bits = ((data << 10) | rem) ^ 0x5412;
        const auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
        for (int i = 0; i <= 5; ++i) set(8, i, bit(i));
        set(8, 7, bit(6)); set(8, 8, bit(7)); set(7, 8, bit(8));
        for (int i = 9; i < 15; ++i) set(14 - i, 8, bit(i));
        for (int i = 0; i < 8; ++i) set(size - 1 - i, 8, bit(i));
        for (int i = 8; i < 15; ++i) set(8, size - 15 + i, bit(i));
        set(8, size - 8, true);
    }
    void patterns(int version) {
        for (int i = 0; i < size; ++i) { set(6, i, i % 2 == 0); set(i, 6, i % 2 == 0); }
        finder(3, 3); finder(size - 4, 3); finder(3, size - 4);
        if (version > 1) {
            // V2..6: two centers. V7..10: three centers, including timing-line crossings.
            const std::vector<int> centers = version < 7 ? std::vector<int>{6, size - 7} : std::vector<int>{6, 2 * version + 8, size - 7};
            for (size_t j = 0; j < centers.size(); ++j) for (size_t i = 0; i < centers.size(); ++i) {
                if ((i == 0 && j == 0) || (i == 0 && j == centers.size() - 1) || (i == centers.size() - 1 && j == 0)) continue;
                for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx)
                    set(centers[i] + dx, centers[j] + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
            }
        }
        format(0);
        if (version >= 7) {
            int rem = version;
            for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1f25);
            const int bits = (version << 12) | rem;
            for (int i = 0; i < 18; ++i) { const int a = size - 11 + i % 3, b = i / 3; set(a, b, (bits >> i) & 1); set(b, a, (bits >> i) & 1); }
        }
    }
    int penalty() const {
        int score = 0, dark = 0;
        for (int axis = 0; axis < 2; ++axis) for (int row = 0; row < size; ++row) {
            int last = -1, run = 0, window = 0;
            for (int col = 0; col < size; ++col) {
                const int v = modules[size_t(axis ? col * size + row : row * size + col)];
                if (v == last) { if (++run == 5) score += 3; else if (run > 5) ++score; }
                else { last = v; run = 1; }
                window = ((window << 1) | v) & 0x7ff;
                if (col >= 10 && (window == 0x05d || window == 0x5d0)) score += 40;
            }
        }
        for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
            const size_t i = size_t(y * size + x); dark += modules[i];
            if (x && y && modules[i] == modules[i - 1] && modules[i] == modules[i - size] && modules[i] == modules[i - size - 1]) score += 3;
        }
        return score + (std::abs(dark * 20 - size * size * 10) / (size * size)) * 10;
    }
};

std::string tidy(std::string s) {
    s = trim(s);
    while (starts_with(s, "\xef\xbb\xbf") || starts_with(s, "　")) s = trim(s.substr(3));
    while (ends_with(s, "　")) s = trim(s.substr(0, s.size() - 3));
    return s;
}
std::string unquote(std::string s) {
    s = tidy(std::move(s));
    if (s.size() >= 2 && ((s.front() == '\'' && s.back() == '\'') || (s.front() == '"' && s.back() == '"'))) s = s.substr(1, s.size() - 2);
    return s;
}
bool clean_value(const std::string& s) { return std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; }); }
std::string authority(const std::string& url) {
    const auto start = url.find("://");
    return start == url.npos ? "" : url.substr(start + 3, url.find_first_of("/?#", start + 3) - start - 3);
}
std::string hostname(const std::string& url) {
    auto host = lower_ascii(authority(url));
    const auto at = host.rfind('@'); if (at != host.npos) host.erase(0, at + 1);
    if (!host.empty() && host.front() == '[') return host.substr(0, host.find(']') + 1);
    return host.substr(0, host.find(':'));
}
bool domain(const std::string& host, const std::string& suffix) { return host == suffix || (host.size() > suffix.size() && ends_with(host, ('.' + suffix).c_str())); }
bool plausible_bare_url(const std::string& url) {
    if (url.empty() || url.find("://") != url.npos || !clean_value(url) || url.find_first_of(" \\<>\"'") != url.npos) return false;
    auto auth = url.substr(0, url.find_first_of("/?#"));
    const auto at = auth.rfind('@'); if (at != auth.npos) auth.erase(0, at + 1);
    if (auth.empty()) return false;
    if (auth.front() == '[') return auth.find(']') != auth.npos;
    const auto colon = auth.find(':');
    if (colon != auth.npos) {
        const auto port = auth.substr(colon + 1); unsigned n = 0;
        const auto p = std::from_chars(port.data(), port.data() + port.size(), n);
        if (port.empty() || p.ec != std::errc() || p.ptr != port.data() + port.size() || n == 0 || n > 65535) return false;
        auth.resize(colon);
    }
    return !auth.empty() && std::all_of(auth.begin(), auth.end(), [](unsigned char c) { return ascii_letter(c) || (c >= '0' && c <= '9') || c == '-' || c == '.'; });
}
bool valid_dav(const CloudAccount& a) {
    if (!is_safe_http_url(a.url) || !clean_value(a.user) || !clean_value(a.secret)) return false;
    const auto host = authority(a.url);
    if (host.find_first_of("@%") != host.npos) return false;
    if (host.empty() || host.front() != '[') return plausible_bare_url(host);
    const auto close = host.find(']');
    if (close == host.npos || close <= 1) return false;
    if (!std::all_of(host.begin() + 1, host.begin() + close, [](unsigned char c) { return c == ':' || c == '.' || (c >= '0' && c <= '9') || (ascii_lower(c) >= 'a' && ascii_lower(c) <= 'f'); })) return false;
    return close + 1 == host.size() || (host[close + 1] == ':' && plausible_bare_url("ipv6" + host.substr(close + 1)));
}
DriveKind detect_kind(const std::string& url) {
    const auto h = hostname(url);
    if (domain(h, "quark.cn")) return DriveKind::Quark;
    if (domain(h, "uc.cn")) return DriveKind::UC;
    if (domain(h, "115.com")) return DriveKind::Pan115;
    if (domain(h, "189.cn")) return DriveKind::Cloud189;
    if (domain(h, "alipan.com") || domain(h, "aliyundrive.com")) return DriveKind::Alipan;
    if (domain(h, "pan.baidu.com")) return DriveKind::Baidu;
    if (domain(h, "123pan.com") || domain(h, "123pan.cn")) return DriveKind::Pan123;
    if (domain(h, "mypikpak.com") || domain(h, "mypikpak.net")) return DriveKind::PikPak;
    if (h == "graph.microsoft.com" || domain(h, "onedrive.com") || h == "onedrive.live.com" || domain(h, "1drv.com")) return DriveKind::OneDrive;
    return DriveKind::WebDav;
}
bool bearer_kind(DriveKind k) {
    return k == DriveKind::Alipan || k == DriveKind::Pan115 || k == DriveKind::Baidu || k == DriveKind::Pan123 || k == DriveKind::PikPak || k == DriveKind::OneDrive;
}
bool cookie_key(const std::string& cookie, const char* key) {
    for (const auto& part : split(cookie, ";")) if (starts_with(trim(part), key)) return true;
    return false;
}
DriveKind cookie_kind(const std::string& cookie, DriveKind fallback) {
    if (cookie_key(cookie, "__puus=") || cookie_key(cookie, "__pus=")) return DriveKind::Quark;
    if (cookie_key(cookie, "COOKIE_LOGIN_USER=") || cookie_key(cookie, "SSON=")) return DriveKind::Cloud189;
    if (cookie_key(cookie, "UID=") && cookie_key(cookie, "CID=") && cookie_key(cookie, "SEID=")) return DriveKind::Pan115;
    return fallback;
}
// Parse browser-generated cURL as data; never invoke a shell. Supports CMD caret
// escaping and Bash quoting/line continuation without interpreting expansions.
std::vector<std::string> curl_words(const std::string& input) {
    std::vector<std::string> result; std::string word; char quote = 0; bool active = false;
    for (size_t i = 0; i < input.size(); ++i) {
        const char c = input[i];
        if ((c == '^' && quote != '\'') || (c == '\\' && quote != '\'')) {
            if (i + 1 < input.size()) {
                const char n = input[i + 1];
                if (n == '\r' || n == '\n') { ++i; if (n == '\r' && i + 1 < input.size() && input[i + 1] == '\n') ++i; continue; }
                if (c == '^' || !quote || n == '"' || n == '\\' || n == '$' || n == '`') { word += n; ++i; active = true; continue; }
            }
        }
        if (quote) { if (c == quote) quote = 0; else word += c; active = true; }
        else if (c == '\'' || c == '"') { quote = c; active = true; }
        else if (ascii_space(c)) { if (active) { result.push_back(std::move(word)); word.clear(); active = false; } }
        else { word += c; active = true; }
    }
    if (quote) return {};
    if (active) result.push_back(std::move(word));
    return result;
}
std::string strip_bearer(const std::string& s) { return starts_with(lower_ascii(s), "bearer ") ? trim(s.substr(7)) : s; }
void apply_authorization(CloudAccount& a, const std::string& authorization) {
    if (a.kind == DriveKind::WebDav && starts_with(lower_ascii(authorization), "basic ")) {
        const auto decoded = base64_decode(trim(authorization.substr(6))); const auto colon = decoded.find(':');
        if (colon != decoded.npos) { a.user = decoded.substr(0, colon); a.secret = decoded.substr(colon + 1); }
    } else if (!authorization.empty()) a.secret = strip_bearer(authorization);
}

constexpr const char* login_ua = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
const JVal& member(const JVal& j, const char* key) { static const JVal empty; const auto* p = j.find(key); return p ? *p : empty; }
int64_t epoch_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
std::string cookie_header(const CloudQrSession& s) {
    std::string result;
    for (const auto& kv : s.cookies) { if (!result.empty()) result += "; "; result += kv.first + '=' + kv.second; }
    return result;
}
void absorb_cookies(CloudQrSession& s, const Resp& r) {
    for (const auto& h : r.headers) {
        if (lower_ascii(h.first) != "set-cookie") continue;
        const auto value = trim(h.second.substr(0, h.second.find(';'))); const auto eq = value.find('=');
        if (eq == value.npos || eq == 0 || !clean_value(value)) continue;
        const auto key = trim(value.substr(0, eq));
        if (key.find_first_of(" ,\t") != key.npos) continue;
        const auto val = trim(value.substr(eq + 1));
        const auto it = std::find_if(s.cookies.begin(), s.cookies.end(), [&](const auto& c) { return c.first == key; });
        if (it == s.cookies.end()) s.cookies.emplace_back(key, val); else it->second = val;
    }
}
bool login_url_allowed(DriveKind k, const std::string& url) {
    if (!is_safe_http_url(url) || !starts_with(lower_ascii(url), "https://")) return false;
    const auto h = hostname(url), auth = lower_ascii(authority(url));
    if (auth != h && auth != h + ":443") return false;
    return k == DriveKind::Quark ? domain(h, "quark.cn") : k == DriveKind::UC ? domain(h, "uc.cn") : k == DriveKind::Cloud189 && domain(h, "189.cn");
}
bool login_request(CloudQrSession& s, const std::string& url, const std::string& form, const HeaderList& extra,
                   Resp& response, std::string& err, bool redirects = false) {
    HttpReq req; req.url = url; req.method = form.empty() ? "GET" : "POST"; req.body = form; req.follow_redirects = false; req.max_bytes = 2u * 1024u * 1024u;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    for (int hop = 0; hop < 8; ++hop) {
        if (platform_io_cancelled()) { err = "操作已取消"; return false; }
        if (!login_url_allowed(s.kind, req.url)) { err = "登录重定向地址无效，请改用浏览器登录"; return false; }
        req.timeout_ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
        if (req.timeout_ms <= 0) { err = "登录请求超时，请重试"; return false; }
        req.headers = {{"User-Agent", login_ua}, {"Referer", cloud_login_portal_url(s.kind)}, {"Accept", "application/json, text/html;q=0.9"}};
        req.headers.insert(req.headers.end(), extra.begin(), extra.end());
        if (!s.cookies.empty()) req.headers.emplace_back("Cookie", cookie_header(s));
        if (req.method == "POST") req.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
        response = http_request(req);
        if (platform_io_cancelled()) { err = "操作已取消"; return false; }
        if (!response.err.empty()) { err = "登录请求失败，请检查网络后重试"; return false; }
        absorb_cookies(s, response);
        if (redirects && (response.status == 301 || response.status == 302 || response.status == 303 || response.status == 307 || response.status == 308)) {
            const auto location = response.location.empty() ? response.header("Location") : response.location;
            if (location.empty()) { err = "登录重定向缺少地址"; return false; }
            req.url = join_http_url(req.url, location);
            if (response.status == 303 || ((response.status == 301 || response.status == 302) && req.method == "POST")) { req.method = "GET"; req.body.clear(); }
            continue;
        }
        if (!response.ok()) { err = "登录请求失败（HTTP " + std::to_string(response.status) + "），请稍后重试"; return false; }
        if (response.final_url.empty()) response.final_url = req.url;
        if (!login_url_allowed(s.kind, response.final_url)) { err = "登录响应地址无效"; return false; }
        err.clear(); return true;
    }
    err = "登录重定向次数过多"; return false;
}
bool login_json(CloudQrSession& s, const std::string& url, const std::string& form, const HeaderList& headers, JVal& j, std::string& err) {
    Resp r;
    if (!login_request(s, url, form, headers, r, err)) return false;
    if (!json_parse_strict(r.body, j) || !j.is_obj()) { err = "登录服务器返回了无效数据"; return false; }
    return true;
}
std::string query_value(const std::string& url, const char* key) {
    const auto q = url.find('?'); if (q == url.npos) return "";
    for (const auto& part : split(url.substr(q + 1, url.find('#', q) - q - 1), "&")) {
        const auto eq = part.find('=');
        if (url_decode(part.substr(0, eq)) == key && eq != part.npos) return url_decode(replace_all(part.substr(eq + 1), "+", " "));
    }
    return "";
}
std::string form_fields(const HeaderList& fields) {
    std::string result;
    for (const auto& f : fields) { if (!result.empty()) result += '&'; result += url_encode(f.first) + '=' + url_encode(f.second); }
    return result;
}
std::string poll_date() {
    const std::time_t now = std::time(nullptr); std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char date[32]{}; std::strftime(date, sizeof date, "%Y-%m-%d%H:%M:%S", &local);
    thread_local std::mt19937 random(std::random_device{}());
    return std::string(date) + std::to_string(std::uniform_int_distribution<int>(0, 23)(random));
}
bool finish_qr(CloudQrSession& s, std::string& err) {
    if (s.qr_url.empty() || !qr_encode(s.qr_url, s.qr)) { err = "二维码内容无效或过长，请改用浏览器登录"; return false; }
    return true;
}
} // namespace

bool qr_encode(std::string_view text, QrMatrix& out) {
    out = {};
    if (text.size() > 271) return false;
    int version = 1;
    while (version <= 10 && 4 + (version < 10 ? 8 : 16) + int(text.size()) * 8 > qr_data[version] * 8) ++version;
    if (version > 10) return false;
    std::vector<uint8_t> bits;
    const auto append = [&](unsigned value, int n) { for (int i = n - 1; i >= 0; --i) bits.push_back(uint8_t((value >> i) & 1)); };
    append(4, 4); append(unsigned(text.size()), version < 10 ? 8 : 16);
    for (unsigned char c : text) append(c, 8);
    append(0, std::min(4, qr_data[version] * 8 - int(bits.size())));
    while (bits.size() % 8) bits.push_back(0);
    std::vector<uint8_t> data;
    for (size_t i = 0; i < bits.size(); i += 8) { uint8_t v = 0; for (int j = 0; j < 8; ++j) v = uint8_t((v << 1) | bits[i + j]); data.push_back(v); }
    for (int pad = 0; int(data.size()) < qr_data[version]; ++pad) data.push_back(pad % 2 ? 0x11 : 0xec);
    const int count = qr_blocks[version], short_len = qr_data[version] / count, short_blocks = count - qr_data[version] % count;
    std::vector<std::vector<uint8_t>> blocks, parity; size_t offset = 0;
    for (int i = 0; i < count; ++i) {
        const int len = short_len + (i >= short_blocks ? 1 : 0);
        blocks.emplace_back(data.begin() + offset, data.begin() + offset + len); offset += size_t(len);
        parity.push_back(rs_parity(blocks.back(), qr_ecc[version]));
    }
    std::vector<uint8_t> codewords;
    for (int i = 0; i <= short_len; ++i) for (const auto& b : blocks) if (size_t(i) < b.size()) codewords.push_back(b[size_t(i)]);
    for (int i = 0; i < qr_ecc[version]; ++i) for (const auto& b : parity) codewords.push_back(b[size_t(i)]);
    QrBuilder matrix(version); matrix.patterns(version); size_t bit = 0;
    for (int right = matrix.size - 1; right >= 1; right -= 2) {
        if (right == 6) --right;
        for (int row = 0; row < matrix.size; ++row) {
            const int y = ((right + 1) & 2) == 0 ? matrix.size - 1 - row : row;
            for (int dx = 0; dx < 2; ++dx) {
                const size_t i = size_t(y * matrix.size + right - dx); if (matrix.reserved[i]) continue;
                matrix.modules[i] = bit < codewords.size() * 8 ? uint8_t((codewords[bit / 8] >> (7 - bit % 8)) & 1) : 0; ++bit;
            }
        }
    }
    const auto unmasked = matrix.modules; int best = std::numeric_limits<int>::max();
    out.size = matrix.size;
    for (int mask = 0; mask < 8; ++mask) {
        matrix.modules = unmasked;
        for (int y = 0; y < matrix.size; ++y) for (int x = 0; x < matrix.size; ++x) {
            const size_t i = size_t(y * matrix.size + x); if (!matrix.reserved[i] && mask_bit(mask, x, y)) matrix.modules[i] ^= 1;
        }
        matrix.format(mask); const int score = matrix.penalty();
        if (score < best) { best = score; out.modules = matrix.modules; }
    }
    return true;
}

void cloud_normalize_account(CloudAccount& a) {
    for (auto* field : {&a.id, &a.name, &a.url, &a.user, &a.secret, &a.extra, &a.root_id}) *field = tidy(*field);
    if (a.kind == DriveKind::WebDav) {
        const auto low = lower_ascii(a.url);
        if (starts_with(low, "davs://")) a.url = "https://" + a.url.substr(7);
        else if (starts_with(low, "dav://")) a.url = "http://" + a.url.substr(6);
        else if (plausible_bare_url(a.url)) a.url = "http://" + a.url;
        const auto auth = authority(a.url); const auto at = auth.rfind('@');
        if (at != auth.npos && (starts_with(lower_ascii(a.url), "http://") || starts_with(lower_ascii(a.url), "https://"))) {
            const auto info = auth.substr(0, at); const auto colon = info.find(':');
            a.user = tidy(url_decode(info.substr(0, colon)));
            a.secret = colon == info.npos ? "" : tidy(url_decode(info.substr(colon + 1)));
            a.url.erase(a.url.find("://") + 3, at + 1);
        }
    }
    if (a.name.empty()) {
        if (a.kind == DriveKind::WebDav && is_safe_http_url(a.url)) {
            const auto auth = authority(a.url);
            a.name = ends_with(auth, ":5244") ? "AList" : ends_with(auth, ":19798") ? "CloudDrive2" : hostname(a.url);
        }
        if (a.name.empty()) a.name = drive_meta(a.kind).name;
    }
}

CloudQuickParse cloud_parse_quick_input(std::string_view input, DriveKind fallback_kind) {
    CloudQuickParse result; auto& a = result.account;
    if (input.size() > 65536 || input.find('\0') != input.npos) return result;
    const auto text = tidy(std::string(input)); if (text.empty()) return result;
    if (int(fallback_kind) < 0 || int(fallback_kind) >= kDriveKindCount) fallback_kind = DriveKind::WebDav;
    a.kind = fallback_kind;
    const auto command = lower_ascii(text.substr(0, text.find_first_of(" \t\r\n"))); std::string cookie, authorization;
    if (command == "curl" || command == "curl.exe") {
        const auto words = curl_words(text); std::string curl_user;
        for (size_t i = 1; i < words.size(); ++i) {
            const auto& w = words[i]; std::string h;
            if ((w == "-H" || w == "--header") && i + 1 < words.size()) h = words[++i];
            else if (starts_with(w, "--header=")) h = w.substr(9);
            else if (starts_with(w, "-H") && w.size() > 2) h = w.substr(2);
            else if ((w == "-b" || w == "--cookie") && i + 1 < words.size()) cookie = words[++i];
            else if ((w == "-A" || w == "--user-agent") && i + 1 < words.size()) a.extra = words[++i];
            else if ((w == "-u" || w == "--user") && i + 1 < words.size()) curl_user = words[++i];
            else if (w == "--url" && i + 1 < words.size()) a.url = words[++i];
            else if (starts_with(w, "--url=")) a.url = w.substr(6);
            else if ((w == "-d" || w == "--data" || w == "--data-raw" || w == "--data-binary" || w == "--data-urlencode" ||
                      w == "-X" || w == "--request" || w == "-e" || w == "--referer" || w == "-o" || w == "--output" || w == "-x" || w == "--proxy") && i + 1 < words.size()) ++i;
            else if (a.url.empty() && w.find("://") != w.npos && !w.empty() && w.front() != '-') a.url = w;
            if (!h.empty()) {
                const auto colon = h.find(':'); if (colon == h.npos) continue;
                const auto key = lower_ascii(trim(h.substr(0, colon))), value = trim(h.substr(colon + 1));
                if (key == "cookie") { if (!cookie.empty()) cookie += "; "; cookie += value; }
                else if (key == "authorization") authorization = value;
                else if (key == "user-agent") a.extra = value;
            }
        }
        if (a.url.empty() || !clean_value(cookie) || !clean_value(authorization) || !clean_value(a.extra)) return {};
        a.kind = detect_kind(a.url);
        if (a.kind == DriveKind::WebDav && !curl_user.empty()) {
            const auto colon = curl_user.find(':'); a.user = curl_user.substr(0, colon); a.secret = colon == curl_user.npos ? "" : curl_user.substr(colon + 1);
        }
        if (!cookie.empty() && a.kind != DriveKind::WebDav) a.secret = cookie;
        if (!authorization.empty() && (cookie.empty() || bearer_kind(a.kind) || a.kind == DriveKind::WebDav)) apply_authorization(a, authorization);
    } else {
        bool fields = false;
        // A complete bare authority takes precedence over labels such as "user:"
        // and "host:" when they are actually a username or hostname in a URL.
        const bool direct_bare = text.find('\n') == text.npos && text.find_first_of(":@") != text.npos && plausible_bare_url(unquote(text));
        if (!direct_bare) for (const auto& line : split(text, "\n")) {
            const auto value = tidy(line); size_t colon = value.find(':'); size_t width = 1;
            const auto full = value.find("："); if (full < colon) { colon = full; width = 3; }
            if (colon == value.npos) { colon = value.find('='); width = 1; }
            if (colon == value.npos) continue;
            const auto key = lower_ascii(tidy(value.substr(0, colon))), v = unquote(value.substr(colon + width));
            if (key == "地址" || key == "网址" || key == "链接" || key == "url" || key == "server" || key == "host") { a.url = v; fields = true; }
            else if (key == "账号" || key == "帐号" || key == "用户名" || key == "user" || key == "username") { a.user = v; fields = true; }
            else if (key == "密码" || key == "口令" || key == "pass" || key == "password" || key == "token") { a.secret = v; fields = true; }
            else if (key == "备注" || key == "名称" || key == "name") { a.name = v; fields = true; }
            else if (key == "cookie") { cookie = v; fields = true; }
            else if (key == "authorization") { authorization = v; fields = true; }
            else if (key == "user-agent") { a.extra = v; fields = true; }
        }
        if (fields) {
            if (a.url.empty()) for (const auto& line : split(text, "\n")) {
                const auto v = unquote(line);
                if (starts_with(lower_ascii(v), "http://") || starts_with(lower_ascii(v), "https://") || starts_with(lower_ascii(v), "dav://") || starts_with(lower_ascii(v), "davs://")) { a.url = v; break; }
            }
            if (!a.url.empty()) a.kind = DriveKind::WebDav;
            if (!cookie.empty()) { a.kind = cookie_kind(cookie, fallback_kind); a.secret = cookie; }
            if (!authorization.empty()) { if (a.url.empty() && !bearer_kind(a.kind)) a.kind = DriveKind::Alipan; apply_authorization(a, authorization); }
            else if (a.url.empty() && cookie.empty() && (starts_with(lower_ascii(a.secret), "bearer ") || starts_with(a.secret, "eyJ"))) {
                a.kind = bearer_kind(fallback_kind) ? fallback_kind : DriveKind::Alipan; a.secret = strip_bearer(a.secret);
            }
        } else {
            cookie = unquote(text);
            const auto detected = cookie_kind(cookie, fallback_kind);
            if (starts_with(lower_ascii(cookie), "bearer ") || starts_with(cookie, "eyJ")) { a.kind = bearer_kind(fallback_kind) ? fallback_kind : DriveKind::Alipan; a.secret = strip_bearer(cookie); }
            else if (cookie.find('=') != cookie.npos && cookie.find("://") == cookie.npos && !plausible_bare_url(cookie) && (detected != fallback_kind || fallback_kind != DriveKind::WebDav)) { a.kind = detected; a.secret = cookie; }
            else { a.kind = DriveKind::WebDav; a.url = cookie; }
        }
    }
    cloud_normalize_account(a);
    if (a.kind == DriveKind::WebDav) {
        if (!valid_dav(a)) return {};
        // A bare single word is too ambiguous to treat as a server pasted alone.
        if (text.find("://") == text.npos && text.find_first_of(".:/@\n") == text.npos && lower_ascii(text) != "localhost") return {};
        result.ok = result.ready_to_connect = true;
    } else {
        if ((!a.url.empty() && !is_safe_http_url(a.url)) || !clean_value(a.secret) || !clean_value(a.extra)) return {};
        result.ok = !a.secret.empty(); result.ready_to_connect = result.ok;
        // Provider URLs copied from cURL identify the drive, not a configurable API base.
        a.url.clear();
    }
    if (result.ok) result.summary = std::string("已识别 ") + drive_meta(a.kind).name + (a.user.empty() ? "" : " 账号");
    return result;
}

std::vector<LocalWebDavHit> cloud_discover_local_webdav() {
    const std::array<LocalWebDavHit, 5> candidates{{
        {"本机 AList / OpenList", "http://127.0.0.1:5244/dav/", false},
        {"本机 CloudDrive2", "http://127.0.0.1:19798/dav/", false},
        {"本机 WebDAV :5005", "http://127.0.0.1:5005/", false},
        {"本机 AList :5245", "http://127.0.0.1:5245/dav/", false},
        {"本机 WebDAV :8080", "http://127.0.0.1:8080/dav/", false}}};
    std::vector<LocalWebDavHit> hits; if (platform_io_cancelled()) return hits;
    std::array<std::future<int>, 5> probes;
    for (size_t i = 0; i < candidates.size(); ++i) probes[i] = std::async(std::launch::async, [url = candidates[i].url] {
        if (platform_io_cancelled()) return 0;
        try {
            HttpReq req; req.method = "PROPFIND"; req.url = url; req.timeout_ms = 500; req.follow_redirects = false; req.max_bytes = 65536;
            req.headers = {{"Depth", "0"}, {"Content-Type", "application/xml; charset=utf-8"}};
            req.body = "<?xml version=\"1.0\"?><d:propfind xmlns:d=\"DAV:\"><d:prop><d:resourcetype/></d:prop></d:propfind>";
            const auto r = http_request(req); return !platform_io_cancelled() && r.err.empty() ? r.status : 0;
        } catch (...) { return 0; }
    });
    for (size_t i = 0; i < candidates.size(); ++i) {
        const int status = probes[i].get();
        if (status == 207 || status == 200 || status == 401) { auto hit = candidates[i]; hit.needs_auth = status == 401; hits.push_back(std::move(hit)); }
    }
    if (platform_io_cancelled()) hits.clear();
    return hits;
}

bool cloud_qr_supported(DriveKind kind) { return kind == DriveKind::Quark || kind == DriveKind::UC || kind == DriveKind::Cloud189; }
const char* cloud_login_portal_url(DriveKind kind) {
    switch (kind) {
    case DriveKind::Alipan: return "https://www.alipan.com/";
    case DriveKind::Quark: return "https://pan.quark.cn/";
    case DriveKind::UC: return "https://drive.uc.cn/";
    case DriveKind::Pan115: return "https://115.com/";
    case DriveKind::Cloud189: return "https://cloud.189.cn/";
    case DriveKind::Baidu: return "https://pan.baidu.com/";
    case DriveKind::Pan123: return "https://www.123pan.com/";
    case DriveKind::PikPak: return "https://mypikpak.com/";
    case DriveKind::OneDrive: return "https://onedrive.live.com/";
    default: return "";
    }
}
bool cloud_qr_start(DriveKind kind, CloudQrSession& out, std::string& err) {
    out = {}; err.clear(); CloudQrSession s; s.kind = kind; s.aux5 = std::to_string(epoch_ms());
    if (!cloud_qr_supported(kind)) { err = "此网盘请使用浏览器登录后粘贴凭据"; return false; }
    if (platform_io_cancelled()) { err = "操作已取消"; return false; }
    JVal j;
    if (kind == DriveKind::Quark || kind == DriveKind::UC) {
        const bool uc = kind == DriveKind::UC;
        const std::string base = uc ? "https://api.open.uc.cn" : "https://uop.quark.cn";
        if (!login_json(s, base + "/cas/ajax/getTokenForQrcodeLogin?client_id=" + (uc ? "381" : "532") + "&v=1.2&request_id=" + s.aux5, "", {}, j, err)) return false;
        s.token = member(member(j, "data"), "members").s("token");
        if (j.i("status") != 2000000 || s.token.empty()) { err = "获取二维码失败，请稍后重试或使用浏览器登录"; return false; }
        s.qr_url = uc ? "https://su.uc.cn/1_n0ZCv?uc_param_str=dsdnfrpfbivesscpgimibtbmnijblauputogpintnwktprchmt&token=" + url_encode(s.token) + "&client_id=381&uc_biz_str=S%3Acustom%7CC%3Atitlebar_fix" :
            "https://su.quark.cn/4_eMHBJ?token=" + url_encode(s.token) + "&client_id=532&ssb=weblogin&uc_param_str=&uc_biz_str=" + url_encode("S:custom|OPT:SAREA@0|OPT:IMMERSIVE@1|OPT:BACK_BTN_STYLE@0");
        s.poll_interval_ms = uc ? 1000 : 2000;
    } else {
        Resp r;
        if (!login_request(s, "https://cloud.189.cn/api/portal/loginUrl.action?redirectURL=https%3A%2F%2Fcloud.189.cn%2Fweb%2Fredirect.html", "", {}, r, err, true)) return false;
        s.aux1 = query_value(r.final_url, "lt"); s.aux2 = query_value(r.final_url, "reqId");
        if (s.aux1.empty() || s.aux2.empty() || !clean_value(s.aux1) || !clean_value(s.aux2)) { err = "天翼登录页面缺少会话信息，请重试"; return false; }
        if (!login_request(s, "https://open.e.189.cn/api/logbox/oauth2/appConf.do", "version=2.0&appKey=cloud", {{"lt", s.aux1}, {"reqId", s.aux2}}, r, err)) return false;
        if (!json_parse_strict(r.body, j) || j.i("result", -1) != 0 || member(j, "data").s("appKey").empty() || member(j, "data").s("returnUrl").empty()) { err = "天翼登录配置无效，请重试"; return false; }
        s.aux4 = r.body; const auto& conf = member(j, "data"); const auto poll_req_id = conf.s("reqId", s.aux2);
        if (poll_req_id.empty() || !clean_value(poll_req_id)) { err = "天翼登录会话无效"; return false; }
        const auto app_key = conf.s("appKey");
        if (!login_json(s, "https://open.e.189.cn/api/logbox/oauth2/getUUID.do", "appId=" + url_encode(app_key), {{"lt", s.aux1}, {"reqId", s.aux2}}, j, err)) return false;
        s.aux2 = poll_req_id; // UUID uses the landing-page reqId; polling uses appConf.reqId.
        s.token = j.s("uuid"); s.aux3 = j.s("encryuuid");
        if (j.i("result", -1) != 0 || s.token.empty() || s.aux3.empty()) { err = "获取天翼二维码失败，请重试"; return false; }
        s.qr_url = s.token; // uuid is already the complete mobile scan URL; image.do is a bitmap endpoint.
        s.poll_interval_ms = 3000;
    }
    if (!finish_qr(s, err)) return false;
    out = std::move(s); return true;
}
QrPollState cloud_qr_poll(CloudQrSession& s, CloudAccount& out_account, std::string& note) {
    note.clear();
    if (!cloud_qr_supported(s.kind) || s.token.empty()) { note = "登录会话无效，请刷新二维码"; return QrPollState::Error; }
    if (platform_io_cancelled()) { note = "操作已取消"; return QrPollState::Error; }
    JVal j;
    if (s.kind == DriveKind::Quark || s.kind == DriveKind::UC) {
        const bool uc = s.kind == DriveKind::UC;
        const std::string base = uc ? "https://api.open.uc.cn" : "https://uop.quark.cn";
        const auto args = form_fields({{"client_id", uc ? "381" : "532"}, {"v", "1.2"}, {"request_id", std::to_string(epoch_ms())}, {"token", s.token}});
        if (!login_json(s, base + "/cas/ajax/getServiceTicketByQrcodeToken" + (uc ? "" : '?' + args), uc ? args : "", {}, j, note)) return QrPollState::Error;
        const int status = j.i("status");
        if (status == 50004001) { note = "等待扫码"; return QrPollState::Waiting; }
        if (status == 50004002) { note = "二维码已过期，请刷新"; return QrPollState::Expired; }
        const auto ticket = member(member(j, "data"), "members").s("service_ticket");
        if (status != 2000000 || ticket.empty()) { note = "登录未完成，请重试或使用浏览器登录"; return QrPollState::Error; }
        const std::string portal = uc ? "https://drive.uc.cn" : "https://pan.quark.cn";
        if (!login_json(s, portal + "/account/info?st=" + url_encode(ticket), "", {}, j, note)) return QrPollState::Error;
        if (j.s("success") != "1") { note = "登录凭据交换失败，请重新扫码"; return QrPollState::Error; }
        const std::string drive = uc ? "https://pc-api.uc.cn" : "https://drive.quark.cn";
        if (!login_json(s, drive + "/1/clouddrive/file/sort?pr=" + (uc ? "UCBrowser" : "ucpro") + "&fr=pc&pdir_fid=0&_page=1&_size=1", "", {}, j, note)) return QrPollState::Error;
        if ((j.find("code") && j.i("code", -1) != 0) || (j.find("status") && j.i("status") != 200) || !member(member(j, "data"), "list").is_arr()) { note = "网盘会话初始化失败，请重新扫码"; return QrPollState::Error; }
    } else {
        int64_t started = 0; const auto n = std::from_chars(s.aux5.data(), s.aux5.data() + s.aux5.size(), started);
        if (n.ec == std::errc() && started > 0 && epoch_ms() - started >= 240000) { note = "二维码已过期，请刷新"; return QrPollState::Expired; }
        JVal config;
        if (!json_parse_strict(s.aux4, config) || !member(config, "data").is_obj()) { note = "天翼登录会话无效，请刷新二维码"; return QrPollState::Error; }
        const auto& conf = member(config, "data");
        const auto& oauth = member(conf, "isOauth2");
        const auto oauth_value = oauth.t == JVal::T::Boolean ? (oauth.b ? "true" : "false") : conf.s("isOauth2");
        // The official frontend percent-encodes returnUrl BEFORE form encoding.
        const auto body = form_fields({{"appId", conf.s("appKey")}, {"encryuuid", s.aux3}, {"uuid", s.token}, {"returnUrl", url_encode(conf.s("returnUrl"))},
            {"clientType", "1"}, {"timeStamp", std::to_string(epoch_ms())}, {"cb_SaveName", "0"}, {"isOauth2", oauth_value},
            {"state", conf.s("state")}, {"paramId", conf.s("paramId")}, {"date", poll_date()}});
        if (!login_json(s, "https://open.e.189.cn/api/logbox/oauth2/qrcodeLoginState.do", body, {{"REQID", s.aux2}}, j, note)) return QrPollState::Error;
        const int status = j.i("result") == -20099 ? -20099 : j.i("status", j.i("result", 1));
        if (status == -10600) { note = "等待扫码"; return QrPollState::Waiting; }
        if (status == -11002) { note = "已扫码，请在手机上确认"; return QrPollState::Scanned; }
        if (status == -11001 || status == -20099) { note = "二维码已过期，请刷新"; return QrPollState::Expired; }
        if (status == -134) { note = "需要额外安全验证，请改用浏览器登录"; return QrPollState::Error; }
        if (status != 0 || j.s("redirectUrl").empty()) { note = "天翼登录未完成，请重试或使用浏览器登录"; return QrPollState::Error; }
        Resp r; const auto redirect = join_http_url("https://open.e.189.cn/", j.s("redirectUrl"));
        if (!login_request(s, redirect, "", {}, r, note, true)) return QrPollState::Error;
        if (hostname(r.final_url) != "cloud.189.cn") { note = "天翼登录尚未返回云盘，请重新扫码"; return QrPollState::Error; }
    }
    if (s.cookies.empty()) { note = "登录服务未返回 Cookie，请重新扫码"; return QrPollState::Error; }
    CloudAccount a; a.kind = s.kind; a.name = s.kind == DriveKind::UC ? "UC网盘" : drive_meta(s.kind).name; a.secret = cookie_header(s);
    out_account = std::move(a); note = "登录成功"; return QrPollState::Confirmed;
}
} // namespace jy
