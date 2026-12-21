#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "config.h"
#include "hunt_bars.h"
#include "imgui.h"
namespace {
struct Picture { float x, y, w, h; };
Picture picture(float display_w, float display_h) {
    float aspect = g_render_aspect > 0.0f ? g_render_aspect : display_w / display_h;
    float w = display_w, h = display_w / aspect;
    if (h > display_h) { h = display_h; w = display_h * aspect; }
    return {(display_w - w) * 0.5f, (display_h - h) * 0.5f, w, h};
}
ImU32 alpha_of(ImU32 colour, float alpha) {
    const unsigned a = (unsigned)std::clamp(((colour >> 24) & 0xffu) * alpha, 0.0f, 255.0f);
    return (colour & 0x00ffffffu) | (a << 24);
}
float fit_name(ImFont *font, float size, const char *source, float room, char *out, size_t capacity) {
    out[0] = 0;
    if (!source || !*source || room <= 0.0f) return 0.0f;
    float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, source).x;
    if (width <= room) { std::snprintf(out, capacity, "%s", source); return width; }
    const char *ellipsis = font->IsGlyphInFont(0x2026) ? "\xe2\x80\xa6" : "...";
    for (size_t n = std::strlen(source); n > 0;) {
        do { --n; } while (n > 0 && (static_cast<unsigned char>(source[n]) & 0xc0u) == 0x80u);
        size_t end = n;
        while (end > 0 && source[end - 1] == ' ') --end;
        if (!end) break;
        char candidate[96];
        std::snprintf(candidate, sizeof candidate, "%.*s%s", (int)std::min(end, sizeof candidate - 8), source, ellipsis);
        width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, candidate).x;
        if (width <= room) { std::snprintf(out, capacity, "%s", candidate); return width; }
    }
    return 0.0f;
}
void draw_bars(ImDrawList *draw, const HuntBarsView &view, const Picture &pic) {
    if (view.nbar <= 0 || pic.w <= 0.0f || pic.h <= 0.0f) return;
    constexpr float kLength=0.46f, kHeight=0.03f, kMargin=0.02f, kGap=0.30f, kAway=0.55f, kName=0.45f;
    constexpr ImU32 kWine=IM_COL32(50,25,24,255), kRule=IM_COL32(176,34,30,255), kMoss=IM_COL32(80,142,54,255);
    constexpr ImU32 kDeep=IM_COL32(28,20,15,255), kInk=IM_COL32(244,232,200,255), kGood=IM_COL32(132,204,96,255);
    constexpr ImU32 kGold=IM_COL32(222,186,96,255), kBad=IM_COL32(236,84,64,255);
    const float bh=std::max(6.0f,std::floor(kHeight*pic.h+0.5f)), gap=std::max(2.0f,std::floor(kGap*bh+0.5f));
    const float bw=std::min(kLength*pic.h,pic.w*0.90f), x=pic.x+(pic.w-bw)*0.5f;
    float y=std::floor(pic.y+kMargin*pic.h);
    const float line=std::max(1.0f,std::floor(bh*0.09f+0.5f)), pad=std::max(2.0f,std::floor(bh*0.25f));
    const float text=std::max(6.0f,std::floor(bh*0.64f)), groove=std::max(2.0f,std::floor(bh*0.36f));
    const float hp_room=std::min(4.4f*bh,bw*0.55f);
    ImFont *font=ImGui::GetFont();
    draw->PushClipRect(ImVec2(pic.x,pic.y),ImVec2(pic.x+pic.w,pic.y+pic.h),true);
    for(int i=0;i<view.nbar;i++,y+=bh+gap) {
        const HuntBar &bar=view.bar[i];
        const float alpha=bar.here?1.0f:kAway, fill=bar.max>0?std::clamp((float)bar.hp/(float)bar.max,0.0f,1.0f):0.0f;
        const ImU32 colour=fill>0.5f?kGood:fill>0.25f?kGold:kBad;
        const ImVec2 p0(x,y),p1(x+bw,y+bh);
        draw->AddRectFilled(p0,p1,alpha_of(kWine,alpha));
        draw->AddRect(p0,p1,alpha_of(IM_COL32(0,0,0,255),alpha),0.0f,0,line);
        draw->AddRectFilled(p0,ImVec2(p1.x,p0.y+line),alpha_of(kRule,alpha));
        draw->AddRectFilled(ImVec2(p0.x,p0.y+line),ImVec2(p1.x,p0.y+line*1.7f),alpha_of(kMoss,alpha));
        draw->AddRectFilled(ImVec2(p0.x,p1.y-line*1.7f),ImVec2(p1.x,p1.y-line),alpha_of(kMoss,alpha));
        draw->AddRectFilled(ImVec2(p0.x,p1.y-line),p1,alpha_of(kRule,alpha));
        const float room=std::max(4.0f,bw-hp_room-2.0f*pad);
        char name[64]; const float nw=fit_name(font,text,bar.name,kName*room,name,sizeof name);
        const float track_w=std::max(4.0f,room-(nw>0.0f?nw+pad:0.0f));
        const ImVec2 t0(x+pad+(nw>0.0f?nw+pad:0.0f),y+std::floor((bh-groove)*0.5f)),t1(t0.x+track_w,t0.y+groove);
        if(nw>0.0f) {
            const ImVec2 ns=font->CalcTextSizeA(text,FLT_MAX,0.0f,name),at(x+pad,y+bh*0.5f-ns.y*0.5f);
            draw->AddText(font,text,ImVec2(at.x+text*0.05f,at.y+text*0.06f),alpha_of(IM_COL32(0,0,0,200),alpha),name);
            draw->AddText(font,text,at,alpha_of(kInk,alpha),name);
        }
        draw->AddRectFilled(ImVec2(t0.x-line,t0.y-line),ImVec2(t1.x+line,t1.y+line),alpha_of(IM_COL32(0,0,0,255),alpha*0.8f));
        draw->AddRectFilled(t0,t1,alpha_of(kDeep,alpha));
        if(fill>0.0f) {
            const float fx=t0.x+track_w*fill;
            draw->AddRectFilled(t0,ImVec2(fx,t1.y),alpha_of(colour,alpha));
            draw->AddRectFilled(t0,ImVec2(fx,t0.y+std::max(1.0f,groove*0.34f)),alpha_of(IM_COL32(255,255,255,70),alpha));
        }
        char hp[32]; std::snprintf(hp,sizeof hp,"%d / %d",bar.hp,bar.max);
        const ImVec2 hs=font->CalcTextSizeA(text,FLT_MAX,0.0f,hp),ha(x+bw-pad-hs.x,y+bh*0.5f-hs.y*0.5f);
        draw->AddText(font,text,ImVec2(ha.x+text*0.05f,ha.y+text*0.06f),alpha_of(IM_COL32(0,0,0,200),alpha),hp);
        draw->AddText(font,text,ha,alpha_of(kInk,alpha),hp);
    }
    draw->PopClipRect();
}
}
extern "C" void huntbars_draw(float display_w,float display_h) {
    if(display_w<=0.0f||display_h<=0.0f)return;
    HuntBarsView view{};
    if(!huntbars_view(&view))return;
    draw_bars(ImGui::GetBackgroundDrawList(),view,picture(display_w,display_h));
}
