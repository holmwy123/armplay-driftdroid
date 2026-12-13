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

#ifdef __ANDROID__
#include <android/log.h>
#endif

// Advanced by GXCopyDisp (gx_copy.cpp), defined in gx_utils.cpp. Declared here
// rather than via gx_internal.h, which is private to the GX HLE sources.
extern "C" int g_gxFrameCount;

namespace {

bool g_widescreenConfigured = false;
// Title scene tracking for the white widescreen sides (see NoteControlLoaded).
bool g_titleScene = false;
int g_lastControlLoadFrame = -1000;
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

void UpdateMkwDynamicAspectSurface(uint32_t surfaceWidth, uint32_t surfaceHeight) {
    if (!g_widescreenConfigured || surfaceWidth == 0 || surfaceHeight == 0) {
        return;
    }
    AuroraSetViewportPolicy(AURORA_VIEWPORT_STRETCH);
    ApplyEggScreenRecords(surfaceWidth, surfaceHeight);
    const bool whiteSides = g_titleScene && Memory::Read32(MKW_GADDR(809BD730)) == 0 &&
                            MkwDynamicAspect::AspectRatioFactor(surfaceWidth, surfaceHeight) > 1.02f;
    AuroraSetDisplayClearOverride(whiteSides ? 1u : 0u, 0xFF, 0xFF, 0xFF);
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

    AuroraSetDisplayClearOverride(0u, 0, 0, 0);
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

// ArmPlay widescreen for menus (screens wider than 16:9), the Dolphin look: the backgrounds and
// the top and bottom bars stretch to the screen edges; the bars' title, instruction text and Back
// button move with their bar; everything else (buttons, text, pictures) keeps its 16:9 shape in
// the middle.
enum class MenuWide { Keep, Stretch, FollowBar };

// The Title scene (title screen and license pages) is drawn at its 16:9 size in the middle, the
// title screen and the blurred copy of it behind the license pages at the same place, so nothing
// jumps between them; the empty sides are cleared white instead of black. A scene loads its
// controls in one burst, so a burst that includes the "title" layout marks the Title scene and the
// next burst without it ends it.

void NoteControlLoaded(const char* layout) {
    if (g_gxFrameCount - g_lastControlLoadFrame > 30) {
        g_titleScene = false;
    }
    g_lastControlLoadFrame = g_gxFrameCount;
    if (layout != nullptr && std::strcmp(layout, "title") == 0) {
        g_titleScene = true;
    }
}

MenuWide MenuWideRule(const char* layout) {
    if (IsFullScreenLayout(layout) || std::strcmp(layout, "bg") == 0 ||
        std::strcmp(layout, "option_bg") == 0 || std::strcmp(layout, "bg_ranking") == 0 ||
        std::strcmp(layout, "ending_photo_snap_bg") == 0) {
        return MenuWide::Stretch;
    }
    if (std::strcmp(layout, "common_w008_back") == 0) {
        return MenuWide::FollowBar;
    }
    // obi_top, obi_bottom, obi_top_go, gr_obi_top, option_obi_top, present_obi_top_course, ...
    if (std::strstr(layout, "obi_") != nullptr) {
        return (std::strstr(layout, "_text") != nullptr || std::strstr(layout, "_message") != nullptr)
                   ? MenuWide::FollowBar
                   : MenuWide::Stretch;
    }
    return MenuWide::Keep;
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
    const uint32_t screens = raceConfig != 0 ? Memory::Read8(raceConfig + 0x29u) : 1u;
    const MenuWide menuRule = named ? MenuWideRule(layout) : MenuWide::Keep;
    NoteControlLoaded(named ? layout : nullptr);

    if (wide > 1.02f && menuRule == MenuWide::Stretch) {
        // Backgrounds, bars and black backdrops: stretched to the full width.
        position[0] *= wide;
        position[3] *= wide;
    } else if (wide > 1.02f && !inRace && menuRule == MenuWide::FollowBar) {
        // Title, instruction text and Back button: same place on their stretched bar.
        position[0] *= wide;
    } else if (wide > 1.02f && inRace && screens <= 2 && std::fabs(position[0]) >= 150.0f) {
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

#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "ArmPlayWide",
                        "LoadVariant layout=%s x=%.1f y=%.1f sx=%.3f sy=%.3f wide=%.3f rule=%d race=%d",
                        named ? layout : "?", position[0], position[1], position[3], position[4], wide,
                        static_cast<int>(menuRule), inRace ? 1 : 0);
#endif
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
