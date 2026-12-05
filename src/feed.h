// Recursive CMS discovery supports TVBox, LibreTV, MoonTV and monitoring feeds.
#pragma once
#include <string>
#include <vector>
namespace jy {
struct FeedSite {
    std::string name, api;
    int uptime = -1; // Percentage; negative means unknown.
    double rating = 0.0;
    int response_ms = -1;
    bool marked_down = false;
};
struct FeedLink {
    std::string name, url;
};
// Catalog URLs are subscriptions to parse, not CMS endpoints themselves.
std::vector<FeedLink> parse_feed_catalog(const std::string& body);
bool looks_like_cms_api(const std::string& url);
std::string host_of(const std::string& url);
std::vector<FeedSite> parse_feed(const std::string& body, std::string& err);
// One entry per host, ranked by health/uptime/rating/latency; ties remain stable.
std::vector<FeedSite> merge_sites(std::vector<FeedSite> sites, size_t limit, int* dup_dropped = nullptr);
} // namespace jy
