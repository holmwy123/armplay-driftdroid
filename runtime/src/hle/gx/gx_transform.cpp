// gx_transform.cpp - Viewport, Projection, and Matrix Functions
#include <algorithm>
#include <cmath>
#include "isa/big_endian.h"
#include "gx_internal.h"

namespace {
    static inline void SwapBeF32ArrayToHost(const uint32_t* srcBe, float* dst, size_t count) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(srcBe);
        for (size_t i = 0; i < count; ++i) {
            dst[i] = BigEndian::ReadFloat32(bytes + i * sizeof(uint32_t));
        }
    }

    static void UpdateProjectionVectorFromMatrix(const float* mtxRowMajor, GXProjectionType projType) {
        g_projectionVector[0] = (projType == GX_PERSPECTIVE) ? 0.0f : 1.0f;
        g_projectionVector[1] = mtxRowMajor[0];
        g_projectionVector[3] = mtxRowMajor[5];
        g_projectionVector[5] = mtxRowMajor[10];
        g_projectionVector[6] = mtxRowMajor[11];
        if (projType == GX_PERSPECTIVE) {
            g_projectionVector[2] = mtxRowMajor[2];
            g_projectionVector[4] = mtxRowMajor[6];
        } else {
            g_projectionVector[2] = mtxRowMajor[3];
            g_projectionVector[4] = mtxRowMajor[7];
        }
    }

    static void UpdateProjectionVectorFromProjV(const float* projV) {
        std::memcpy(g_projectionVector, projV, sizeof(g_projectionVector));
    }

}

// ============================================================================
// ArmPlay Link race, each phone full screen ("own view", 2026-12-23): the race stays the game's 2-player split screen on both phones
// (the same race, so nothing changes for the lockstep), and only the drawing changes: this phone's player's half (player 1 the top
// half, player 2 the bottom) is drawn over the whole screen, the projection's height halved so it isn't stretched, and the other
// half isn't drawn (a 1x1 scissor in the corner). ArmPlayLinkViewHalf (armplay_link.cpp): -1 off, else the half to show.
// ============================================================================
extern "C" int ArmPlayLinkViewHalf();
namespace {
float s_fullH = 0.0f;           // the full frame's height (the tallest viewport that starts at the top)
int s_vpClass = -1;             // the current viewport: -1 not a half (or off), 1 this phone's half, 2 the other half
// (2026-12-23 13:07, user's screenshots: the 3D view filled each phone, but the 2-player HUD is drawn over the whole frame in one
// go (both players' place, lap, minimap, the dividing line). So a centred 2D projection (the HUD's; the effects' 2D is from the
// corner) on the full frame is moved so this phone's half sits in the middle of the screen, same shape, and only that band is
// drawn: the other player's HUD and the line are cut off)
bool s_hudBand = false;
float s_rawProj[16];
int s_rawProjType = -1;
void IssueScissor();
int HalfOf(float t, float h) {
    if (s_fullH <= 0.0f || h <= 0.0f || h > s_fullH * 0.75f) return -1;
    return (t + h * 0.5f < s_fullH * 0.5f) ? 0 : 1;
}
void IssueProjection() {
    if (s_rawProjType < 0) return;
    float m[16];
    std::memcpy(m, s_rawProj, sizeof(m));
    const int view = ArmPlayLinkViewHalf();
    const bool band = view >= 0 && s_vpClass == -1 && s_rawProjType == GX_ORTHOGRAPHIC && std::fabs(m[3]) < 0.001f && s_fullH > 0.0f;
    // (13:50, user: "zoomed out from the default": halving the height showed more above and below than the camera means to. Now the
    // half's own height fills the screen and the sides are trimmed (x doubled): the camera's own framing, like a 1-player race)
    if (s_vpClass == 1) { m[0] *= 2.0f; if (s_rawProjType == GX_PERSPECTIVE) m[2] *= 2.0f; else m[3] *= 2.0f; }
    else if (band) m[7] += view == 0 ? -0.5f : 0.5f;          // (a quarter of the screen: the top half down, the bottom half up)
    GXSetProjection(m, (GXProjectionType)s_rawProjType);
    if (band != s_hudBand) { s_hudBand = band; IssueScissor(); }
}
void IssueScissor() {
    const int view = ArmPlayLinkViewHalf();
    if (view < 0) { if (s_hudBand) { s_hudBand = false; GXSetScissor(g_scissorLeft, g_scissorTop, g_scissorWidth, g_scissorHeight); } return; }
    if (s_vpClass == 2) { GXSetScissor(0, 0, 1, 1); return; }
    if (s_hudBand) { GXSetScissor(g_scissorLeft, g_scissorTop, g_scissorWidth, g_scissorHeight); return; }          // (13:18: the band cut nothing useful; the HUD pieces are now placed one by one, dynamic_aspect.cpp ArmPlayLoadPaneMtx)
    const int half = HalfOf((float)g_scissorTop, (float)g_scissorHeight);
    if (half == view) {
        const float top = half == 0 ? 0.0f : s_fullH * 0.5f;
        GXSetScissor((uint32_t)g_scissorLeft, (uint32_t)std::max(0.0f, ((float)g_scissorTop - top) * 2.0f), (uint32_t)g_scissorWidth, (uint32_t)(g_scissorHeight * 2));
    } else if (half >= 0) {
        GXSetScissor(0, 0, 1, 1);
    }
}
// the viewport the game asked for, drawn this phone's way: true when it changed it
bool OwnViewViewport(float l, float t, float w, float h, float nz, float fz) {
    if (t < 1.0f && h > s_fullH) s_fullH = h;
    const int view = ArmPlayLinkViewHalf();
    const int was = s_vpClass;
    const int half = view < 0 ? -1 : HalfOf(t, h);
    s_vpClass = half < 0 ? -1 : (half == view ? 1 : 2);
    if (s_vpClass != was) { IssueProjection(); IssueScissor(); }
    if (s_vpClass == 1) {
        const float top = half == 0 ? 0.0f : s_fullH * 0.5f;
        GXSetViewport(l, (t - top) * 2.0f, w, h * 2.0f, nz, fz);
        return true;
    }
    return false;
}
}
extern "C" int ArmPlayHudBandOn() { return s_hudBand && ArmPlayLinkViewHalf() >= 0 ? 1 : 0; }

