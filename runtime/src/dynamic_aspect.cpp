#include "hle_stubs.h"
#include "guest_abi/guest_region.h"
#include "memory.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include "aurora_events.h"
#include "hle/gx/gx_dynamic_aspect.h"

#include <dolphin/vi.h>
#include <aurora/gfx.h>


// Advanced by GXCopyDisp (gx_copy.cpp), defined in gx_utils.cpp. Declared here
// rather than via gx_internal.h, which is private to the GX HLE sources.
extern "C" int g_gxFrameCount;

namespace {

bool g_widescreenConfigured = false;
uint32_t g_lastEggWidth43 = 0;
uint32_t g_lastEggWidth169 = 0;

// EGG::Screen's static canvas records (PAL). See gx_dynamic_aspect.h for the
// record layout and the anamorphic presentation model.
const uint32_t kEggScreenRecord43 = MKW_GADDR(802A3EE8);
const uint32_t kEggScreenRecord169 = MKW_GADDR(802A3EF4);
const uint32_t kEggActiveScreenPtr = MKW_GADDR(80386F14);

const uint32_t kEggScreenProjScaleX = MKW_GADDR(80386F20);
const uint32_t kEggScreenProjScaleY = MKW_GADDR(80386F24);

const uint32_t kEggScreenAspectHandler = MKW_GADDR(8023E53C);

const uint32_t kMkwUpdateAllScreens = MKW_GADDR(805653D0);
const uint32_t kMkwGfxDrawList = MKW_GADDR(809C1830);
const uint32_t kSystemManagerInstance = MKW_GADDR(80386000);
// SystemManager::Init (PAL 0x8000AC50) stores SCGetAspectRatio's answer here (0 = 4:3, 1 = 16:9);
// menu and HUD layout code reads it from this field rather than asking SC again.
constexpr uint32_t kSystemManagerAspectRatioOffset = 0x58u;

// -1 = nothing pending, otherwise the requested widescreen flag.
std::atomic<int> g_pendingAspectMode{-1};

// The draw list is an nw4r::ut::List: +0x00 head, +0x04 tail, +0x08 u16 count,
// +0x0A u16 link offset, with next = *(node + linkOffset + 4) (List_GetNext,
// 0x800AF180).
constexpr uint32_t kMkwGfxDrawListLinkOffset = 0x0Au;

const uint32_t kMkwGfxOffscreenList = MKW_GADDR(809C183C);
constexpr uint32_t kMkwGfxOffscreenNodeScreenSlot = 0x10u;
constexpr uint32_t kEggScreenVTableOffset = 0x38u;
const uint32_t kEggScreenVTable = MKW_GADDR(802A3F0C);
const uint32_t kMkwScreenVTable = MKW_GADDR(808B4C20);
constexpr uint32_t kEggScreenFlagsOffset = 0x34u;
constexpr uint16_t kEggScreenFlagFramebufferCanvas = 0x0008u;
constexpr uint16_t kEggScreenFlagKeepFrustumScale = 0x0040u;
constexpr uint32_t kMkwGfxNodeScreenSlots[] = {0x10u, 0x28u, 0x2Cu};

bool IsEggScreen(uint32_t address) {
    if (address == 0 || (address & 3u) != 0 || !Memory::Contains(address, 0x40u)) {
        return false;
    }
    const uint32_t vtable = Memory::Read32(address + kEggScreenVTableOffset);
    return vtable == kMkwScreenVTable || vtable == kEggScreenVTable;
}

void KeepFrustumScale(uint32_t screen) {
    if (!IsEggScreen(screen)) {
        return;
    }
    const uint16_t flags = Memory::Read16(screen + kEggScreenFlagsOffset);
    if ((flags & kEggScreenFlagKeepFrustumScale) != 0) {
        return;
    }
    Memory::Write16(screen + kEggScreenFlagsOffset,
                    static_cast<uint16_t>(flags | kEggScreenFlagKeepFrustumScale));
}

void KeepFrustumScaleOnFramebufferCanvasScreen(uint32_t screen) {
    if (!IsEggScreen(screen) ||
        (Memory::Read16(screen + kEggScreenFlagsOffset) &
         kEggScreenFlagFramebufferCanvas) == 0) {
        return;
    }
    KeepFrustumScale(screen);
}

// Walk one gfx-node list. On the on-screen list only screens that have already
// declared themselves framebuffer-canvas (bit 3) may be bypassed. On the
// offscreen list every screen is offscreen by construction, so no predicate is
// needed - and none would work anyway, because bit 3 is only set inside the
// bake itself.
void SweepGfxNodeList(uint32_t list, bool offscreenList) {
    if (!Memory::Contains(list, 0x0Cu)) {
        return;
    }
    const uint32_t linkOffset = Memory::Read16(list + kMkwGfxDrawListLinkOffset);
    // The on-screen walk also reads the menu node's parked-screen slots at
    // +0x28/+0x2C, which sit past the link words on small nodes.
    const uint32_t nodeSpan =
        std::max(linkOffset + 8u, offscreenList ? 0u : kMkwGfxNodeScreenSlots[2] + 4u);
    uint32_t node = Memory::Read32(list);
    for (int guard = 0; node != 0 && guard < 64; ++guard) {
        if (!Memory::Contains(node, nodeSpan)) {
            break;
        }
        if (offscreenList) {
            KeepFrustumScale(Memory::Read32(node + kMkwGfxOffscreenNodeScreenSlot));
        } else {
            for (const uint32_t slot : kMkwGfxNodeScreenSlots) {
                KeepFrustumScaleOnFramebufferCanvasScreen(Memory::Read32(node + slot));
            }
        }
        node = Memory::Read32(node + linkOffset + 4u);
    }
}

// Vertical expansion rides EGG::Screen's global scale, which any screen without bit 6 imports
// at projection-build time. MKW's offscreen passes only set bit 3 (fixed-size framebuffer canvas,
// record 2), so without this bypass they'd inherit the expansion and render vertically squashed.
// Re-arms every scene transition since the offscreen renderer is a per-scene singleton.
void AssertOffscreenScreenBypass() {
    SweepGfxNodeList(kMkwGfxDrawList, /*offscreenList=*/false);
    SweepGfxNodeList(kMkwGfxOffscreenList, /*offscreenList=*/true);
}

void WriteEggScreenRecord(uint32_t recordAddr, uint32_t width) {
    Memory::Write16(recordAddr, static_cast<uint16_t>(width));
    Memory::Write16(recordAddr + 0x02u,
                    static_cast<uint16_t>(MkwDynamicAspect::kEggScreenHeight));
    Memory::WriteFloat32(recordAddr + 0x04u, MkwDynamicAspect::EggHorizontalScale(width));
    Memory::WriteFloat32(recordAddr + 0x08u, 1.0f);
}

void ApplyEggScreenRecords(uint32_t surfaceWidth, uint32_t surfaceHeight) {
    using namespace MkwDynamicAspect;
    const uint32_t width43 =
        g_widescreenConfigured ? EggRecordWidth(kEggRecordWidth43, surfaceWidth, surfaceHeight)
                               : kEggRecordWidth43;
    const uint32_t width169 =
        g_widescreenConfigured ? EggRecordWidth(kEggRecordWidth169, surfaceWidth, surfaceHeight)
                               : kEggRecordWidth169;
    WriteEggScreenRecord(kEggScreenRecord43, width43);
    WriteEggScreenRecord(kEggScreenRecord169, width169);
    Memory::WriteFloat32(kEggScreenProjScaleX, 1.0f);
    Memory::WriteFloat32(kEggScreenProjScaleY,
                         g_widescreenConfigured
                             ? VerticalExpansion(surfaceWidth, surfaceHeight)
                             : 1.0f);
    AssertOffscreenScreenBypass();
    if (width43 == g_lastEggWidth43 && width169 == g_lastEggWidth169) {
        return;
    }
    g_lastEggWidth43 = width43;
    g_lastEggWidth169 = width169;
    CpuContext callbackCpu = GetPersistentCpuContext();
    if (Memory::Read32(kSystemManagerInstance) != 0 && Memory::Read32(kMkwGfxDrawList) != 0) {
        InvokeIndirectCpu(kMkwUpdateAllScreens, &callbackCpu);
        return;
    }
    if (Memory::Read32(kEggActiveScreenPtr) != 0) {
        InvokeIndirectCpu(kEggScreenAspectHandler, &callbackCpu);
    }
}

} // namespace


