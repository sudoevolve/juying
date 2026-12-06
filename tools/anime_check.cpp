// Exercise production App matching/playback with deterministic offline providers.
#include "app.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>
using namespace jy;
namespace {
int mode = 0;
std::atomic<int> cms_searches{0};
std::string directory;
void require(bool ok, const char* message) { if (!ok) { std::fprintf(stderr,"FAIL %s\n",message); std::exit(1); } }
template<class F> void wait_for(App& app, F done) {
    const auto end = std::chrono::steady_clock::now()+std::chrono::seconds(8);
    while (std::chrono::steady_clock::now()<end) {
        { std::lock_guard<std::recursive_mutex> lock(app.mu); if(done()) return; }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(false,"async operation timed out");
}
KazumiRule rule(const std::string& key) {
    KazumiRule r; std::string error;
    const std::string host="https://"+key+".test";
    const auto json=R"({"api":"9","name":")"+key+R"(","baseURL":")"+host+R"(","searchApiConfig":{"request":{"url":")"+host+R"(/search"},"listPath":"$.list[*]","namePath":"$.name","sourcePath":"$.id"},"chapterApiConfig":{"request":{"url":")"+host+R"(/detail"},"format":"delimited","roadNamesPath":"$.from","roadEpisodesPath":"$.episodes"}})";
    require(kazumi_parse_rule(json,r,error),"fixture rule parses");r.key=key;r.builtin=true;return r;
}
Vod seed() { Vod v;v.src="bangumi";v.id="1";v.name="Test Anime";v.type_name="动漫";return v; }
void setup(App& app) {
    platform_set_io_cancelled(false);app.channel=3;app.kazumi_rules={rule("a"),rule("b")};
    Source s;s.key="cms";s.name="CMS";s.api="https://cms.test/api";s.alive=true;app.sources={s};
}
}
namespace jy {
Resp http_request(const HttpReq& req) {
    Resp r;r.status=200;r.final_url=req.url;r.content_type="application/json";
    const bool a=req.url.find("a.test")!=std::string::npos,b=req.url.find("b.test")!=std::string::npos;
    if(a || b) {
        if(req.url.find("/search")!=std::string::npos) {
            if(mode==0)std::this_thread::sleep_for(std::chrono::milliseconds(100));
            r.body=mode==1?R"({"list":[]})":R"({"list":[{"name":"Test Anime","id":"1"}]})";
        } else if(req.url.find("/detail")!=std::string::npos) {
            if(mode==2 || (mode==3 && a))r.body=R"({"from":"anime","episodes":""})";
            else {
                const std::string media=(mode==4 || (mode==5 && a))?"broken":"good.mp4";
                r.body="{\"from\":\"anime\",\"episodes\":\"E1$https://"+std::string(a?"a":"b")+".test/"+media+"#E2$https://"+std::string(a?"a":"b")+".test/"+media+"?episode=2\"}";
            }
        } else {r.status=404;r.err="not playable";}
    } else if(req.url.find("cms.test/api")!=std::string::npos) {
        if(req.url.find("wd=")!=std::string::npos)++cms_searches;
        r.body=R"({"code":1,"list":[{"vod_id":"cms1","vod_name":"Test Anime","type_name":"动漫","vod_play_from":"cms","vod_play_url":"E1$https://cms.test/good.mp4#E2$https://cms.test/good.mp4?episode=2"}]})";
    } else {r.status=404;r.err="unknown fixture";}
    return r;
}
Resp http_get_text(const std::string& url,int timeout,const std::string&) { HttpReq r;r.url=url;r.timeout_ms=timeout;return http_request(r); }
bool http_get_bytes(const std::string&,std::vector<uint8_t>&,int,const std::string&){return false;}
int http_stream(const HttpReq& req,const std::function<bool(const Resp&)>& headers,const std::function<bool(const uint8_t*,size_t)>& chunk,std::string*) {
    Resp r;r.status=206;r.content_type="video/mp4";r.content_length=65536;
    if(headers(r)){std::vector<uint8_t> bytes(65536,0);chunk(bytes.data(),bytes.size());}return 206;
}
int probe_url(const std::string& url,int,const std::string&){return url.find("good.mp4")!=std::string::npos?1:0;}
bool url_reachable(const std::string&,int,const std::string&){return true;}
bool decode_image(const std::vector<uint8_t>&,int,RawImage&){return false;}
std::string data_dir(){return directory;}
std::string launch_player(const std::string&,const std::string&,const std::string&,const std::string&){return "fixture player";}
std::string detect_player_label(const std::string&){return "fixture player";}
#ifdef _WIN32
bool set_clipboard(const std::string&){return true;}
std::string get_clipboard(){return {};}
#endif
bool open_external(const std::string&){return false;}
}
int main() {
    directory=(std::filesystem::temp_directory_path()/("juying-anime-check-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    std::filesystem::create_directories(directory);set_ad_filter_enabled(false);
    for(mode=0;mode<=3;++mode) {
        App app;setup(app);app.open_editorial(seed());wait_for(app,[&]{return !app.detail_loading;});
        if(mode==0)require(app.cur.src.rfind("kz:",0)==0,"Kazumi wins even when CMS responds first");
        if(mode==1 || mode==2)require(app.cur.src=="cms" && app.cur.ep_count()==2,"missing/empty Kazumi results fall back to CMS");
        if(mode==3)require(app.cur.src=="kz:b","empty first rule falls back to second built-in rule");
    }
    for(mode=4;mode<=5;++mode) {
        App app;setup(app);Vod v=seed();v.src="kz:a";v.routes={{"anime",{{"E1","https://a.test/broken"},{"E2","https://a.test/broken?episode=2"}}}};
        app.cur=v;app.page=Page::Detail;app.play(0,1);wait_for(app,[&]{return !app.play_busy;});
        require(!app.hist.empty() && app.hist.front().ep=="E2","fallback preserves requested episode");
        require(app.hist.front().src==(mode==4?"cms":"kz:b"),"failed playback tries second Kazumi before CMS");
    }
    mode=2;{ App app;setup(app);Vod v=seed();v.src="kz:a";app.open_detail(v);wait_for(app,[&]{return !app.detail_loading;});require(app.cur.src=="cms","saved Kazumi details can fall back to CMS"); }
    std::filesystem::remove_all(directory);
    std::puts("PASS anime priority, missing search, empty details, second built-in, playback fallback, episode preservation and saved details");
}