// ============================================================================
// Viewport
// ============================================================================

// Viewport and scissor go to aurora in guest EFB coordinates, mapped to the active render target
// exactly once inside gx::map_logical_viewport/map_logical_scissor. A prior VI origin/scale
// transform double-transformed menu viewports and broke 640x480 overscan, so it was removed.
extern "C" void GX__SetViewportJitter_80173378(float l, float t, float w, float h, float nz, float fz, uint32_t f) {
    g_viewportState[0]=l; g_viewportState[1]=t; g_viewportState[2]=w; g_viewportState[3]=h; g_viewportState[4]=nz; g_viewportState[5]=fz;
    if (OwnViewViewport(l, t, w, h, nz, fz)) return;
    GXSetViewportJitter(l, t, w, h, nz, fz, f);
}
PPC_NATIVE_OVERRIDE_VOID(80173378, GX__SetViewportJitter_80173378, (float l, float t, float w, float h, float nz, float fz, uint32_t f), (l, t, w, h, nz, fz, f));

extern "C" void GX__SetViewport_801733b4(float l, float t, float w, float h, float nz, float fz) {
    g_viewportState[0]=l; g_viewportState[1]=t; g_viewportState[2]=w; g_viewportState[3]=h; g_viewportState[4]=nz; g_viewportState[5]=fz;
    if (OwnViewViewport(l, t, w, h, nz, fz)) return;
    GXSetViewport(l, t, w, h, nz, fz);
}
PPC_NATIVE_OVERRIDE_VOID(801733b4, GX__SetViewport_801733b4, (float l, float t, float w, float h, float nz, float fz), (l, t, w, h, nz, fz));