void AssertMkwOffscreenScreenBypass() {
    static int lastSweptFrame = -1;
    if (lastSweptFrame == g_gxFrameCount) {
        return;
    }
    lastSweptFrame = g_gxFrameCount;
    AssertOffscreenScreenBypass();
}

void RequestMkwAspectMode(bool widescreen) {
    g_pendingAspectMode.store(widescreen ? 1 : 0, std::memory_order_release);
}

// The game only asks for its aspect ratio during boot, so a live switch replays each place that
// answer landed. Must run on the game thread at a frame boundary (BeginAuroraFrame), the same
// point ApplyEggScreenRecords already calls back into guest code from.
void ApplyPendingMkwAspectMode(uint32_t surfaceWidth, uint32_t surfaceHeight) {
    const int requested = g_pendingAspectMode.exchange(-1, std::memory_order_acq_rel);
    if (requested < 0 || (requested == 1) == g_widescreenConfigured) {
        return;
    }
    const bool widescreen = requested == 1;

    const uint32_t systemManager = Memory::Read32(kSystemManagerInstance);
    if (systemManager != 0) {
        Memory::Write32(systemManager + kSystemManagerAspectRatioOffset, widescreen ? 1u : 0u);
    }
    // EGG::Screen::SetTVModeDefault re-asks SCGetAspectRatio (now answering the new mode, see
    // RuntimeConfigFile::SetWidescreen) and moves the root screen onto the matching TV mode.
    if (Memory::Read32(kEggActiveScreenPtr) != 0) {
        CpuContext callbackCpu = GetPersistentCpuContext();
        InvokeIndirectCpu(kEggScreenAspectHandler, &callbackCpu);
    }
    // Rewrites the canvas records, viewport policy and VI lock, then refreshes every live screen.
    ConfigureMkwDynamicAspect(widescreen, surfaceWidth, surfaceHeight);
}

