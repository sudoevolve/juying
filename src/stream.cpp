#include "platform.h"
#include "kazumi.h"
#include "text.h"
#include "quality.h"
#include <chrono>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
namespace jy {
namespace {
using View = std::string_view;
std::atomic<bool> g_ad_filter{true};
std::atomic<float> g_playback_speed{1.0f};
bool starts(View s, View prefix) { return s.substr(0, prefix.size()) == prefix; }
std::string lower(View s) { return lower_ascii(std::string(s)); }
// JavaScript unescape(), including UTF-16 escapes, without decoding '+' as a space.
std::string player_unescape(View s) {
    std::string out;
    auto hex4 = [&](size_t p, unsigned& cp) { if (p + 4 > s.size()) return false;
        auto r = std::from_chars(s.data() + p, s.data() + p + 4, cp, 16); return r.ec == std::errc() && r.ptr == s.data() + p + 4; };
    for (size_t p = 0; p < s.size();) {
        if (s.substr(p, 2) != "%u") { auto end = s.find("%u", p); if (end == s.npos) end = s.size();
            out += url_decode(replace_all(std::string(s.substr(p, end - p)), "+", "%2B")); p = end; continue; }
        unsigned cp = 0; if (!hex4(p + 2, cp)) return {}; p += 6;
        if (cp >= 0xd800 && cp <= 0xdbff) { unsigned lo = 0;
            if (s.substr(p, 2) != "%u" || !hex4(p + 2, lo) || lo < 0xdc00 || lo > 0xdfff) return {};
            cp = 0x10000 + ((cp - 0xd800) << 10) + lo - 0xdc00; p += 6;
        } else if (cp >= 0xdc00 && cp <= 0xdfff) return {};
        append_utf8(out, cp);
    } return out;
}
std::string player_config_url(View script) {
    auto ident = [](char c) { return ascii_letter(static_cast<unsigned char>(c)) || (c >= '0' && c <= '9') || c == '_' || c == '$'; };
    for (size_t p = 0; p < script.size();) {
        if (script[p] == '\'' || script[p] == '"' || script[p] == '`') { char quote = script[p++];
            while (p < script.size()) { char c = script[p++]; if (c == '\\' && p < script.size()) ++p; else if (c == quote) break; } continue; }
        if (script.substr(p, 2) == "//") { auto e = script.find('\n', p + 2); p = e == script.npos ? script.size() : e + 1; continue; }
        if (script.substr(p, 2) == "/*") { auto e = script.find("*/", p + 2); p = e == script.npos ? script.size() : e + 2; continue; }
        if (!ident(script[p])) { ++p; continue; } size_t b = p; while (p < script.size() && ident(script[p])) ++p;
        View name = script.substr(b, p - b); if (name != "player_aaaa" && name != "player_data" && name != "cms_player") continue;
        while (p < script.size() && ascii_space(script[p])) ++p;
        if (p == script.size() || script[p++] != '=') continue;
        while (p < script.size() && ascii_space(script[p])) ++p;
        if (p == script.size() || script[p] != '{') continue;
        b = p; int depth = 0; bool quoted = false, escaped = false;
        do { char c = script[p++]; if (quoted) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') quoted = false; }
            else if (c == '"') quoted = true; else if (c == '{') ++depth; else if (c == '}') --depth;
        } while (p < script.size() && depth > 0 && depth <= 64);
        if (depth || quoted) continue;
        JVal config; if (!json_parse(std::string(script.substr(b, p - b)), config) || !config.is_obj()) continue;
        const auto* value = config.find("url"); if (!value || value->t != JVal::T::Str) continue;
        std::string url = value->str, encrypt = config.s("encrypt", "0"); const auto* enc = config.find("encrypt");
        if (enc && enc->t != JVal::T::Num && enc->t != JVal::T::Str) continue;
        if (encrypt == "2") url = player_unescape(base64_decode(url));
        else if (encrypt == "1") url = player_unescape(url);
        else if (encrypt != "0") continue;
        if (!valid_utf8(url)) continue;
        if (is_safe_http_url(url)) return url;
        const auto clean = lower(url.substr(0, url.find_first_of("?#")));
        const bool relative = starts(url, "/") || starts(url, "./") || starts(url, "../") || ends_with(clean, ".mp4") || ends_with(clean, ".m3u8");
        if (relative && url.find(':') >= url.find_first_of("/?#") && is_safe_http_url(join_http_url("https://kazumi.invalid/", url))) return url;
    } return {};
}
bool subtitle(View uri) {
    for (auto pos = uri.find('.'); pos != uri.npos; pos = uri.find('.', pos + 1))
        if (lower(uri.substr(pos, 5)).find(".vtt") == 0 || lower(uri.substr(pos, 5)) == ".ttml") return true;
    return false;
}
std::vector<View> lines_of(View body) {
    if (starts(body, "\xEF\xBB\xBF")) body.remove_prefix(3);
    std::vector<View> lines;
    lines.reserve(body.size() / 32 + 1);
    while (!body.empty()) {
        const auto end = body.find('\n');
        View line = body.substr(0, end);
        const auto begin = line.find_first_not_of(" \r\t");
        if (begin != line.npos) lines.push_back(line.substr(begin, line.find_last_not_of(" \r\t") - begin + 1));
        if (end == body.npos) break;
        body.remove_prefix(end + 1);
    }
    return lines;
}
std::string origin_of(View url) {
    const auto scheme = url.find("://");
    return scheme == url.npos ? std::string() : std::string(url.substr(0, url.find_first_of("/?#", scheme + 3)));
}
std::string join_url(View base, View ref) {
    if (ref.empty()) return {};
    const auto colon = ref.find(':');
    if (colon < ref.find_first_of("/?#")) return std::string(ref); // Absolute URI, validated by the caller.
    if (starts(ref, "//")) return std::string(base.substr(0, base.find(':') + 1)) + std::string(ref);
    const auto clean = base.substr(0, base.find_first_of("?#"));
    if (ref.front() == '?') return std::string(clean) + std::string(ref);
    if (ref.front() == '#') return std::string(base.substr(0, base.find('#'))) + std::string(ref);
    const std::string origin = origin_of(base);
    if (ref.front() == '/') return origin + std::string(ref);
    const auto slash = clean.rfind('/');
    std::string dir = clean.size() > origin.size() ? std::string(clean.substr(0, slash + 1)) : origin + "/";
    while (starts(ref, "../") || starts(ref, "./")) {
        if (starts(ref, "./")) { ref.remove_prefix(2); continue; }
        ref.remove_prefix(3);
        if (dir.size() > origin.size() + 1) dir.resize(dir.rfind('/', dir.size() - 2) + 1);
    }
    return dir + std::string(ref);
}
View attribute(View line, View name) {
    for (size_t pos = line.find(':') + 1; pos < line.size();) {
        const auto eq = line.find('=', pos);
        if (eq == line.npos || eq + 1 == line.size()) return {};
        const bool quoted = line[eq + 1] == '"';
        const auto end = line.find(quoted ? '"' : ',', eq + (quoted ? 2 : 1));
        if (quoted && end == line.npos) return {};
        if (line.substr(pos, eq - pos) == name) return line.substr(eq + 1, end == line.npos ? end : end - eq - (quoted ? 0 : 1));
        if (const auto comma = line.find(',', end); comma == line.npos) break; else pos = comma + 1;
    }
    return {};
}
std::string rewrite_key(View line, View base) {
    const auto pos = line.find("URI=\"");
    if (pos == line.npos) return attribute(line, "METHOD") == "NONE" ? std::string(line) : std::string();
    const auto end = line.find('"', pos + 5);
    if (end == line.npos || line.find("URI=", end) != line.npos) return {};
    const auto url = join_url(base, line.substr(pos + 5, end - pos - 5));
    return is_safe_http_url(url) ? std::string(line.substr(0, pos + 5)) + url + std::string(line.substr(end)) : std::string();
}
bool safe_playlist(const std::vector<View>& lines, View base) {
    for (View line : lines) {
        if (line.front() != '#' && !is_safe_http_url(join_url(base, line))) return false;
        for (auto pos = line.find("URI="); pos != line.npos; pos = line.find("URI=", pos + 5)) {
            if (line.substr(pos + 4, 1) != "\"") return false;
            const auto end = line.find('"', pos + 5);
            if (end == line.npos || !is_safe_http_url(join_url(base, line.substr(pos + 5, end - pos - 5)))) return false;
        }
    }
    return true;
}
std::vector<std::vector<double>> fingerprints(const std::string& key, const std::string& url) {
    const std::string source = lower(key + " " + url);
    auto has = [&](View s) { return source.find(s) != source.npos; };
    std::vector<std::vector<double>> result;
    if (has("ffzy") || has("feifan")) result = {{4.866667, 3.333333, 5.6, 2.866667, 2.966667}, {6.033333, 3.333333, 5.766667, 2.233333}};
    if (has("360")) result.push_back({5, 5, 5, 2.567});
    if (has("dytt")) { result.push_back({5.567, 2.933, 5.7, 3.333, 1.533}); result.push_back({6.667, 2.133, 3.233, 3.733}); }
    return result;
}
struct Playlist { bool master = false, media = false; std::string variant, segment; int width=0,height=0; uint64_t bitrate=0; double seconds=0; };
Playlist parse_playlist(const std::vector<View>& lines) {
    Playlist result;
    uint64_t best = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto line = lines[i];
        if (starts(line, "#EXT-X-STREAM-INF:")) {
            result.master = true;
            const auto p = line.find("BANDWIDTH=");
            const uint64_t rate = p == line.npos ? 0 : std::strtoull(line.data() + p + 10, nullptr, 10);
            if (i + 1 < lines.size() && lines[i + 1].front() != '#') {
                if (result.variant.empty() || rate > best) {
                    result.variant = lines[i + 1]; best = rate; result.bitrate=rate;
                    auto resolution=attribute(line,"RESOLUTION");
                    if(!resolution.empty() && resolution.front()=='"')resolution.remove_prefix(1);
                    auto split=resolution.find('x');
                    if(split!=resolution.npos) { result.width=std::atoi(std::string(resolution.substr(0,split)).c_str());result.height=std::atoi(std::string(resolution.substr(split+1)).c_str()); }
                }
                ++i;
            }
        } else if (starts(line, "#EXTINF")) { result.media = true;if(result.segment.empty())result.seconds=std::atof(std::string(line.substr(8)).c_str()); }
        else if (line.front() != '#' && !result.master && result.segment.empty()) { result.segment = line; result.media = true; }
    }
    return result;
}
std::vector<std::string> extract_links(const std::string& body, const std::string& base, bool frames) {
    std::string text = body;
    for (const auto& escape : {std::string("\\/"), std::string("\\u002F"), std::string("\\u002f")})
        for (size_t p = 0; (p = text.find(escape, p)) != text.npos; ++p) text.replace(p, escape.size(), "/");
    const auto low = lower(text);
    std::vector<std::string> result;
    for (size_t pos = 0; result.size() < (frames ? 3u : 8u);) {
        const auto hit = low.find(frames ? "<iframe" : ".m3u8", pos);
        if (hit == low.npos) break;
        size_t begin = hit, end = hit + 5;
        pos = end;
        if (frames) {
            const auto tag_end = text.find('>', hit), src = low.find("src=", hit);
            if (tag_end == text.npos) break;
            pos = tag_end + 1;
            if (src == text.npos || src > tag_end) continue;
            begin = src + 4;
            const char quote = text[begin];
            end = (quote == '\'' || quote == '"') ? text.find(quote, ++begin) : text.find_first_of(" >", begin);
        } else {
            const char* delimiters = "\"'<> \n\r\t()\\";
            while (begin && View(delimiters).find(text[begin - 1]) == View::npos && text[begin - 1] != '=') --begin;
            end = text.find_first_of(delimiters, end);
        }
        const auto url = join_url(base, View(text).substr(begin, end == text.npos ? end : end - begin));
        if (is_safe_http_url(url) && std::find(result.begin(), result.end(), url) == result.end()) result.push_back(url);
    }
    return result;
}
std::string write_clean_m3u8(const std::string& text) {
#ifdef __ANDROID__
    (void)text;
    return {};
#else
    namespace fs = std::filesystem;
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    std::error_code ec;
    const auto dir = fs::u8path(data_dir()) / "hls_cache";
    fs::create_directories(dir, ec);
    if (ec) return {};
    fs::path temporary;
#ifdef _WIN32
    static std::atomic<unsigned> counter{0};
    HANDLE file = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 32 && file == INVALID_HANDLE_VALUE; ++attempt) {
        temporary = dir / ("hls-" + std::to_string(GetCurrentProcessId()) + "-" +
            std::to_string(GetTickCount64()) + "-" + std::to_string(counter++) + ".tmp");
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file == INVALID_HANDLE_VALUE) return {};
    DWORD written = 0;
    const bool ok = file != INVALID_HANDLE_VALUE && text.size() <= MAXDWORD &&
        WriteFile(file, text.data(), DWORD(text.size()), &written, nullptr) && written == text.size() && FlushFileBuffers(file);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
#else
    std::string name = (dir / "hls-XXXXXX").string();
    const int file = mkstemp(name.data());
    if (file < 0) return {};
    temporary = name;
    size_t offset = 0;
    while (offset < text.size()) {
        const auto count = write(file, text.data() + offset, text.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        offset += size_t(count);
    }
    const bool ok = offset == text.size() && fsync(file) == 0;
    close(file);
#endif
    const fs::path output = temporary.u8string() + ".m3u8";
#ifdef _WIN32
    const bool published = ok && MoveFileExW(temporary.c_str(), output.c_str(), MOVEFILE_WRITE_THROUGH);
#else
    const bool published = ok && link(temporary.c_str(), output.c_str()) == 0;
    if (published) unlink(temporary.c_str());
#endif
    if (!published) { fs::remove(temporary, ec); return {}; }
    std::vector<std::pair<fs::file_time_type, fs::path>> cache;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() == ".m3u8" && it->path() != output && it->is_regular_file(ec))
            cache.emplace_back(it->last_write_time(ec), it->path());
    }
    std::sort(cache.begin(), cache.end());
    for (size_t i = 0; i + 23 < cache.size(); ++i) fs::remove(cache[i].second, ec);
    return output.u8string();
