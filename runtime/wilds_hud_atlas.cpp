#include "wilds_hud_atlas.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "imgui_internal.h"
#include "logwriter.h"
#include "overlay.h"

namespace {
struct AtlasSource { const uint8_t *bytes; size_t size; int width, height; const char *name; };
struct AtlasTexture { ImTextureData *texture=nullptr; bool attempted=false; bool failed_logged=false; };
AtlasTexture g_atlases[WHA_COUNT];

#if defined(__has_include)
#  if __has_include("wilds_hud_atlas_embedded.inc")
#    include "wilds_hud_atlas_embedded.inc"
#    define WILDS_HUD_HAS_EMBEDDED_ATLASES 1
#  endif
#endif
#ifndef WILDS_HUD_HAS_EMBEDDED_ATLASES
#  define WILDS_HUD_HAS_EMBEDDED_ATLASES 0
#endif

const AtlasSource *source_for(int atlas) {
#if WILDS_HUD_HAS_EMBEDDED_ATLASES
    static const AtlasSource sources[WHA_COUNT] = {
        {WILDS_HUD_ATLAS_0_BYTES, WILDS_HUD_ATLAS_0_SIZE, 1024, 512, "icons/numerals"},
        {WILDS_HUD_ATLAS_1_BYTES, WILDS_HUD_ATLAS_1_SIZE, 512, 512, "frames/panels"},
        {WILDS_HUD_ATLAS_2_BYTES, WILDS_HUD_ATLAS_2_SIZE, 512, 1024, "blade masks"},
        {WILDS_HUD_ATLAS_3_BYTES, WILDS_HUD_ATLAS_3_SIZE, 512, 512, "weapon gauges"}
    };
    return atlas>=0 && atlas<WHA_COUNT ? &sources[atlas] : nullptr;
#else
    (void)atlas; return nullptr;
#endif
}

bool load_texture(int atlas) {
    if(atlas<0 || atlas>=WHA_COUNT) return false;
    AtlasTexture &state=g_atlases[atlas];
    if(state.texture) return true;
    if(state.attempted) return false;
    state.attempted=true;
    const AtlasSource *src=source_for(atlas);
    if(!src || !src->bytes || !src->size) {
        if(!state.failed_logged) {
            rt_logf("[hud/wilds] atlas %d not embedded; procedural fallback active\n",atlas);
            state.failed_logged=true;
        }
        return false;
    }
    SDL_IOStream *io=SDL_IOFromConstMem(src->bytes,src->size);
    if(!io) { rt_logf("[hud/wilds] %s: memory stream failed: %s\n",src->name,SDL_GetError()); return false; }
    SDL_Surface *decoded=SDL_LoadSurface_IO(io,true);
    if(!decoded) { rt_logf("[hud/wilds] %s: PNG decode failed: %s\n",src->name,SDL_GetError()); return false; }
    SDL_Surface *rgba=SDL_ConvertSurface(decoded,SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(decoded);
    if(!rgba) { rt_logf("[hud/wilds] %s: RGBA conversion failed: %s\n",src->name,SDL_GetError()); return false; }
    if(rgba->w!=src->width || rgba->h!=src->height || rgba->pitch<rgba->w*4 || !rgba->pixels) {
        rt_logf("[hud/wilds] %s: unexpected decoded dimensions/pitch\n",src->name);
        SDL_DestroySurface(rgba); return false;
    }
    ImTextureData *tex=IM_NEW(ImTextureData)();
    if(!tex) { SDL_DestroySurface(rgba); return false; }
    tex->Create(ImTextureFormat_RGBA32,rgba->w,rgba->h);
    tex->UseColors=true;
    const size_t row_bytes=(size_t)rgba->w*4u;
    for(int y=0;y<rgba->h;y++) {
        const uint8_t *from=(const uint8_t*)rgba->pixels+(size_t)y*(size_t)rgba->pitch;
        uint8_t *to=tex->Pixels+(size_t)y*row_bytes;
        std::memcpy(to,from,row_bytes);
    }
    SDL_DestroySurface(rgba);
    ImGui::RegisterUserTexture(tex);
    state.texture=tex;
    rt_logf("[hud/wilds] loaded %s %dx%d (%zu PNG bytes)\n",src->name,src->width,src->height,src->size);
    return true;
}
} // namespace

bool wilds_hud_atlas_load(int atlas) { return load_texture(atlas); }
bool wilds_hud_atlas_ready(int atlas) { return atlas>=0 && atlas<WHA_COUNT && g_atlases[atlas].texture; }

bool wilds_hud_atlas_draw_region(ImDrawList *dl,int atlas,int sx,int sy,int sw,int sh,
                                 ImVec2 d0,ImVec2 d1,ImU32 tint) {
    if(!dl || !load_texture(atlas)) return false;
    const AtlasSource *src=source_for(atlas);
    ImTextureData *tex=g_atlases[atlas].texture;
    if(!src || !tex || sx<0 || sy<0 || sw<=0 || sh<=0 ||
       sx>src->width-sw || sy>src->height-sh || d1.x<=d0.x || d1.y<=d0.y) return false;
    const ImVec2 uv0((float)sx/src->width,(float)sy/src->height);
    const ImVec2 uv1((float)(sx+sw)/src->width,(float)(sy+sh)/src->height);
    dl->AddImage(tex->GetTexRef(),d0,d1,uv0,uv1,tint);
    return true;
}

bool wilds_hud_atlas_draw_nine_slice(ImDrawList *dl,int atlas,int sx,int sy,int sw,int sh,
                                     ImVec2 d0,ImVec2 d1,float border,ImU32 tint) {
    if(border<=0.f || !dl || !load_texture(atlas)) return false;
    const AtlasSource *src=source_for(atlas);
    if(!src || sx<0 || sy<0 || sw<=0 || sh<=0 || sx>src->width-sw || sy>src->height-sh ||
       d1.x<=d0.x || d1.y<=d0.y) return false;
    const float bx=std::min({border,sw*.5f,(d1.x-d0.x)*.5f});
    const float by=std::min({border,sh*.5f,(d1.y-d0.y)*.5f});
    const float xs[4]={(float)sx,(float)sx+border,(float)(sx+sw)-border,(float)(sx+sw)};
    const float ys[4]={(float)sy,(float)sy+border,(float)(sy+sh)-border,(float)(sy+sh)};
    const float xd[4]={d0.x,d0.x+bx,d1.x-bx,d1.x};
    const float yd[4]={d0.y,d0.y+by,d1.y-by,d1.y};
    for(int row=0;row<3;row++) for(int col=0;col<3;col++) {
        const int cw=(int)(xs[col+1]-xs[col]), ch=(int)(ys[row+1]-ys[row]);
        if(cw<=0 || ch<=0 || xd[col+1]<=xd[col] || yd[row+1]<=yd[row]) continue;
        if(!wilds_hud_atlas_draw_region(dl,atlas,(int)xs[col],(int)ys[row],cw,ch,
              ImVec2(xd[col],yd[row]),ImVec2(xd[col+1],yd[row+1]),tint)) return false;
    }
    return true;
}
void wilds_hud_atlas_release() {
    for(AtlasTexture &atlas:g_atlases) {
        if(atlas.texture) overlay_retire_texture(atlas.texture);
        atlas=AtlasTexture{};
    }
}