extern "C" void GX__GetViewportv_801733e0(uint32_t oa) {
    // EGG::StateGX::GXSetViewport (0x802418D0) reads the current viewport unconditionally, and
    // every offscreen bake reaches it via its clear pass (0x8023DE7C) before building its own
    // projection, so arming the frustum-scale bypass here always beats the bake, including
    // RaceScene::createSubsystems's frame-boundary-less ones. Gated to one walk per GX frame to
    // skip the cross-TU call on repeats, while the first viewport read of each frame stays unthrottled.
    static int lastBypassFrame = -1;
    if (lastBypassFrame != g_gxFrameCount) {
        lastBypassFrame = g_gxFrameCount;
        AssertMkwOffscreenScreenBypass();
    }
    if (!oa) return; for(int i=0; i<6; ++i) WriteGuestFloat(oa + i*4, g_viewportState[i]);
}
PPC_NATIVE_OVERRIDE_VOID(801733e0, GX__GetViewportv_801733e0, (uint32_t oa), (oa));

extern "C" void GX__SetZScaleOffset_80173400(float s, float o) {
    GXSetZScaleOffset(s, o);
    try {
        const uint32_t gd = Memory::Read32(kGXDataPtrAddr);
        if (gd) {
            constexpr float kZ24Scale = 16777215.0f;
            Memory::WriteFloat32(gd + 0x55Cu, kZ24Scale * o);
            Memory::WriteFloat32(gd + 0x560u, 1.0f + kZ24Scale * s);
            Memory::Write32(gd + 0x5FCu, Memory::Read32(gd + 0x5FCu) | 0x10000000u);
        }
    } catch (...) {}
}
PPC_NATIVE_OVERRIDE_VOID(80173400, GX__SetZScaleOffset_80173400, (float s, float o), (s, o));

extern "C" void GX__SetScissorBoxOffset_801734e0(int32_t xo, int32_t yo) {
    GXSetScissorBoxOffset(xo, yo);
    try {
        const uint32_t gd = Memory::Read32(kGXDataPtrAddr);
        if (gd) Memory::Write16(gd + 2, 0);
    } catch (...) {}
}
PPC_NATIVE_OVERRIDE_VOID(801734e0, GX__SetScissorBoxOffset_801734e0, (int32_t xo, int32_t yo), (xo, yo));

// ============================================================================
// Scissor
// ============================================================================

// ArmPlay: the end of a Grand Prix on a screen wider than 16:9 (dynamic_aspect.cpp's g_armplayAwardClip): its 2D drawing is cut at
// the 16:9 frame's right edge, where the standings wait before they slide in. Only while an orthographic projection is set (2D), on
// top of the game's own scissor; ArmPlayAwardScissorLift draws one picture (a backdrop or fade) uncut
extern bool g_armplayAwardClip;
float ArmPlayFrameRightFraction();
extern "C" int g_armplayProjOrtho;
extern "C" float g_armplayProjOffsetX;
static bool s_awardCut = false;
static void ArmPlayAwardScissorApply() {
    // (only the menus' own 2D, whose projection is centred on the screen; the game's full-screen effects drawn in 2D (blur, glow,
    // fades made of several pieces) use a projection from the corner, and cut they left a black box and a bright band on screen)
    const bool layout2d = g_armplayProjOrtho != 0 && std::fabs(g_armplayProjOffsetX) < 0.001f;
    // (no longer cut: the pieces now wait past the screen's own edge, Pane_LoadMtx_HLE in dynamic_aspect.cpp; kept to put back)
    const float f = (false && g_armplayAwardClip && layout2d) ? ArmPlayFrameRightFraction() : 1.0f;
    if (f < 0.999f && g_scissorWidth > 0) {
        const int32_t right = static_cast<int32_t>(static_cast<float>(g_scissorLeft + g_scissorWidth) * f);
        GXSetScissor(g_scissorLeft, g_scissorTop, static_cast<uint32_t>(std::max<int32_t>(1, right - g_scissorLeft)), g_scissorHeight);
        s_awardCut = true;
    } else if (s_awardCut) {
        GXSetScissor(g_scissorLeft, g_scissorTop, g_scissorWidth, g_scissorHeight);
        s_awardCut = false;
    }
}
extern "C" void ArmPlayAwardScissorLift(bool lift) {
    if (lift) {
        if (s_awardCut) { GXSetScissor(g_scissorLeft, g_scissorTop, g_scissorWidth, g_scissorHeight); s_awardCut = false; }
    } else {
        ArmPlayAwardScissorApply();
    }
}