// "Skip draws while shaders compile" only during races. Menus draw some things once and keep the
// result (the vehicle icons are rendered into textures when the vehicle screen opens): a draw skipped
// there because its shader was still compiling left those icons black until the screen was opened
// again. In menus a new shader now costs a short hitch the first time instead. Runs every frame.
void ApplySkipUnreadyPipelinesForScene() {
    static int applied = -1;
    const bool wanted = RuntimeConfigFile::SkipUnreadyPipelines(true) &&
                        Memory::Read32(MKW_GADDR(809BD730)) != 0;
    if (applied != (wanted ? 1 : 0) || aurora_get_skip_unready_pipelines() != wanted) {
        applied = wanted ? 1 : 0;
        aurora_set_skip_unready_pipelines(wanted);
    }
}

void UpdateMkwDynamicAspectSurface(uint32_t surfaceWidth, uint32_t surfaceHeight) {
    ApplySkipUnreadyPipelinesForScene();
    if (!g_widescreenConfigured || surfaceWidth == 0 || surfaceHeight == 0) {
        return;
    }
    AuroraSetViewportPolicy(AURORA_VIEWPORT_STRETCH);
    ApplyEggScreenRecords(surfaceWidth, surfaceHeight);
}

void ConfigureMkwDynamicAspect(bool widescreen, uint32_t surfaceWidth, uint32_t surfaceHeight) {
    g_widescreenConfigured = widescreen;
    g_dynamicAspectRatioEnabled = widescreen;
    g_lastEggWidth43 = 0;
    g_lastEggWidth169 = 0;
    if (widescreen) {
        VIUnlockAspectRatio();
        ApplyEggScreenRecords(surfaceWidth, surfaceHeight);
        return;
    }

    AuroraSetViewportPolicy(AURORA_VIEWPORT_FIT);
    VILockAspectRatio(4, 3);
    ApplyEggScreenRecords(surfaceWidth, surfaceHeight);
}

namespace {

// A .brctr in memory: 'bctr', then at +0x10 the offset of its string table. The table starts with
// an empty string; the layout's name is the string right after it (checked against every .brctr
// on the USA disc: 833 of 841 name a layout in the same archive, the rest name a shared one). A
// variant record sits inside its file, so the nearest header before it is the one it came from
// (the files are a few hundred bytes).
bool VariantLayoutName(uint32_t variant, char (&buffer)[40]) {
    constexpr uint32_t kBctrMagic = 0x62637472u; // "bctr"
    constexpr uint32_t kMaxSearch = 0x2000u;
    buffer[0] = '\0';
    uint32_t header = 0;
    for (uint32_t back = 0; back <= kMaxSearch && back <= variant; back += 4) {
        uint32_t word = 0;
        if (!Memory::TryRead32((variant & ~3u) - back, word)) {
            return false;
        }
        if (word == kBctrMagic) {
            header = (variant & ~3u) - back;
            break;
        }
    }
    if (header == 0) {
        return false;
    }
    const uint32_t name = header + Memory::Read16(header + 0x10) + 1u;
    for (uint32_t i = 0; i + 1 < sizeof(buffer); ++i) {
        if (!Memory::Contains(name + i)) {
            buffer[0] = '\0';
            return false;
        }
        buffer[i] = static_cast<char>(Memory::Read8(name + i));
        buffer[i + 1] = '\0';
        if (buffer[i] == '\0') {
            break;
        }
    }
    return buffer[0] != '\0';
}

// Black screens drawn as one picture the size of the 16:9 canvas: the fall-out wipe, the pause,
// message and fade backdrops, and the loading backdrop.
bool IsFullScreenLayout(const char* layout) {
    constexpr const char* kFullScreenLayouts[] = {"wipe", "black_down", "black_down_race",
                                                  "gr_black_down", "black_fade",
                                                  "common_w074_loading_back"};
    for (const char* full : kFullScreenLayouts) {
        if (std::strcmp(layout, full) == 0) {
            return true;
        }
    }
    return false;
}

// Menus on screens wider than 16:9 are handled per picture by Picture_DrawSelf_HLE below (the
// same rule as ArmPlay's Dolphin widescreen); here only the full-screen black backdrops are widened.
enum class MenuWide { Keep, Stretch };

MenuWide MenuWideRule(const char* layout) {
    return IsFullScreenLayout(layout) ? MenuWide::Stretch : MenuWide::Keep;
}

} // namespace

