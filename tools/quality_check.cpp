// Offline stream-quality integration: production parser/resolver/probe, fake HTTP.
#include "quality.h"
// Xlib defines Bool as a macro; JSON values must remain usable after aino's
// Linux implementation has included Xlib in the same translation unit.
#define Bool int
#include "json.h"
#undef Bool
#include <cstdio>
#include <cstdlib>
#include <map>
using namespace jy;
static void require(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL %s\n",message);std::exit(1);}}
namespace {
std::map<std::string,std::string> playlists;
bool html=false,fail=false;
std::string last_sample;
std::string sps(int width,int height){
    std::string bits;
    auto put=[&](unsigned v,unsigned n){for(unsigned i=n;i>0;--i)bits+=((v>>(i-1))&1)?'1':'0';};
    auto ue=[&](unsigned v){++v;unsigned n=0;for(unsigned x=v;x>1;x>>=1)++n;bits+=std::string(n,'0');put(v,n+1);};
    put(66,8);put(0,8);put(40,8);ue(0);ue(0);ue(0);ue(0);ue(1);put(0,1);
    ue(unsigned(width/16-1));ue(unsigned((height+15)/16-1));put(1,1);put(1,1);
    const unsigned crop=unsigned(((height+15)/16*16-height)/2);put(crop?1:0,1);if(crop){ue(0);ue(0);ue(0);ue(crop);}put(1,1);
    while(bits.size()%8)bits+='0';std::string raw;
    for(size_t i=0;i<bits.size();i+=8){unsigned v=0;for(size_t k=0;k<8;++k)v=(v<<1)|(bits[i+k]-'0');raw+=char(v);}
    std::string out("\0\0\1\x67",4);int zeros=0;
    for(unsigned char c:raw){if(zeros>=2 && c<=3){out+=char(3);zeros=0;}out+=char(c);zeros=c==0?zeros+1:0;}
    return out;
}
}
namespace jy {
Resp http_get_text(const std::string& url,int,const std::string&){Resp r;r.status=200;r.body=playlists[url];r.final_url=url;return r;}
int probe_url(const std::string&,int,const std::string&){return 1;}
bool url_reachable(const std::string&,int,const std::string&){return true;}
std::string data_dir(){return ".";}
int http_stream(const HttpReq& req,const std::function<bool(const Resp&)>& headers,const std::function<bool(const uint8_t*,size_t)>& chunk,std::string* error){
    last_sample=req.url;if(error)error->clear();
    Resp r;r.status=fail?403:206;r.content_type=html?"text/html":"video/mp2t";r.headers={{"Content-Range","bytes 0-65535/1000000"}};
    if(!headers(r))return r.status;
    auto payload=sps(1920,1080);payload.resize(65536,'\x47');
    const bool done=chunk(reinterpret_cast<const uint8_t*>(payload.data()),payload.size());
    if(!done && error)*error="Request cancelled";
    return r.status;
}
}
int main(){
    jy::JVal json;require(jy::json_parse("{\"enabled\":true}",json)&&json.find("enabled")->t==jy::JVal::T::Boolean,"JSON boolean enum is compatible with Xlib macros");
    set_ad_filter_enabled(false);
    playlists["https://fixture.test/master.m3u8"]="#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000000,RESOLUTION=640x360\nlow/index.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080\nhigh/index.m3u8\n";
    playlists["https://fixture.test/high/index.m3u8"]="#EXTM3U\n#EXTINF:2,\nfirst.ts\n#EXTINF:3,\nsecond.ts\n#EXT-X-ENDLIST\n";
    auto stream=resolve_stream("https://fixture.test/master.m3u8");
    require(stream.ok() && stream.width==1920 && stream.height==1080 && stream.bitrate_bps==5000000,"master quality retained through variant resolution");
    require(stream.sample_seconds==2 && stream.sample_url=="https://fixture.test/high/first.ts","first segment duration and relative URL");
    auto q=measure_stream_quality(stream);require(q.playable && q.width==1920 && q.bitrate_bps==5000000 && q.speed_bps>0,"probe declared quality and measured speed");
    require(last_sample==stream.sample_url,"probe media segment rather than API");
    stream.width=stream.height=0;stream.bitrate_bps=0;q=measure_stream_quality(stream);
    require(q.playable && q.width==1920 && q.height==1080 && q.bitrate_estimated && q.bitrate_bps==4000000,"SPS dimensions and duration-based bitrate estimate");
    html=true;require(!measure_stream_quality(stream).playable,"HTML response is not playable");html=false;
    fail=true;require(!measure_stream_quality(stream).playable,"HTTP error is not playable");fail=false;
    int w=0,h=0;require(!sample_resolution("broken",w,h) && !w && !h,"truncated input remains unknown");
    for(auto dimensions:{std::pair<int,int>{1920,1080},{1280,720},{640,480}}){w=h=0;require(sample_resolution(sps(dimensions.first,dimensions.second),w,h)&&w==dimensions.first&&h==dimensions.second,"SPS cropping and dimensions");}
    StreamQuality high,low;high.playable=low.playable=true;
    high.width=3840;high.height=2160;high.bitrate_bps=20000000;high.speed_bps=40000000;
    low.width=1920;low.height=1080;low.bitrate_bps=5000000;low.speed_bps=50000000;
    require(quality_better(high,low),"highest quality with sufficient throughput");
    high.speed_bps=10000000;require(quality_better(low,high),"smoothness wins over unsustainable 4K");
    high=low;high.speed_bps=60000000;require(quality_better(high,low),"speed breaks equal-quality tie");
    high.playable=false;require(quality_better(low,high),"failed source never wins");
    std::puts("PASS quality metadata, real segment probe, SPS resolution, bitrate estimates, errors and selection policy");
}