#endif
}
Stream resolve_once(const std::string& url, const std::string& referer, int timeout, const std::string& key, int depth) {
    Stream result{url, url, referer, 0, 0, 0, {}};
    if (depth > 3 || !is_safe_http_url(url) || (!referer.empty() && !is_safe_http_url(referer))) return result;
    const bool playlist = lower(url).find("m3u8") != std::string::npos;
    if (!playlist) {
        result.kind = probe_url(url, timeout, referer);
        if (result.kind != 2) return result;
    }
    const Resp response = http_get_text(url, timeout, referer);
    if (response.ok() && response.body.find("#EXTM3U") != std::string::npos) {
        const auto lines = lines_of(response.body);
        if (!safe_playlist(lines, url)) { result.kind = 0; return result; }
        const auto pl = parse_playlist(lines);
        const std::string ref = referer.empty() ? url : referer;
        if (pl.master) {
            if(pl.variant.empty())return result;
            auto selected=resolve_once(join_url(url, pl.variant), ref, timeout, key, depth+1);
            if(selected.ok()){selected.width=pl.width;selected.height=pl.height;selected.bitrate_bps=pl.bitrate;}
            return selected;
        }
        const auto filtered = pl.media && g_ad_filter.load() ? filter_m3u8_playlist(response.body, url, key) : M3u8FilterResult();
        const auto clean = filtered.removed_segments ? parse_playlist(lines_of(filtered.text)) : pl;
        result.sample_url=clean.segment.empty()?std::string():join_url(url,clean.segment);
        result.sample_seconds=clean.seconds;
        result.referer=ref;
        if (!clean.segment.empty() && !url_reachable(join_url(url, clean.segment), timeout, ref) &&
            !url_reachable(join_url(url, clean.segment), timeout, {})) { result.kind = 0; return result; }
        if (filtered.removed_segments) {
            const auto path = write_clean_m3u8(filtered.text);
            if (!path.empty()) { result.url = path; result.ads_removed = filtered.removed_segments;
                result.ads_seconds = filtered.removed_seconds; result.ad_evidence = filtered.evidence; }
        }
        result.kind = 1;
        return result;
    }
    if (response.ok()) {
        if (classify_probe_bytes(response.body) == 1) { result.kind = 1; return result; }
        const auto player = extract_player_aaaa_url(response.body);
        if (!player.empty()) {
            auto stream = resolve_once(join_http_url(url, player), url, timeout, key, depth + 1);
            if (stream.ok()) return stream;
        }
        for (bool frames : {false, true}) for (const auto& link : extract_links(response.body, url, frames)) {
            auto stream = resolve_once(link, url, timeout, key, depth + 1);
            if (stream.ok()) return stream;
        }
    }
    if (playlist) result.kind = probe_url(url, timeout, referer) == 1 ? 1 : 0;
    return result;
}
} // namespace
std::string extract_player_aaaa_url(std::string_view html) {
    if (html.size() > 2 * 1024 * 1024) return {};
    const auto low = lower(html);
    for (size_t p = 0; (p = low.find('<', p)) != low.npos;) {
        if (low.compare(p, 4, "<!--") == 0) { auto e = low.find("-->", p + 4); if (e == low.npos) break; p = e + 3; continue; }
        size_t end = p + 1; char quote = 0;
        for (; end < html.size(); ++end) { char c = html[end]; if (quote) { if (c == quote) quote = 0; }
            else if (c == '\'' || c == '"') quote = c; else if (c == '>') break; }
        if (end == html.size()) break;
        const auto name_end = low.find_first_of(" />\t\r\n", p + 1);
        const auto tag = low.substr(p + 1, name_end - p - 1);
        bool script = tag == "script"; p = end + 1;
        if (tag == "style" || tag == "textarea" || tag == "title") {
            auto close = low.find("</" + tag, p); if (close == low.npos) break; p = close; continue;
        }
        if (!script) continue;
        auto close = low.find("</script", p);
        while (close != low.npos && close + 8 < low.size() && low[close + 8] != '>' && !ascii_space(low[close + 8])) close = low.find("</script", close + 8);
        if (close == low.npos) break;
        auto url = player_config_url(html.substr(p, close - p)); if (!url.empty()) return url; p = close;
    } return {};
}
void set_ad_filter_enabled(bool on) { g_ad_filter.store(on); }
bool ad_filter_enabled() { return g_ad_filter.load(); }
void set_playback_speed(float speed) { g_playback_speed.store(std::isfinite(speed) ? std::clamp(speed, 0.5f, 3.0f) : 1.0f); }
float playback_speed() { return g_playback_speed.load(); }
M3u8FilterResult filter_m3u8_playlist(const std::string& body, const std::string& base, const std::string& key) {
    auto preserve = [&](const char* reason) { return M3u8FilterResult{body, 0, 0, reason, {}}; };
    const auto lines = lines_of(body);
    bool ended = false;
    for (View line : lines) {
        if (line.front() != '#') { if (subtitle(line)) return preserve("subtitles"); continue; }
        if (starts(line, "#EXTINF:")) continue;
        if (line == "#EXT-X-ENDLIST") ended = true;
        if ((starts(line, "#EXT-X-KEY:") && attribute(line, "METHOD") != "NONE" && attribute(line, "METHOD") != "AES-128") ||
            starts(line, "#EXT-X-SESSION-KEY:")) return preserve("encrypted");
        if (starts(line, "#EXT-X-MEDIA:") || starts(line, "#EXT-X-STREAM-INF:")) return preserve("master");
        for (View tag : {"#EXT-X-PART", "#EXT-X-PRELOAD-HINT", "#EXT-X-SKIP", "#EXT-X-MAP:"})
            if (starts(line, tag)) return preserve("complex-timeline");
        for (View tag : {"#EXT-X-START", "#EXT-X-PROGRAM-DATE-TIME", "#EXT-X-DATERANGE", "#EXT-X-DISCONTINUITY-SEQUENCE"})
            if (starts(line, tag)) return preserve("anchored-timeline");
        if (starts(line, "#EXT-X-BYTERANGE:")) return preserve("byte-range");
        if (line.find("URI=") != line.npos && !starts(line, "#EXT-X-KEY:")) return preserve("complex-timeline");
    }
    if (!ended) return preserve("live-or-master");
    enum Evidence : unsigned { Cue = 1, Fingerprint = 2, Foreign = 4, Marker = 8, Path = 16 };
    struct Segment {
        View url, key;
        size_t begin, end, block, directory;
        double duration;
        unsigned evidence;
        bool boundary, implicit;
    };
    struct Block { double seconds = 0; bool main = false; };
    std::vector<Segment> segments;
    segments.reserve(lines.size() / 2);
    std::vector<View> header, prefixes;
    std::vector<Block> blocks(1);
    std::unordered_map<View, size_t> directories;
    std::deque<std::string> resolved; // Stable storage only for relative URLs and mixed-case directory keys.
    std::vector<double> seconds;
    View current_key;
    bool cue = false, armed = false, marker = false, boundary = false, implicit = false;
    size_t begin = 0;
    double duration = -1, total = 0;
    for (View line : lines) {
        if (starts(line, "#EXTINF:")) { duration = std::strtod(line.data() + 8, nullptr); prefixes.push_back(line); continue; }
        if (line.front() == '#') {
            if (starts(line, "# ppvod-ad-injected")) { armed = true; continue; }
            if (line == "#EXT-X-DISCONTINUITY") {
                marker = armed; armed = false; boundary = true;
                blocks.emplace_back(); prefixes.push_back(line); continue;
            }
            if (line == "#EXT-X-CUE-OUT" || starts(line, "#EXT-X-CUE-OUT:")) { cue = true; continue; }
            if (starts(line, "#EXT-X-CUE-OUT-CONT") || line == "#EXT-X-ENDLIST") continue;
            if (starts(line, "#EXT-X-CUE-IN")) { cue = false; continue; }
            if (starts(line, "#EXT-X-KEY:")) {
                if (rewrite_key(line, base).empty()) return preserve("invalid-uri");
                current_key = line;
                const auto iv = attribute(line, "IV");
                const bool explicit_iv = iv.size() >= 3 && iv.size() <= 34 && starts(lower(iv), "0x") &&
                    std::all_of(iv.begin() + 2, iv.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); });
                implicit = attribute(line, "METHOD") != "NONE" && !explicit_iv;
                continue;
            }
            const bool global = starts(line, "#EXTM3U") || starts(line, "#EXT-X-VERSION") || starts(line, "#EXT-X-PLAYLIST-TYPE") ||
                starts(line, "#EXT-X-MEDIA-SEQUENCE") || starts(line, "#EXT-X-TARGETDURATION") || starts(line, "#EXT-X-INDEPENDENT-SEGMENTS");
            (global ? header : prefixes).push_back(line);
            continue;
        }
        if (!(duration > 0) || !std::isfinite(duration)) return preserve("invalid-duration");
        View url = line;
        if (line.find("://") == line.npos) { resolved.push_back(join_url(base, line)); url = resolved.back(); }
        if (!is_safe_http_url(url)) return preserve("invalid-uri");
        const View clean = View(url).substr(0, url.find_first_of("?#"));
        const auto path = clean.find('/', clean.find("://") + 3);
        const View rest = clean.substr(clean.find("://") + 3);
        View directory = path == clean.npos ? rest : rest.substr(0, rest.rfind('/') + 1);
        if (std::any_of(directory.begin(), directory.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) {
            resolved.push_back(lower(directory)); directory = resolved.back();
        }
        const auto entry = directories.try_emplace(directory, seconds.size());
        if (entry.second) seconds.push_back(0);
        const size_t dir = entry.first->second;
        seconds[dir] += duration; total += duration; blocks.back().seconds += duration;
        const unsigned evidence = cue ? Cue : marker ? Marker : path != url.npos && starts(View(url).substr(path), "/video/adjump/") ? Path : 0u;
        segments.push_back({url, current_key, begin, prefixes.size(), blocks.size() - 1, dir, duration, evidence, boundary, implicit});
        begin = prefixes.size(); boundary = false; duration = -1;
    }
    if (cue) return preserve("unclosed-ad-break");
    if (segments.size() < 3) return preserve("short-playlist");
    for (const auto& fp : fingerprints(key, base)) for (size_t i = 0; i + fp.size() <= segments.size(); ++i) {
        if (!segments[i].boundary || (i + fp.size() < segments.size() && !segments[i + fp.size()].boundary)) continue;
        size_t n = 0;
        while (n < fp.size() && std::fabs(segments[i + n].duration - fp[n]) <= 0.04) ++n;
        if (n == fp.size()) for (size_t k = i; k < i + n; ++k) if (!segments[k].evidence) segments[k].evidence = Fingerprint;
    }
    const size_t main = size_t(std::max_element(seconds.begin(), seconds.end()) - seconds.begin());
    for (const auto& segment : segments) if (segment.directory == main) blocks[segment.block].main = true;
    if (blocks.size() > 1 && seconds[main] >= total * 0.80)
        for (auto& s : segments) if (!s.evidence && !blocks[s.block].main && blocks[s.block].seconds <= 60) s.evidence = Foreign;
    M3u8FilterResult result;
    unsigned evidence = 0;
    double run = 0;
    for (const auto& s : segments) {
        // Any removal before an implicit-IV segment changes its sequence, even a clear ad.
        if (s.implicit && (s.evidence || result.removed_segments)) return preserve("encrypted-implicit-iv");
        if (s.evidence) { ++result.removed_segments; result.removed_seconds += s.duration; evidence |= s.evidence; }
    }
    if (!result.removed_segments) return preserve("clean-or-unverified");
    if (size_t(result.removed_segments) == segments.size() || result.removed_seconds > total * 0.15) return preserve("safety-limit");
    for (const auto& s : segments) { run = s.evidence ? run + s.duration : 0; if (run > 90) return preserve("ad-block-too-long"); }
    result.text.reserve(body.size() + segments.size() * 32);
    auto emit = [&](View line) { result.text.append(line); result.text += '\n'; };
    for (View line : header) emit(line);
    View emitted_key;
    bool removed = false, kept = false;
    for (const auto& s : segments) {
        if (s.evidence) { removed = true; continue; }
        if (removed && kept && !s.boundary) emit("#EXT-X-DISCONTINUITY");
        if (s.key != emitted_key) { emit(s.key.empty() ? "#EXT-X-KEY:METHOD=NONE" : rewrite_key(s.key, base)); emitted_key = s.key; }
        for (size_t i = s.begin; i < s.end; ++i) emit(prefixes[i]);
        emit(s.url); kept = true; removed = false;
    }
    for (size_t i = begin; i < prefixes.size(); ++i) emit(prefixes[i]);
    emit("#EXT-X-ENDLIST");
    result.reason = "filtered";
    const char* names[] = {"cue", "fingerprint", "foreign", "marker", "path"};
    for (unsigned i = 0; i < 5; ++i) if (evidence & (1u << i)) { if (!result.evidence.empty()) result.evidence += ','; result.evidence += names[i]; }
    return result;
}
Stream resolve_stream(const std::string& url, const std::string& referer, int timeout_ms, const std::string& source_key) {
    return resolve_once(url, referer, timeout_ms, source_key, 0);
}

