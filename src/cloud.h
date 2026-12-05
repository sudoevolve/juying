#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "platform.h"
#include "proxy.h"

namespace jy {

enum class DriveKind {
    WebDav = 0, Alipan = 1, Quark = 2, UC = 3, Pan115 = 4,
    Cloud189 = 5, Baidu = 6, Pan123 = 7, PikPak = 8, OneDrive = 9
};
static constexpr int kDriveKindCount = 10;

struct DriveMeta {
    DriveKind kind;
    const char* id;
    const char* name;
    const char* url_label;    // empty if unused
    const char* user_label;   // empty if unused
    const char* secret_label; // password / cookie / token
    const char* extra_label;  // optional secondary credential
    const char* hint;
};
const DriveMeta& drive_meta(DriveKind kind);
DriveKind drive_kind_from_id(std::string_view id);

struct CloudAccount {
    std::string id;
    std::string name;
    DriveKind kind = DriveKind::WebDav;
    std::string url;     // WebDAV endpoint or custom host
    std::string user;    // username / drive_id / client_id
    std::string secret;  // password / cookie / access_token
    std::string extra;   // refresh_token / client_secret / user_agent / device_id
    std::string root_id; // starting path or folder id
};

struct CloudEntry {
    std::string id;        // stable file/folder id (or WebDAV href path)
    std::string parent_id; // parent folder locator
    std::string name;
    std::string pick_code; // 115 pick_code or extra locator
    std::string etag;
    std::string mime;
    std::string quality;   // parsed badge: 4K / HDR / REMUX / 1080P
    int64_t size = -1;
    int64_t mtime = 0;
    bool is_dir = false;
    bool is_video = false;
    bool is_subtitle = false;
};

struct CloudListResult {
    std::vector<CloudEntry> entries;
    std::string folder_id;
    std::string err;
    bool ok() const { return err.empty(); }
};

bool is_video_filename(std::string_view name);
bool is_subtitle_filename(std::string_view name);
std::string parse_quality_badge(std::string_view name);
std::string format_file_size(int64_t bytes);

// Unified read-only provider operations covering WebDAV + all 9 cloud drives.
CloudListResult cloud_list(const CloudAccount& acc, const std::string& folder_id = std::string(), bool force = false);
bool cloud_resolve(const CloudAccount& acc, const CloudEntry& entry, ProxyTarget& out, std::string& err);
bool cloud_test(const CloudAccount& acc, int& item_count, std::string& err);
// Find best matching sibling subtitle (.ass/.srt/.vtt/.ssa) in the same folder list.
const CloudEntry* cloud_find_subtitle(const CloudEntry& video, const std::vector<CloudEntry>& siblings);
// Download subtitle to a temp file for external players (returns local path or empty).
std::string cloud_fetch_subtitle_file(const CloudAccount& acc, const CloudEntry& sub);
void cloud_clear_cache(const std::string& account_id = std::string());

// Helper exposed for unit testing WebDAV XML parsing without network.
CloudListResult parse_webdav_propfind_xml(std::string_view xml, const std::string& request_url);

} // namespace jy
