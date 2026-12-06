#pragma once
#include "platform.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace jy {
// Unknown quality never masquerades as 1080p. Among streams with measured
// headroom prefer resolution/bitrate, then speed; otherwise prefer the faster
// measured stream. A 35% margin allows for the short sample's variability.
inline bool quality_better(const StreamQuality& a, const StreamQuality& b) {
    if (a.playable != b.playable) return a.playable;
    if (!a.playable) return false;
    auto tier = [](const StreamQuality& q) {
        if (!q.speed_bps) return 0;
        if (!q.bitrate_bps) return 1;
        return double(q.speed_bps) >= double(q.bitrate_bps)*1.35 ? 3 : 2;
    };
    const int ta = tier(a), tb = tier(b);
    if (ta != tb) return ta > tb;
    if (ta == 3) {
        const int64_t pa = int64_t(a.width)*a.height, pb = int64_t(b.width)*b.height;
        if (pa != pb) return pa > pb;
        if (a.bitrate_bps != b.bitrate_bps) return a.bitrate_bps > b.bitrate_bps;
    }
    if (a.speed_bps != b.speed_bps) return a.speed_bps > b.speed_bps;
    if (a.latency_ms != b.latency_ms) return a.latency_ms >= 0 && (b.latency_ms < 0 || a.latency_ms < b.latency_ms);
    return false;
}

// Read H.264 SPS from an Annex-B prefix (including TS payloads). Encrypted,
// unsupported codecs and incomplete headers remain unknown; no title guessing.
inline bool sample_resolution(std::string_view bytes, int& width, int& height) {
    struct Bits {
        std::vector<uint8_t> data; size_t pos = 0; bool ok = true;
        unsigned get(unsigned n) {
            if (n > 32 || pos+n > data.size()*8) { ok = false; return 0; }
            unsigned v = 0;
            for (unsigned i=0;i<n;++i) { v=(v<<1)|((data[pos/8]>>(7-pos%8))&1);++pos; }
            return v;
        }
        unsigned ue() {
            unsigned zeros=0; while (ok && get(1)==0) { if (++zeros>30) {ok=false;return 0;} }
            return ok ? ((1u<<zeros)-1)+get(zeros) : 0;
        }
        int se() { const unsigned v=ue();return (v&1) ? int((v+1)/2) : -int(v/2); }
    };
    for (size_t n=0;n+8<bytes.size();++n) {
        if (bytes[n]!=0 || bytes[n+1]!=0 || uint8_t(bytes[n+2])!=1 || (uint8_t(bytes[n+3])&31)!=7) continue;
        Bits b;
        for (size_t k=n+4;k<bytes.size() && b.data.size()<256;++k) {
            if (k+2<bytes.size() && bytes[k]==0 && bytes[k+1]==0 && uint8_t(bytes[k+2])==1) break;
            if (k>=n+6 && uint8_t(bytes[k])==3 && bytes[k-1]==0 && bytes[k-2]==0) continue;
            b.data.push_back(uint8_t(bytes[k]));
        }
        const unsigned profile=b.get(8); b.get(16); b.ue();
        unsigned chroma=1; bool separate=false;
        if (profile==100 || profile==110 || profile==122 || profile==244 || profile==44 || profile==83 || profile==86 || profile==118 || profile==128 || profile==138 || profile==139 || profile==134 || profile==135) {
            chroma=b.ue();if(chroma>3) continue;
            if(chroma==3) separate=b.get(1)!=0;
            b.ue(); b.ue(); b.get(1);
            if(b.get(1)) for(unsigned i=0;i<(chroma==3?12u:8u);++i) if(b.get(1)) {
                int last=8,next=8;
                for(unsigned j=0;j<(i<6?16u:64u);++j) {if(next) next=(last+b.se()+256)%256;last=next?next:last;}
            }
        }
        b.ue(); const unsigned order=b.ue();
        if(order==0) b.ue();
        else if(order==1) {b.get(1);b.se();b.se();unsigned count=b.ue();if(count>256)continue;for(unsigned i=0;i<count;++i)b.se();}
        else if(order>2) continue;
        b.ue(); b.get(1);
        const unsigned wm=b.ue(), hm=b.ue(); const unsigned frame=b.get(1);
        if(!frame)b.get(1);b.get(1);
        unsigned left=0,right=0,top=0,bottom=0;
        if(b.get(1)){left=b.ue();right=b.ue();top=b.ue();bottom=b.ue();}
        if(!b.ok || wm>1023 || hm>1023 || left+right>16384 || top+bottom>16384)continue;
        const unsigned format=separate?0:chroma;
        const int cropx=(format==1 || format==2)?2:1;
        const int cropy=(format==1?2:1)*(2-int(frame));
        const int w=int(wm+1)*16-int(left+right)*cropx;
        const int h=int(hm+1)*16*(2-int(frame))-int(top+bottom)*cropy;
        if(w>=64 && h>=64 && w<=16384 && h<=16384){width=w;height=h;return true;}
    }
    // ISO BMFF visual sample entry: type + 28 bytes = width/height fields.
    for(size_t i=4;i+32<bytes.size();++i) if(bytes.substr(i,4)=="avc1" || bytes.substr(i,4)=="hvc1" || bytes.substr(i,4)=="hev1") {
        auto be16=[&](size_t p){return int(uint8_t(bytes[p]))*256+uint8_t(bytes[p+1]);};
        const int w=be16(i+28),h=be16(i+30);
        if(w>=64 && h>=64 && w<=16384 && h<=16384){width=w;height=h;return true;}
    }
    return false;
}
} // namespace jy