// ControlLoader::LoadVariant (0x805C33A8), reimplemented so the race HUD can follow a portrait
// screen (Android vertical mode). A UI control's position comes from its .brctr variant: the 4:3
// record at +0x0C or the 16:9 one at +0x20 (x, y, z, scale x, scale y), picked by
// SystemManager's aspect flag. On a screen taller than 16:9 the 2D canvas keeps its height of 456
// units, centred, so the HUD would sit in a band across the middle of the picture. During a race,
// controls on the sides of the screen (timer, lap, position, item box, map) are moved out by the
// extra height so they end up in the corners, keeping their distance from the edge; centred ones
// (countdown, banners, pause menu) stay where they are. Full-screen black layouts (fall-out wipe,
// backdrops) are stretched to the whole height in every scene.
extern bool g_armplayAwardClip;  // (below: the award screen's clipping)
extern "C" void ControlLoader_LoadVariant_HLE_805c33a8(CpuContext* ctx)
{
    const uint32_t loader = ctx->gpr[3];
    const uint32_t variant = ctx->gpr[4];
    const uint32_t control = Memory::Read32(loader);

    const uint32_t systemManager = Memory::Read32(kSystemManagerInstance);
    const bool widescreen =
        systemManager != 0 && Memory::Read32(systemManager + kSystemManagerAspectRatioOffset) == 1;
    const uint32_t source = variant + (widescreen ? 0x20u : 0x0Cu);
    float position[5];
    for (uint32_t i = 0; i < 5; ++i) {
        position[i] = Memory::ReadFloat32(source + i * 4);
    }

    const uint32_t kRaceManagerInstance = MKW_GADDR(809BD730);
    constexpr float kSideX = 100.0f;
    constexpr float kOffCentreY = 40.0f;
    const float expansion = Memory::ReadFloat32(kEggScreenProjScaleY);
    char layout[40];
    const bool named = VariantLayoutName(variant, layout);
    const bool inRace = Memory::Read32(kRaceManagerInstance) != 0;

    // ArmPlay widescreen: on a screen wider than 16:9 the canvas is wider than 832 units, centred.
    // Worked out from the surface rather than the live canvas record, which the next frame may
    // still be about to update when a scene loads.
    float wide = 1.0f;
    if (g_widescreenConfigured) {
        uint32_t surfaceWidth = 0;
        uint32_t surfaceHeight = 0;
        AuroraGetSurfaceSize(&surfaceWidth, &surfaceHeight);
        wide = static_cast<float>(MkwDynamicAspect::EggRecordWidth(
                   MkwDynamicAspect::kEggRecordWidth169, surfaceWidth, surfaceHeight)) /
               static_cast<float>(MkwDynamicAspect::kEggRecordWidth169);
    }
    // RaceConfig's race scenario holds the number of screens (HUDs) at +0x29.
    const uint32_t raceConfig = Memory::Read32(MKW_GADDR(809BD728));
    // The byte has read back as 138 in a 1-player race on the USA disc, so only a plausible count
    // (1-4) is trusted; anything else is taken as one screen.
    const uint32_t screensRead = raceConfig != 0 ? Memory::Read8(raceConfig + 0x29u) : 1u;
    const uint32_t screens = screensRead >= 1u && screensRead <= 4u ? screensRead : 1u;
    const MenuWide menuRule = named ? MenuWideRule(layout) : MenuWide::Keep;
    const bool award = named && std::strncmp(layout, "congratulations", 15) == 0;
    if (award) {
        g_armplayAwardClip = true;
    } else if (!inRace || (named && (std::strcmp(layout, "item_window") == 0 || std::strcmp(layout, "game_image_lap") == 0))) {
        g_armplayAwardClip = false;
    }

#if defined(__ANDROID__)
    // ArmPlay (TEMP-AWARD): each layout's controls as they're placed on a screen wider than 16:9, into WiiCompiled/armplay_variants.txt
    // (each layout and x once, 400 lines), to find the cup award screen's standings that slide in from past the 16:9 frame (2026-12-14)
    if (wide > 1.02f) {
        static int lines = 0;
        static std::vector<std::string> seen;
        const std::string tag = std::string(named ? layout : "?") + ":" + std::to_string(static_cast<int>(position[0]));
        if (lines < 400 && std::find(seen.begin(), seen.end(), tag) == seen.end()) {
            seen.push_back(tag);
            ++lines;
            static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_variants.txt").string();
            if (FILE* f = std::fopen(path.c_str(), lines == 1 ? "w" : "a")) {
                std::fprintf(f, "%-28s race %d screens %u x %.1f y %.1f\n", named ? layout : "?", inRace ? 1 : 0, screens, position[0], position[1]);
                std::fclose(f);
            }
        }
    }
#endif
    if (wide > 1.02f && menuRule == MenuWide::Stretch) {
        // Black backdrops (fades, pause and message backgrounds): stretched to the full width.
        position[0] *= wide;
        position[3] *= wide;
    } else if (wide > 1.02f && inRace && !award && screens <= 2 && std::fabs(position[0]) >= 150.0f) {
        // Race HUD on the sides (position, lap, item box, timer, map: |x| >= 150 in 16:9 units,
        // as tested in Dolphin) moves out by the extra width, keeping its distance from the
        // screen edge; centred controls (countdown, banners, pause menu, name tags) stay.
        const float extra =
            0.5f * static_cast<float>(MkwDynamicAspect::kEggRecordWidth169) * (wide - 1.0f);
        position[0] += position[0] > 0.0f ? extra : -extra;
    } else if (expansion > 1.05f && named && IsFullScreenLayout(layout)) {
        // Split-screen variants sit off centre; their offset stretches with them.
        position[1] *= expansion;
        position[4] *= expansion;
    } else if (expansion > 1.05f && inRace &&
        std::fabs(position[0]) >= kSideX && std::fabs(position[1]) >= kOffCentreY) {
        const float extra = 0.5f * static_cast<float>(MkwDynamicAspect::kEggScreenHeight) * (expansion - 1.0f);
        position[1] += position[1] > 0.0f ? extra : -extra;
    }

    for (uint32_t i = 0; i < 5; ++i) {
        Memory::WriteFloat32(control + 4 + i * 4, position[i]);
    }
    Memory::Write8(control + 24, static_cast<uint8_t>(Memory::Read16(variant + 2)));
    Memory::Write8(control + 136, Memory::Read16(variant + 4) != 0 ? 1 : 0);
    Memory::WriteFloat32(control + 140, Memory::ReadFloat32(variant + 8));

    ctx->gpr[3] = control;
    InvokeIndirectCpu(MKW_GADDR(8063D3CC), ctx);
}
PPC_NATIVE_OVERRIDE_VOID(805C33A8, ControlLoader_LoadVariant_HLE_805c33a8, (CpuContext* ctx), (ctx));

