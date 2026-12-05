#pragma once
#include <string>
#include <string_view>
#include <vector>
#include "api.h"
#include "json.h"
#include "platform.h"

namespace jy {

struct KazumiRule {
    std::string key;
    std::string name;
    std::string version;
    std::string base_url;
    std::string raw_json;
    bool builtin = false;
    bool enabled = true;
    int api_ver = 0;
};

// Built-in live-verified 1080p ad-free curated Kazumi anime rules (strictly filtered).
std::vector<KazumiRule> kazumi_builtin_rules();

// Validate and parse a standard Kazumi JSON rule (supports API 4..9 HTML/XPath & JSON API modes).
bool kazumi_parse_rule(const std::string& json_text, KazumiRule& out, std::string& err);

// Search anime titles via a Kazumi rule (returns Vod items with src="kz:<key>", id=<opaque detail URL/id>).
VodPage kazumi_search(const KazumiRule& rule, const std::string& keyword, int timeout_ms = 9000);

// Fetch episode routes for an anime item returned by kazumi_search.
bool kazumi_detail(const KazumiRule& rule, const std::string& detail_ref, Vod& out, int timeout_ms = 9000);

// Resolve an episode page URL into a direct playable Stream (supports MacCMS player_aaaa encrypt=0/1/2 + HLS/MP4).
Stream kazumi_resolve(const KazumiRule& rule, const std::string& ep_url, int timeout_ms = 9000);

// Helper exposed for unit testing & stream.cpp reuse: extract media URL from MacCMS player_aaaa JS block.
std::string extract_player_aaaa_url(std::string_view html);

} // namespace jy