extern "C" void GX__SetScissor_80173430(uint32_t l, uint32_t t, uint32_t w, uint32_t h) {
    g_scissorLeft=(int32_t)l; g_scissorTop=(int32_t)t; g_scissorWidth=(int32_t)w; g_scissorHeight=(int32_t)h;
    try { uint32_t gd=Memory::Read32(kGXDataPtrAddr); if(gd){
        uint32_t r148=Memory::Read32(gd+0x148), r14c=Memory::Read32(gd+0x14c);
        uint32_t sx=g_scissorLeft+0x156, sy=g_scissorTop+0x156, ex=sx+g_scissorWidth-1, ey=sy+g_scissorHeight-1;
        Memory::Write32(gd+0x148, ((sx<<12)&0x7ff000u)|(sy&0x7ffu)|(r148&0xff800800u));
        Memory::Write32(gd+0x14c, ((ex<<12)&0x7ff000u)|(ey&0x7ffu)|(r14c&0xff800800u));
        Memory::Write16(gd+2, 0);
    } } catch(...) {}
    // No viewport replay here: aurora recomputes viewport and scissor together
    // on every scissor change (set_logical_scissor -> apply_logical_render_state),
    // so re-issuing the current viewport would be duplicate work.
    GXSetScissor(l, t, w, h);
    IssueScissor();          // (Link race, own view: this phone's half over the whole screen, the other half not drawn)
    ArmPlayAwardScissorApply();
}
PPC_NATIVE_OVERRIDE_VOID(80173430, GX__SetScissor_80173430, (uint32_t l, uint32_t t, uint32_t w, uint32_t h), (l, t, w, h));

// ============================================================================
// Projection
// ============================================================================

// ArmPlay: the last projection, for the menu edge widening in dynamic_aspect.cpp.
extern "C" {
float g_armplayProjScaleX = 0.0f;
float g_armplayProjOffsetX = 0.0f;
int g_armplayProjOrtho = 0;
float g_armplayProjScaleY = 0.0f;
}
static void ArmPlayNoteProjection(const float* m, GXProjectionType pt) {
    g_armplayProjOrtho = pt == GX_ORTHOGRAPHIC ? 1 : 0;
    g_armplayProjScaleX = m[0];
    g_armplayProjOffsetX = m[3];
    g_armplayProjScaleY = m[5];
    if (g_armplayAwardClip || s_awardCut) ArmPlayAwardScissorApply();
}

extern "C" void GX__SetProjection_8017301c(uint32_t ma, uint32_t pt) {
    const uint32_t* raw=(const uint32_t*)GuestToHostPtr(ma, 64); float m[16];
    SwapBeF32ArrayToHost(raw, m, 16);
    std::memcpy(s_rawProj, m, sizeof(m)); s_rawProjType = (int)pt;
    if (s_vpClass == 1 || ArmPlayLinkViewHalf() >= 0 || s_hudBand) IssueProjection(); else
    GXSetProjection(m, (GXProjectionType)pt);
    UpdateProjectionVectorFromMatrix(m, (GXProjectionType)pt);
    ArmPlayNoteProjection(m, (GXProjectionType)pt);
}
PPC_NATIVE_OVERRIDE_VOID(8017301c, GX__SetProjection_8017301c, (uint32_t ma, uint32_t pt), (ma, pt));

extern "C" void GX__SetProjectionv_80173080(uint32_t pa) {
    const uint32_t* raw=(const uint32_t*)GuestToHostPtr(pa, 28); float v[7];
    SwapBeF32ArrayToHost(raw, v, 7);
    GXProjectionType pt=(v[0]!=0.f)?GX_ORTHOGRAPHIC:GX_PERSPECTIVE;
    float m[16]={0.f}; m[0]=v[1]; m[5]=v[3]; m[10]=v[5]; m[11]=v[6];
    if(pt==GX_PERSPECTIVE){ m[2]=v[2]; m[6]=v[4]; m[14]=-1.f; } else { m[3]=v[2]; m[7]=v[4]; m[15]=1.f; }
    std::memcpy(s_rawProj, m, sizeof(m)); s_rawProjType = (int)pt;
    if (s_vpClass == 1 || ArmPlayLinkViewHalf() >= 0 || s_hudBand) IssueProjection(); else
    GXSetProjection(m, pt);
    UpdateProjectionVectorFromProjV(v);
    ArmPlayNoteProjection(m, pt);
}
PPC_NATIVE_OVERRIDE_VOID(80173080, GX__SetProjectionv_80173080, (uint32_t pa), (pa));