// ---------------------------------------------------------------------------------------------
// Menu backgrounds out to the screen edges, ported from ArmPlay's Dolphin widescreen (bgHook in
// MkwWidescreen.kt, tested there on the title screen, license pages, main menu, single player,
// engine, character and cup screens and in races).
//
// nw4r::lyt::Picture::DrawSelf (PAL 0x8007B220), reimplemented call for call (USA 0x8007B180:
// LoadMtx, IsModulateVertexColor, the material's SetupGX, SetVertexFormat, GetVtxPos, DrawQuad),
// with one addition around the DrawQuad call. On a canvas wider than 16:9 a Picture pane that
// reaches the edge of the game's 16:9 frame (bars, stripes, plain fills, the title screen's card)
// is drawn wider, out to the real screen edge, and its texture coordinates are pushed out by the
// same amount, so its pattern carries on (repeated or edge-extended) instead of being stretched.
// Only a pane that stands still is widened (its position is kept in the pane's spare byte 0xD7),
// so buttons sliding in and out are left alone. The game's stripe pane, named "line", reaches both
// edges and is drawn wider with its texture spread over it, so its stripes and fade line up.
// The pane's size and texture coordinates are put back right after the draw.
// ---------------------------------------------------------------------------------------------

// ArmPlay: the end of a Grand Prix (the trophy and "better luck next time" screens: layouts "congratulations_*") is on screen. Its
// standings slide in from just past the 16:9 frame, which a screen wider than 16:9 shows: there small pictures are clipped to the
// frame (as a 16:9 TV shows them), see WidenPictureToScreenEdges. Set and cleared by ControlLoader_LoadVariant_HLE
bool g_armplayAwardClip = false;

extern "C" float g_armplayProjScaleX;  // last GXSetProjection(v): m[0] and m[3], orthographic flag
extern "C" float g_armplayProjOffsetX; // (gx_transform.cpp)
extern "C" int g_armplayProjOrtho;

