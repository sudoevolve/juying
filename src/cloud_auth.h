#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "cloud.h"

namespace jy {

// Pure C++17 QR Code matrix (Byte mode, ECC level L, versions 1..10, up to 271 bytes).
struct QrMatrix {
    int size = 0; // modules per side (without quiet zone)
    std::vector<uint8_t> modules; // size * size, 1 = dark, 0 = light
    bool ok() const { return size > 0 && modules.size() == size_t(size) * size_t(size); }
    bool at(int x, int y) const { return ok() && x >= 0 && y >= 0 && x < size && y < size && modules[size_t(y) * size + x] != 0; }
};
bool qr_encode(std::string_view text, QrMatrix& out);

// Smart parser for clipboard/quick-connect text:
// - http(s)://user:pass@host:port/dav, dav(s)://..., host:port
// - Multi-line Chinese/English share blocks ("地址：... 账号：... 密码：...")
// - Browser "Copy as cURL" commands (auto-detects Quark / UC / 115 / Cloud189 / Alipan / Baidu / 123 / PikPak / OneDrive / WebDAV)
// - Raw cookies / Bearer tokens
struct CloudQuickParse {
    bool ok = false;
    bool ready_to_connect = false; // true when URL/credentials look complete for immediate 1-click connect
    CloudAccount account;
    std::string summary;
};
CloudQuickParse cloud_parse_quick_input(std::string_view text, DriveKind fallback_kind = DriveKind::WebDav);

// Normalize WebDAV URL (auto-prepend http:// if missing, extract embedded user:pass@ into account fields, auto-name if empty).
void cloud_normalize_account(CloudAccount& acc);

// Probe common local WebDAV endpoints (127.0.0.1 AList/OpenList :5244, CloudDrive2 :19798, NAS :5005, etc.).
struct LocalWebDavHit {
    std::string name;
    std::string url;
    bool needs_auth = false;
};
std::vector<LocalWebDavHit> cloud_discover_local_webdav();

// Official in-app QR-code login support (currently Quark, UC, Cloud189).
bool cloud_qr_supported(DriveKind kind);
const char* cloud_login_portal_url(DriveKind kind);

enum class QrPollState { Waiting = 0, Scanned = 1, Confirmed = 2, Expired = 3, Error = 4 };

struct CloudQrSession {
    DriveKind kind = DriveKind::Quark;
    std::string qr_url;
    QrMatrix qr;
    // Opaque per-provider state (token, request_id, cookies, lt/reqId/appConf fields).
    std::string token, aux1, aux2, aux3, aux4, aux5;
    std::vector<std::pair<std::string, std::string>> cookies;
    int poll_interval_ms = 2000;
};

bool cloud_qr_start(DriveKind kind, CloudQrSession& out, std::string& err);
QrPollState cloud_qr_poll(CloudQrSession& session, CloudAccount& out_account, std::string& note);

} // namespace jy
