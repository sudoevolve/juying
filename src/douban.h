// Discovery shelves and Bangumi calendar; playback still uses the CMS sources.
#pragma once
#include <string>
#include <vector>
namespace jy {
struct ChartItem {
    std::string douban_id, name, alias;
    std::string pic, backdrop; // Poster and 16:9 still.
    std::string year, extra, badge, remark;
    double rate = 0.0;
};
struct ChartPage {
    std::vector<ChartItem> items;
    bool more = false;
};
constexpr int kChartTabs = 4;
const char* chart_title(int tab);
int chart_page_size(int tab);
// Page numbers start at zero; errors leave items empty and set err.
ChartPage chart_fetch_page(int tab, int page, std::string& err);
ChartPage douban_fetch_collection(const std::string& collection, int start, int count, std::string& err);
ChartPage parse_douban_collection(const std::string& body, const std::string& collection, int start, int count, std::string& err);
std::string douban_fetch_still(const std::string& douban_id);
struct BangumiDay {
    int weekday = 1; // days[0..6] correspond to Monday..Sunday.
    std::string label;
    std::vector<ChartItem> items;
};
bool bangumi_fetch_calendar(std::vector<BangumiDay>& out, std::string& err);
} // namespace jy