namespace {

struct EdgeWiden {
    // ArmPlay: a bar that runs on past the 16:9 frame (the text bars at the bottom, "obi"): its picture past the frame was never seen on
    // a 16:9 TV and can lack what it shows inside (a thin black line under the text bar stopped at the frame). Then the picture is drawn
    // up to the frame as it is, and from there out to the screen's edge the column of the picture just inside the frame is carried on
    // (up to 3 quads: [left part] main [right part]). Only for a picture that doesn't repeat (clamped), so patterns still carry on.
    struct Quad { float x, width; float u[2][4]; };
    bool skip = false;          // (wholly past the frame on the award screen: not drawn)
    int quadCount = 0;
    Quad quads[3] = {};
    float savedX = 0.0f;
    bool active = false;
    float savedWidth = 0.0f;
    uint32_t texCoords = 0;
    uint32_t texSets = 0;
    float savedU[2][4] = {};
};

// basePt: guest address of the quad's top-left point (x is widened in place, it is a stack copy).
EdgeWiden WidenPictureToScreenEdges(uint32_t pic, uint32_t drawInfo, uint32_t basePt,
                                    uint32_t texCoordNum, uint32_t texCoords) {
    EdgeWiden widen;
    if (!g_widescreenConfigured || g_armplayProjOrtho == 0) {
        return widen;
    }
    constexpr float kTiny = 1e-4f;
    float scaleX = Memory::ReadFloat32(pic + 0x84);           // global matrix m00
    if (!(scaleX >= kTiny) || std::fabs(Memory::ReadFloat32(pic + 0x88)) > kTiny) {
        return widen;                                          // mirrored or rotated: leave it
    }
    float transX = Memory::ReadFloat32(pic + 0x90);           // global matrix m03
    if (drawInfo != 0 && (Memory::Read8(drawInfo + 0x50) & 0x80) != 0) {
        const float view = Memory::ReadFloat32(drawInfo + 0x04);
        scaleX *= view;
        transX = transX * view + Memory::ReadFloat32(drawInfo + 0x10);
    }
    const float baseX = Memory::ReadFloat32(basePt);
    const float width = Memory::ReadFloat32(pic + 0x4C);
    if (!(width >= kTiny)) {
        return widen;
    }
    // A centred orthographic projection: the drawn canvas is 2 / p0 wide.
    const float p0 = g_armplayProjScaleX;
    if (!(p0 >= kTiny) || std::fabs(g_armplayProjOffsetX) > 0.01f) {
        return widen;
    }
    const float screenHalf = 1.0f / p0;
    const float canvas = static_cast<float>(Memory::Read16(kEggScreenRecord169));
    if (!(canvas > MkwDynamicAspect::kEggRecordWidth169 + 8.0f)) {
        return widen;                                          // not wider than 16:9
    }
    // The screen's own 2D projection: as wide as one of the canvas records (the menus draw with the
    // framebuffer-width one, 608 x the widening, and scale the layout into it by the view matrix).
    const float canvas43 = static_cast<float>(Memory::Read16(kEggScreenRecord43));
    if (std::fabs(2.0f * screenHalf - canvas) > canvas * 0.02f &&
        std::fabs(2.0f * screenHalf - canvas43) > canvas43 * 0.02f) {
        return widen;
    }
    const float frameHalf = screenHalf * (MkwDynamicAspect::kEggRecordWidth169 / canvas);
    const float reach = screenHalf + 2.0f;
    // ArmPlay: a pane counts as reaching the 16:9 edge within 3 units (was 1): thin lines under the menus' text bars stop a hair short
    const float edge = frameHalf - 3.0f;

    const float left = scaleX * baseX + transX;
    const float right = scaleX * (baseX + width) + transX;
    if (g_armplayAwardClip && right - left < frameHalf) {
        // the award screen: a small picture past the 16:9 frame isn't drawn, one across it is cut at the frame (its texture with it)
        if (right <= -frameHalf || left >= frameHalf) {
            widen.skip = true;
            return widen;
        }
        if (left < -frameHalf || right > frameHalf) {
            const float L = baseX;
            const float x0 = left < -frameHalf ? (-frameHalf - transX) / scaleX : L;
            const float x1 = right > frameHalf ? (frameHalf - transX) / scaleX : L + width;
            const uint32_t sets = texCoords != 0 ? std::min<uint32_t>(texCoordNum, 2u) : 0u;
            widen.active = true;
            widen.savedWidth = width;
            widen.savedX = baseX;
            widen.texCoords = texCoords;
            widen.texSets = sets;
            EdgeWiden::Quad& q = widen.quads[widen.quadCount++];
            q.x = x0;
            q.width = x1 - x0;
            for (uint32_t set = 0; set < sets; ++set) {
                for (uint32_t k = 0; k < 4; ++k) widen.savedU[set][k] = Memory::ReadFloat32(texCoords + set * 0x20u + (k / 2) * 0x10u + (k % 2) * 8u);
                for (uint32_t row = 0; row < 2; ++row) {
                    const float u0 = widen.savedU[set][row * 2];
                    const float u1 = widen.savedU[set][row * 2 + 1];
                    q.u[set][row * 2] = u0 + (x0 - L) / width * (u1 - u0);
                    q.u[set][row * 2 + 1] = u0 + (x1 - L) / width * (u1 - u0);
                }
            }
            return widen;
        }
        return widen;
    }
#if defined(__ANDROID__)
    // ArmPlay (TEMP-WIDEN): panes near a 16:9 edge that aren't widened, into WiiCompiled/armplay_widen.txt (each name once), to find the
    // ones that stop short (a thin black line under the "karts only" text bar, 2026-12-14)
    const auto widenNote = [&](const char* why) {
        static int lines = 0;
        if (lines >= 300) return;
        char name[17] = {};
        for (int i = 0; i < 16; ++i) name[i] = static_cast<char>(Memory::Read8(pic + 0xBC + i));
        static std::vector<std::string> seen;
        const std::string tag = std::string(name) + ":" + why;
        if (std::find(seen.begin(), seen.end(), tag) != seen.end()) return;
        seen.push_back(tag);
        ++lines;
        static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_widen.txt").string();
        if (FILE* f = std::fopen(path.c_str(), lines == 1 ? "w" : "a")) {
            std::fprintf(f, "%-16s %-10s left %.1f right %.1f frame %.1f scale %.3f h %.1f\n", name, why, left, right, frameHalf, scaleX,
                         Memory::ReadFloat32(pic + 0x50));
            std::fclose(f);
        }
    };
    if ((right < edge && right > edge - 14.0f) || (left > -edge && left < -edge + 14.0f)) widenNote("short");
#endif
    float extraLeft = 0.0f;
    float extraRight = 0.0f;
    if (left <= -edge && left + reach >= 0.0f) {
        extraLeft = (left + reach) / scaleX;
    }
    if (right >= edge && reach - right >= 0.0f) {
        extraRight = (reach - right) / scaleX;
    }
    if (!(extraLeft + extraRight > 0.0f)) {
        return widen;
    }
    // During a race the HUD on the sides is moved out to the screen edges (ControlLoader_LoadVariant
    // above), so its small pictures (the item box's frame and shine) now reach past the 16:9 frame
    // and would be smeared out to the edge. Only wide pictures (bars, backdrops) are widened then.
    if (Memory::Read32(MKW_GADDR(809BD730)) != 0 && right - left < frameHalf) {
        return widen;
    }
    // Only a pane that stood at the same place last frame.
    const uint8_t key = static_cast<uint8_t>(static_cast<int32_t>(left + right + left) & 0xFF);
    const uint8_t previous = Memory::Read8(pic + 0xD7);
    Memory::Write8(pic + 0xD7, key);
    if (key != previous) {
#if defined(__ANDROID__)
        widenNote("moving");
#endif
        return widen;
    }

    widen.active = true;
    widen.savedWidth = width;
    widen.savedX = baseX;
    {
        // a clamped picture running on past the frame on a side being widened: the column just inside the frame carries on there
        const uint32_t material = Memory::Read32(pic + 0x28);
        const uint32_t texInfo = material != 0 ? Memory::Read32(material + 0x40) : 0;
        const bool clamped = texInfo != 0 && ((Memory::Read32(texInfo + 0x18) >> 25) & 3u) == 0;
        const bool colLeft = clamped && extraLeft > 0.0f && left < -frameHalf - 1.0f;
        const bool colRight = clamped && extraRight > 0.0f && right > frameHalf + 1.0f;
        const uint32_t sets = texCoords != 0 ? std::min<uint32_t>(texCoordNum, 2u) : 0u;
        if ((colLeft || colRight) && sets > 0) {
            const float L = baseX;
            const float R = baseX + width;
            const float mainL = colLeft ? (-frameHalf - transX) / scaleX : L - extraLeft;
            const float mainR = colRight ? (frameHalf - transX) / scaleX : R + extraRight;
            const float inward = 8.0f / scaleX;          // (a few units inside the frame: what was really drawn there, past the seam)
            float savedU[2][4] = {};
            for (uint32_t set = 0; set < sets; ++set) {
                for (uint32_t k = 0; k < 4; ++k) savedU[set][k] = Memory::ReadFloat32(texCoords + set * 0x20u + (k / 2) * 0x10u + (k % 2) * 8u);
            }
            const auto uAt = [&](uint32_t set, uint32_t row, float x) {
                const float u0 = savedU[set][row * 2];
                const float u1 = savedU[set][row * 2 + 1];
                return u0 + (x - L) / width * (u1 - u0);
            };
            const auto add = [&](float x0, float x1, float ua, float ub, bool column) {
                EdgeWiden::Quad& q = widen.quads[widen.quadCount++];
                q.x = x0;
                q.width = x1 - x0;
                for (uint32_t set = 0; set < sets; ++set) {
                    for (uint32_t row = 0; row < 2; ++row) {
                        q.u[set][row * 2] = column ? uAt(set, row, ua) : uAt(set, row, x0);
                        q.u[set][row * 2 + 1] = column ? uAt(set, row, ub) : uAt(set, row, x1);
                    }
                }
            };
            // the outer parts start a few units inside the frame, over the middle: the picture's own last texels at the frame are
            // blended (filtered) with what lies past it, and drawn up to there they showed as a thin light line where the parts met
            // (1 unit of overlap was too little)
            const float overlap = 5.0f / scaleX;
            if (colLeft) add(L - extraLeft, mainL + overlap, mainL + inward, mainL + inward, true);
            add(mainL, mainR, 0.0f, 0.0f, false);
            if (colRight) add(mainR - overlap, R + extraRight, mainR - inward, mainR - inward, true);
            widen.texCoords = texCoords;
            widen.texSets = sets;
            for (uint32_t set = 0; set < sets; ++set) {
                for (uint32_t k = 0; k < 4; ++k) widen.savedU[set][k] = savedU[set][k];
            }
            return widen;
        }
    }
    Memory::WriteFloat32(basePt, baseX - extraLeft);
    Memory::WriteFloat32(pic + 0x4C, width + extraLeft + extraRight);

    // "line" (the stripes) reaching both edges: its texture is spread over the wider quad.
    float texLeft = extraLeft;
    float texRight = extraRight;
    if (extraLeft > 0.0f && extraRight > 0.0f) {
        const uint32_t material = Memory::Read32(pic + 0x28);
        const uint32_t texInfo = material != 0 ? Memory::Read32(material + 0x40) : 0;
        if (texInfo != 0 && ((Memory::Read32(texInfo + 0x18) >> 25) & 3u) != 0 &&
            Memory::Read32(pic + 0xBC) == 0x6C696E65u /* "line" */ && Memory::Read8(pic + 0xC0) == 0) {
            texLeft = 0.0f;
            texRight = 0.0f;
        }
    }
    widen.texCoords = texCoords;
    widen.texSets = texCoords != 0 ? std::min<uint32_t>(texCoordNum, 2u) : 0u;
    for (uint32_t set = 0; set < widen.texSets; ++set) {
        const uint32_t tc = texCoords + set * 0x20u;
        // Top edge (u at +0x00 / +0x08), then bottom edge (+0x10 / +0x18).
        for (uint32_t row = 0; row < 2; ++row) {
            const uint32_t a = tc + row * 0x10u;
            const float u0 = Memory::ReadFloat32(a);
            const float u1 = Memory::ReadFloat32(a + 8);
            widen.savedU[set][row * 2] = u0;
            widen.savedU[set][row * 2 + 1] = u1;
            const float perUnit = (u1 - u0) / width;
            Memory::WriteFloat32(a, u0 - texLeft * perUnit);
            Memory::WriteFloat32(a + 8, u1 + texRight * perUnit);
        }
    }
    return widen;
}

void PutPictureBack(uint32_t pic, const EdgeWiden& widen) {
    if (!widen.active) {
        return;
    }
    Memory::WriteFloat32(pic + 0x4C, widen.savedWidth);
    for (uint32_t set = 0; set < widen.texSets; ++set) {
        const uint32_t tc = widen.texCoords + set * 0x20u;
        for (uint32_t row = 0; row < 2; ++row) {
            Memory::WriteFloat32(tc + row * 0x10u, widen.savedU[set][row * 2]);
            Memory::WriteFloat32(tc + row * 0x10u + 8, widen.savedU[set][row * 2 + 1]);
        }
    }
}

} // namespace