StreamQuality measure_stream_quality(const Stream& stream,int timeout_ms) {
    StreamQuality q; q.width=stream.width;q.height=stream.height;q.bitrate_bps=stream.bitrate_bps;
    if(!stream.ok()){q.note="无法解析";return q;}
    const std::string target=stream.sample_url.empty() ? (is_safe_http_url(stream.url)?stream.url:stream.raw_url) : stream.sample_url;
    if(!is_safe_http_url(target)){q.note="无可测速地址";return q;}
    HttpReq request;request.url=target;request.timeout_ms=std::clamp(timeout_ms,500,5000);
    request.decode_gzip=false;request.max_bytes=1024u*1024u;
    request.headers={{"Range","bytes=0-1048575"}};
    if(!stream.referer.empty())request.headers.emplace_back("Referer",stream.referer);
    using C=std::chrono::steady_clock; const auto started=C::now();
    uint64_t bytes=0,total=0;bool capped=false,accepted=false;std::string prefix,error;
    const int status=http_stream(request,[&](const Resp& response){
        accepted=response.status>=200 && response.status<300;
        const auto range=response.header("Content-Range");auto slash=range.find('/');
        if(slash!=range.npos)total=std::strtoull(range.c_str()+slash+1,nullptr,10);
        else if(response.status==200 && response.content_length>0)total=uint64_t(response.content_length);
        const auto type=lower(response.content_type);
        if(type.find("text/html")!=std::string::npos || type.find("application/json")!=std::string::npos)accepted=false;
        return accepted;
    },[&](const uint8_t* data,size_t size){
        bytes+=size;
        if(prefix.size()<256u*1024u)prefix.append(reinterpret_cast<const char*>(data),std::min(size,256u*1024u-prefix.size()));
        capped=bytes>=1024u*1024u || (bytes>=64u*1024u && C::now()-started>=std::chrono::milliseconds(900));
        return !capped;
    },&error);
    const double elapsed=std::max(.001,std::chrono::duration<double>(C::now()-started).count());
    q.latency_ms=int(elapsed*1000);q.sampled_bytes=bytes;
    q.playable=accepted && status>=200 && status<300 && bytes>0 && (error.empty() || capped);
    if(q.playable){
        q.speed_bps=uint64_t(double(bytes)*8/elapsed);
        if(!q.width || !q.height)sample_resolution(prefix,q.width,q.height);
        if(!q.bitrate_bps && stream.sample_seconds>0 && stream.sample_seconds<3600 && total>0){
            q.bitrate_bps=uint64_t(double(total)*8/stream.sample_seconds);q.bitrate_estimated=true;
        }
        q.note=q.width && q.height ? "" : "分辨率未知";
    } else q.note=error.empty()?"测速失败":error;
    return q;
}
} // namespace jy
