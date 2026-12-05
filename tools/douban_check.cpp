#include "douban.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "platform.h"
#include "text.h"

namespace {
int mock_mode = 0; // 0: disabled, 1: mikan fallback, 2: bilibili fallback
}

namespace jy {
Resp http_get_text(const std::string& url, int, const std::string&) {
    Resp response;
    if (mock_mode == 1 && url.find("mikanime.tv") != std::string::npos) {
        response.status = 200;
        response.body =
            R"(<div class="sk-bangumi" data-dayofweek="0"><ul><li>)"
            R"(<span data-src="/images/Bangumi/202604/257a9ec8.jpg?width=400&amp;height=400&amp;format=webp"></span>)"
            R"(<div class="date-text">2026/12/05 更新</div>)"
            R"(<a class="an-text" title="&#x8F7B;&#x677E;&#x718A;">&#x8F7B;&#x677E;&#x718A;</a></li></ul></div>)"
            R"(<div class="sk-bangumi" data-dayofweek="1"><ul><li>)"
            R"(<span data-src="/images/Bangumi/202604/test.jpg?format=webp"></span>)"
            R"(<a class="an-text" title="&#x540D;&#x4FA6;&#x63A2;&#x67EF;&#x5357;">x</a></li></ul></div>)";
        return response;
    }
    if (mock_mode == 2 && url.find("api.bilibili.com") != std::string::npos) {
        response.status = 200;
        response.body =
            R"({"code":0,"result":[{"day_of_week":7,"episodes":[{"title":"周日番剧","cover":"http://i0.hdslb.com/a.jpg","pub_index":"第5话","pub_time":"20:00"}]}]})";
        return response;
    }
    response.err = "network disabled in parser regression test";
    return response;
}
}

namespace {
int failures = 0;
void check(bool ok, const char* label) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}
}

int main(int argc, char** argv) {
    std::string err;
    const auto page = jy::parse_douban_collection(
        R"({"start":0,"count":2,"total":41,"subject_collection_items":[
          {"id":"movie-1","title":"封面对象电影","cover":{"url":"https://img.example/poster.jpg","width":1080,"height":1350},"rating":{"value":8.2},"year":"2026","type":"movie"},
          {"id":"movie-2","title":"旧格式电影","pic":{"large":"https://img.example/large.jpg","normal":"https://img.example/normal.jpg"},"rating":{"value":7.1}}
        ]})",
        "movie_latest", 0, 2, err);
    check(err.empty() && page.items.size() == 2, "parse current Rexxar movie page");
    check(!page.items.empty() && page.items[0].pic == "https://img.example/poster.jpg",
          "parse current cover.url poster");
    check(page.items.size() > 1 && page.items[1].pic == "https://img.example/large.jpg",
          "preserve legacy pic.large poster");
    check(page.more, "preserve paging metadata");
    check(!page.items.empty() && page.items[0].badge == "电影" && page.items[0].year == "2026",
          "preserve movie metadata");
    const auto invalid = jy::parse_douban_collection("not json", "movie_latest", 0, 20, err);
    check(invalid.items.empty() && !err.empty(), "reject invalid page");

    check(jy::html_unescape("&#x8F7B;&#x677E;&#x718A; &#65;&amp;&#x31;") == "轻松熊 A&1",
          "decode hex and decimal HTML entities");
    {
        mock_mode = 1;
        std::vector<jy::BangumiDay> cal;
        const bool ok = jy::bangumi_fetch_calendar(cal, err);
        check(ok && err.empty() && cal.size() == 7, "mikan fallback succeeds when api.bgm.tv fails");
        check(cal[6].items.size() == 1 && cal[6].items[0].name == "轻松熊" &&
              cal[6].items[0].pic == "https://mikanime.tv/images/Bangumi/202604/257a9ec8.jpg?width=400&height=400&format=jpg" &&
              cal[6].items[0].year == "2026",
              "mikan Sunday item decodes title, jpeg cover and year");
        check(cal[0].items.size() == 1 && cal[0].items[0].name == "名侦探柯南",
              "mikan Monday item maps to index 0");
    }
    {
        mock_mode = 2;
        std::vector<jy::BangumiDay> cal;
        const bool ok = jy::bangumi_fetch_calendar(cal, err);
        check(ok && err.empty() && cal.size() == 7 && cal[6].items.size() == 1 &&
              cal[6].items[0].name == "周日番剧" && cal[6].items[0].pic == "https://i0.hdslb.com/a.jpg" &&
              cal[6].items[0].badge == "第5话",
              "bilibili fallback succeeds when both api.bgm.tv and mikan fail");
    }
    mock_mode = 0;

    for (int i = 1; i < argc; ++i) {
        std::ifstream file(argv[i], std::ios::binary);
        const std::string body((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        const auto live = jy::parse_douban_collection(body, "movie_latest", 0, 21, err);
        const size_t with_covers = static_cast<size_t>(std::count_if(
            live.items.begin(), live.items.end(), [](const jy::ChartItem& item) { return !item.pic.empty(); }));
        std::printf("FILE %s: %zu/%zu movie covers\n", argv[i], with_covers, live.items.size());
        check(live.items.size() >= 10 && with_covers >= 10, "live movie collection has poster URLs");
    }
    std::printf("Douban checks: %s\n", failures ? "FAILED" : "PASS");
    return failures ? 1 : 0;
}