extern "C" void GX__GetProjectionv_801730cc(uint32_t pa) {
    uint8_t* out = static_cast<uint8_t*>(GuestToHostPtr(pa, 28));
    for (int i = 0; i < 7; ++i) {
        BigEndian::WriteFloat32(out + i * sizeof(float), g_projectionVector[i]);
    }
}
PPC_NATIVE_OVERRIDE_VOID(801730cc, GX__GetProjectionv_801730cc, (uint32_t pa), (pa));

// ============================================================================
// Matrix Loading
// ============================================================================

extern "C" void GX__LoadPosMtxImm_8017310c(uint32_t ma, uint32_t id) {
    const uint32_t* raw=(const uint32_t*)GuestToHostPtr(ma); float m[12];
    SwapBeF32ArrayToHost(raw, m, 12);
    GXLoadPosMtxImm((float(*)[4])m, id);
}
PPC_NATIVE_OVERRIDE_VOID(8017310c, GX__LoadPosMtxImm_8017310c, (uint32_t ma, uint32_t id), (ma, id));

extern "C" void GX__LoadPosMtxIndx_8017315c(uint32_t mi, uint32_t id) {
    const auto& arr=g_hleGxState.vtxArray[GX_POS_MTX_ARRAY];
    if(arr.base==0||arr.stride==0) return;
    const uint32_t* raw=(const uint32_t*)GuestToHostPtr(arr.base+mi*arr.stride, 48);
    if(raw){ float m[12]; SwapBeF32ArrayToHost(raw,m,12); GXLoadPosMtxImm((float(*)[4])m,id); }
}
PPC_NATIVE_OVERRIDE_VOID(8017315c, GX__LoadPosMtxIndx_8017315c, (uint32_t mi, uint32_t id), (mi, id));

extern "C" void GX__LoadNrmMtxImm_80173188(uint32_t ma, uint32_t id) {
    const uint32_t* raw=(const uint32_t*)GuestToHostPtr(ma, 48); float m[12];
    SwapBeF32ArrayToHost(raw, m, 12); GXLoadNrmMtxImm((float(*)[4])m, id);
}
PPC_NATIVE_OVERRIDE_VOID(80173188, GX__LoadNrmMtxImm_80173188, (uint32_t ma, uint32_t id), (ma, id));

extern "C" void GX__LoadNrmMtxIndx3x3_801731e0(uint32_t mi, uint32_t id) {
    const auto& arr=g_hleGxState.vtxArray[GX_NRM_MTX_ARRAY];
    if(arr.base==0||arr.stride==0) return;
    const uint32_t* raw=(const uint32_t*)GuestToHostPtr(arr.base+mi*arr.stride, 36);
    if(raw){
        float src[9]{};
        float m[12]{};
        SwapBeF32ArrayToHost(raw, src, 9);
        for (uint32_t row = 0; row < 3; ++row) {
            for (uint32_t col = 0; col < 3; ++col) {
                m[row * 4 + col] = src[row * 3 + col];
            }
        }
        GXLoadNrmMtxImm((float(*)[4])m, id);
    }
}
PPC_NATIVE_OVERRIDE_VOID(801731e0, GX__LoadNrmMtxIndx3x3_801731e0, (uint32_t mi, uint32_t id), (mi, id));

extern "C" void GX__LoadTexMtxImm_80173234(uint32_t ma, uint32_t id, uint32_t t) {
    size_t c=(t==(uint32_t)GX_MTX3x4)?12:8;
    const uint32_t* raw=(const uint32_t*)GuestToHostPtr(ma,c*4); float l[12]={};
    SwapBeF32ArrayToHost(raw,l,c); GXLoadTexMtxImm(l, id, (GXTexMtxType)t);
}
PPC_NATIVE_OVERRIDE_VOID(80173234, GX__LoadTexMtxImm_80173234, (uint32_t ma, uint32_t id, uint32_t t), (ma, id, t));

extern "C" void GX__SetCurrentMtx_80173214(uint32_t id) { GXSetCurrentMtx(id); }
PPC_NATIVE_OVERRIDE_VOID(80173214, GX__SetCurrentMtx_80173214, (uint32_t id), (id));