extern "C" void Picture_DrawSelf_HLE_8007b220(CpuContext* ctx)
{
    const uint32_t pic = ctx->gpr[3];
    const uint32_t drawInfo = ctx->gpr[4];
    if (Memory::Read32(pic + 0x28) == 0) {
        return; // no material
    }
    const uint32_t callerSp = ctx->gpr[1];
    const uint32_t frame = callerSp - 0x20u;
    Memory::Write32(frame, callerSp);
    ctx->gpr[1] = frame;

    // this->LoadMtx(drawInfo) (vtable +0x70)
    ctx->gpr[3] = pic;
    ctx->gpr[4] = drawInfo;
    InvokeIndirectCpu(Memory::Read32(Memory::Read32(pic) + 0x70u), ctx);

    // material->SetupGX(IsModulateVertexColor(vtxColors, alpha), alpha) (vtable +0x0C)
    const uint32_t alpha = Memory::Read8(pic + 0xB9);
    ctx->gpr[3] = pic + 0xD8u;
    ctx->gpr[4] = alpha;
    InvokeIndirectCpu(MKW_GADDR(80084610), ctx);
    const uint32_t material = Memory::Read32(pic + 0x28);
    ctx->gpr[4] = ctx->gpr[3];
    ctx->gpr[3] = material;
    ctx->gpr[5] = alpha;
    InvokeIndirectCpu(Memory::Read32(Memory::Read32(material) + 0x0Cu), ctx);
    const uint32_t modulate = ctx->gpr[3];

    // SetVertexFormat(modulate, texCoordNum)
    ctx->gpr[4] = Memory::Read8(pic + 0xE9);
    InvokeIndirectCpu(MKW_GADDR(800846D0), ctx);

    const uint32_t vtxColors = modulate != 0 ? pic + 0xD8u : 0u;
    const uint32_t texCoords = Memory::Read32(pic + 0xEC);
    const uint32_t texCoordNum = Memory::Read8(pic + 0xE9);

    // basePt = GetVtxPos() (returned in r3:r4), kept in this frame
    ctx->gpr[3] = pic;
    InvokeIndirectCpu(MKW_GADDR(800797D0), ctx);
    const uint32_t basePt = frame + 8u;
    Memory::Write32(basePt, ctx->gpr[3]);
    Memory::Write32(basePt + 4u, ctx->gpr[4]);

    const EdgeWiden widen = WidenPictureToScreenEdges(pic, drawInfo, basePt, texCoordNum, texCoords);

    // detail::DrawQuad(basePt, size, texCoordNum, texCoords, vtxColors, alpha): once, or once per part (EdgeWiden::quads)
    const auto drawQuad = [&]() {
        ctx->gpr[3] = basePt;
        ctx->gpr[4] = pic + 0x4Cu;
        ctx->gpr[5] = texCoordNum;
        ctx->gpr[6] = texCoords;
        ctx->gpr[7] = vtxColors;
        ctx->gpr[8] = Memory::Read8(pic + 0xB9);
        InvokeIndirectCpu(MKW_GADDR(80084D20), ctx);
    };
    if (widen.skip) {
        // (not drawn: wholly past the frame on the award screen)
    } else if (widen.active && widen.quadCount > 0) {
        for (int i = 0; i < widen.quadCount; ++i) {
            const EdgeWiden::Quad& q = widen.quads[i];
            Memory::WriteFloat32(basePt, q.x);
            Memory::WriteFloat32(pic + 0x4C, q.width);
            for (uint32_t set = 0; set < widen.texSets; ++set) {
                for (uint32_t k = 0; k < 4; ++k) Memory::WriteFloat32(texCoords + set * 0x20u + (k / 2) * 0x10u + (k % 2) * 8u, q.u[set][k]);
            }
            drawQuad();
        }
        Memory::WriteFloat32(basePt, widen.savedX);
    } else {
        drawQuad();
    }

    PutPictureBack(pic, widen);
    ctx->gpr[1] = callerSp;
}
PPC_NATIVE_OVERRIDE_VOID(8007B220, Picture_DrawSelf_HLE_8007b220, (CpuContext* ctx), (ctx));
