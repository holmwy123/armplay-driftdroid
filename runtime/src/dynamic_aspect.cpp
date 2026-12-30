#include <cstdlib>
#include <unordered_set>
#include <chrono>
#include "hle_stubs.h"
#include "guest_abi/guest_region.h"
#include "memory.h"
#include "guest_function_imports.h"
#include "abi_bridge.h"
#include "runtime_product.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <cstring>
#include <unordered_map>
#include "aurora_events.h"
#include "hle/gx/gx_dynamic_aspect.h"

#include <dolphin/vi.h>
#include <aurora/gfx.h>


// Advanced by GXCopyDisp (gx_copy.cpp), defined in gx_utils.cpp. Declared here
// rather than via gx_internal.h, which is private to the GX HLE sources.
extern "C" int g_gxFrameCount;

namespace {

bool g_widescreenConfigured = false;
// (armplayFold43Wide, 22:49: the Fold played the 4:3 picture with black bands left and right) the game runs its 4:3 picture on a
// narrow screen while widescreen is on, and that picture is made wider to the screen: the 4:3 canvas record grows from 608 units by
// the screen's shape against 4:3, and everything that widens past the frame does so from the 4:3 frame. g_widescreenConfigured stays the
// game's own mode (16:9 or not); Extending() is "the picture is made wider than its frame"
bool g_armplayExtend43 = false;
bool Extending() { return g_widescreenConfigured || g_armplayExtend43; }
uint32_t ArmPlayWidth43(uint32_t surfaceWidth, uint32_t surfaceHeight) {
    const float aspect = MkwDynamicAspect::SurfaceAspect(surfaceWidth, surfaceHeight);
    const float scaled = 608.0f * std::max(1.0f, aspect / (4.0f / 3.0f));
    return std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(scaled / 4.0f)) * 4u, 4u, 0xFFFCu);
}
// ArmPlay: a screen not much wider than 4:3 (a folding phone's inner screen, about 1.1:1) plays the game's own 4:3 picture even with
// widescreen on: the 16:9 picture stretched up for it got some menus and HUD wrong (user, 2026-12-23, Z Fold 8). Widescreen comes back by
// itself when the screen gets wide again (the phone folded / turned). The player's widescreen setting is kept; SCGetAspectRatio asks here
std::atomic<bool> g_armplayNarrow{false};
// (armplayFold43, 2026-12-25: was 1.42. The Z Fold 8's inner screen plays at about 1.58:1, so it got the 16:9 picture with blank bands
// above and below the menus. Now anything narrower than 1.7:1 plays the 4:3 picture made wider to the screen, with the menus widened
// the same way as past 16:9 (user: "use the 4x3 and then extend out the edges"); phones (2:1 and wider) keep 16:9)
constexpr float kArmPlayNarrowAspect = 1.7f;          // (4:3 is 1.333, 3:2 is 1.5, 16:10 1.6, 16:9 1.778)
bool ArmPlayNarrowSurface(uint32_t w, uint32_t h) {
    return w != 0 && h != 0 && static_cast<float>(w) / static_cast<float>(h) < kArmPlayNarrowAspect;
}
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

// (armplayFold43) the frame the menus are laid out in: 4:3 (608 units) when the game runs its 4:3 picture, else 16:9 (832), and the
// canvas record that is made wider than it on a wider screen. Everything below that widens past "the frame" measures from this
bool ArmPlayGame43() {
    const uint32_t sm = Memory::Read32(kSystemManagerInstance);
    return sm != 0 && Memory::Read32(sm + kSystemManagerAspectRatioOffset) == 0;
}
uint32_t ArmPlayFrameRecord() { return ArmPlayGame43() ? kEggScreenRecord43 : kEggScreenRecord169; }
float ArmPlayFrameWidth() {
    return static_cast<float>(ArmPlayGame43() ? MkwDynamicAspect::kEggRecordWidth43 : MkwDynamicAspect::kEggRecordWidth169);
}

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
        : g_armplayExtend43    ? ArmPlayWidth43(surfaceWidth, surfaceHeight)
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

bool MkwArmPlayNarrowScreen() { return g_armplayNarrow.load(std::memory_order_acquire); }

void RequestMkwAspectMode(bool widescreen) {
    g_pendingAspectMode.store(widescreen ? 1 : 0, std::memory_order_release);
}

// The game only asks for its aspect ratio during boot, so a live switch replays each place that
// answer landed. Must run on the game thread at a frame boundary (BeginAuroraFrame), the same
// point ApplyEggScreenRecords already calls back into guest code from.
void ApplyPendingMkwAspectMode(uint32_t surfaceWidth, uint32_t surfaceHeight) {
    const int requested = g_pendingAspectMode.exchange(-1, std::memory_order_acq_rel);
    if (requested < 0) {
        return;
    }
    bool widescreen = requested == 1;
    if (widescreen && ArmPlayNarrowSurface(surfaceWidth, surfaceHeight)) { widescreen = false; g_armplayNarrow.store(true, std::memory_order_release); }
    else if (widescreen) g_armplayNarrow.store(false, std::memory_order_release);
    if (widescreen == g_widescreenConfigured) {
        return;
    }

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
    if (surfaceWidth != 0 && surfaceHeight != 0 && RuntimeConfigFile::WidescreenEnabled(true)) {
        const bool wantWide = !ArmPlayNarrowSurface(surfaceWidth, surfaceHeight);
        if (wantWide != g_widescreenConfigured && g_pendingAspectMode.load(std::memory_order_acquire) < 0) {
            g_armplayNarrow.store(!wantWide, std::memory_order_release);          // (SCGetAspectRatio answers the new mode from here on)
            RequestMkwAspectMode(wantWide);
        }
    }
    if (!Extending() || surfaceWidth == 0 || surfaceHeight == 0) {
        return;
    }
    AuroraSetViewportPolicy(AURORA_VIEWPORT_STRETCH);
    ApplyEggScreenRecords(surfaceWidth, surfaceHeight);
}

void ConfigureMkwDynamicAspect(bool widescreen, uint32_t surfaceWidth, uint32_t surfaceHeight) {
    if (widescreen && ArmPlayNarrowSurface(surfaceWidth, surfaceHeight)) { widescreen = false; g_armplayNarrow.store(true, std::memory_order_release); }
    else if (widescreen) g_armplayNarrow.store(false, std::memory_order_release);
    g_widescreenConfigured = widescreen;
    g_armplayExtend43 = !widescreen && g_armplayNarrow.load(std::memory_order_acquire) && RuntimeConfigFile::WidescreenEnabled(true);
    g_dynamicAspectRatioEnabled = Extending();
    g_lastEggWidth43 = 0;
    g_lastEggWidth169 = 0;
    if (Extending()) {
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
extern uint32_t g_armplayAwardGen;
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
    } else if (g_armplayExtend43) {          // (armplayFold43Wide: the 4:3 picture made wider)
        uint32_t surfaceWidth = 0;
        uint32_t surfaceHeight = 0;
        AuroraGetSurfaceSize(&surfaceWidth, &surfaceHeight);
        wide = static_cast<float>(ArmPlayWidth43(surfaceWidth, surfaceHeight)) / static_cast<float>(MkwDynamicAspect::kEggRecordWidth43);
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
        if (!g_armplayAwardClip) ++g_armplayAwardGen;  // (a new award screen: its layouts' places learned again)
        g_armplayAwardClip = true;
    } else if (!inRace || (named && (std::strcmp(layout, "item_window") == 0 || std::strcmp(layout, "game_image_lap") == 0 ||
                                      std::strcmp(layout, "course_name") == 0 || std::strcmp(layout, "cup_name") == 0 ||
                                      std::strncmp(layout, "game_image", 10) == 0))) {          // (a race starting: its intro too)
#if defined(__ANDROID__)
        if (g_armplayAwardClip) {          // ArmPlay (TEMP-AWARDOFF): which layout ended the award screen, into WiiCompiled/armplay_awardoff.txt
            static const std::string pathOff = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_awardoff.txt").string();
            if (FILE* f = std::fopen(pathOff.c_str(), "a")) { std::fprintf(f, "gen %u off by %s race %d x %.1f\n", g_armplayAwardGen, named ? layout : "?", inRace ? 1 : 0, position[0]); std::fclose(f); }
        }
#endif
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
    } else if (wide > 1.02f && inRace && !award && screens <= 2 &&
               (std::fabs(position[0]) >= 150.0f ||
                // ArmPlay (2026-12-26, armplayCourseCredit): a Pulsar pack's course credit at the start of a race ("<course> by
                // <author>": CtrlRaceTrackInfoDisplay, layout live_message from its CTInfo control, x -120 on 16:9) sits on the left
                // nearer the middle than the HUD; it goes out with the HUD, so it lines up with the position under it
                (named && std::strcmp(layout, "live_message") == 0 && position[0] <= -100.0f))) {
        // Race HUD on the sides (position, lap, item box, timer, map: |x| >= 150 in 16:9 units,
        // as tested in Dolphin) moves out by the extra width, keeping its distance from the
        // screen edge; centred controls (countdown, banners, pause menu, name tags) stay.
        const float extra =
            0.5f * ArmPlayFrameWidth() * (wide - 1.0f);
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
// standings and cup name wait just past the 16:9 frame's right edge and slide in from there, which a screen wider than 16:9 shows: its
// 2D drawing is cut at the frame's right edge (as a 16:9 TV shows it; ArmPlayAwardScissor, gx_transform.cpp), the left side isn't
// (the cup's icon ends a little past it). Set and cleared by ControlLoader_LoadVariant_HLE
float ArmPlayFrameRightFraction() {
    const float canvas = static_cast<float>(Memory::Read16(ArmPlayFrameRecord()));
    if (!(canvas > ArmPlayFrameWidth() + 8.0f)) return 1.0f;
    // (40 units inside the 16:9 frame's edge, of its 832: the cup's icon waits partly inside the frame before it slides in, and half
    // of it showed there; the standings and rank end about 50 units inside it, so nothing of the finished screen is cut)
    return 0.5f + 0.5f * (ArmPlayFrameWidth() - 80.0f) / canvas;
}
bool g_armplayAwardClip = false;
uint32_t g_armplayAwardGen = 0;

extern "C" void ArmPlayAwardScissorLift(bool lift);  // gx_transform.cpp
extern "C" float g_armplayProjScaleX;  // last GXSetProjection(v): m[0] and m[3], orthographic flag
extern "C" float g_armplayProjOffsetX; // (gx_transform.cpp)
extern "C" int g_armplayProjOrtho;

namespace {

// ArmPlay (2026-12-26, armplayMidnightWideMenus): a Mario Kart Midnight pack runs as the Retro Rewind product (its folder is the
// mod root, WiiCompiled/Midnight1, Midnight2, Midnight2HM). Its menus aren't Retro Rewind's: they get the plain game's widening
// (bars and corners out to the screen's edges) and their full-screen picture (the moonlit backdrop) is zoomed to fill the width
static bool ArmPlayMidnightMenus() {
    static const bool midnight = [] {
        const std::string root = RuntimeConfigFile::RetroRewindRoot();
        const auto slash = root.find_last_of("/\\");
        const std::string leaf = slash == std::string::npos ? root : root.substr(slash + 1);
        return RuntimeProduct::IsRetroRewind() && leaf.rfind("Midnight", 0) == 0;
    }();
    return midnight;
}

struct EdgeWiden {
    // ArmPlay: a bar that runs on past the 16:9 frame (the text bars at the bottom, "obi"): its picture past the frame was never seen on
    // a 16:9 TV and can lack what it shows inside (a thin black line under the text bar stopped at the frame). Then the picture is drawn
    // up to the frame as it is, and from there out to the screen's edge the column of the picture just inside the frame is carried on
    // (up to 3 quads: [left part] main [right part]). Only for a picture that doesn't repeat (clamped), so patterns still carry on.
    struct Quad { float x, width; float u[2][4]; };
    bool skip = false;          // (not drawn: a bar-end shadow at the frame)
    bool wholeWidth = false;    // (a picture as wide as the frame or wider)
    int quadCount = 0;
    Quad quads[40] = {};
    float savedX = 0.0f;
    bool active = false;
    float savedWidth = 0.0f;
    uint32_t texCoords = 0;
    uint32_t texSets = 0;
    float savedU[2][4] = {};
    bool zoomed = false;        // (Midnight's backdrop: drawn bigger; its height is put back too)
    float savedHeight = 0.0f;
};

// ArmPlay: one texel of a GX texture in guest memory, as RGBA (the formats menu pictures use; palette formats: false). For finding
// the repeat of a picture's pattern at the 16:9 frame (RepeatAtFrame)
bool TexelRgba(uint32_t image, uint32_t format, int width, int height, int x, int y, uint8_t out[4]) {
    if (image == 0 || x < 0 || y < 0 || x >= width || y >= height) return false;
    int bw = 4, bh = 4, bytes = 32;
    switch (format) {
    case 0x0: bw = 8; bh = 8; break;                 // I4
    case 0x1: case 0x2: bw = 8; bh = 4; break;       // I8, IA4
    case 0x3: case 0x4: case 0x5: break;             // IA8, RGB565, RGB5A3
    case 0x6: bytes = 64; break;                     // RGBA8
    case 0xE: bw = 8; bh = 8; break;                 // CMPR
    default: return false;
    }
    const int blocksPerRow = (width + bw - 1) / bw;
    const uint32_t block = image + static_cast<uint32_t>(((y / bh) * blocksPerRow + x / bw) * bytes);
    // (2026-12-26: a texture outside guest memory was read a texel at a time, each read a fault the runtime catches: thousands a
    // frame, and Midnight's menus froze. Such a picture is left as it is)
    if (!Memory::Contains(block) || !Memory::Contains(block + static_cast<uint32_t>(bytes) - 1u)) return false;
    const int lx = x % bw, ly = y % bh;
    const auto set = [&](uint8_t r, uint8_t g, uint8_t b, uint8_t a) { out[0] = r; out[1] = g; out[2] = b; out[3] = a; };
    switch (format) {
    case 0x0: { const uint8_t v = Memory::Read8(block + (ly * 8 + lx) / 2); const uint8_t n = (lx & 1) ? (v & 15) : (v >> 4);
                set(n * 17, n * 17, n * 17, n * 17); return true; }
    case 0x1: { const uint8_t v = Memory::Read8(block + ly * 8 + lx); set(v, v, v, v); return true; }
    case 0x2: { const uint8_t v = Memory::Read8(block + ly * 8 + lx); const uint8_t i = (v & 15) * 17; set(i, i, i, (v >> 4) * 17); return true; }
    case 0x3: { const uint32_t a = block + (ly * 4 + lx) * 2; const uint8_t i = Memory::Read8(a + 1); set(i, i, i, Memory::Read8(a)); return true; }
    case 0x4: { const uint16_t v = Memory::Read16(block + (ly * 4 + lx) * 2);
                set(((v >> 11) & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31, 255); return true; }
    case 0x5: { const uint16_t v = Memory::Read16(block + (ly * 4 + lx) * 2);
                if (v & 0x8000) set(((v >> 10) & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, (v & 31) * 255 / 31, 255);
                else set(((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 / 7);
                return true; }
    case 0x6: { const uint32_t i = static_cast<uint32_t>(ly * 4 + lx) * 2;
                set(Memory::Read8(block + i + 1), Memory::Read8(block + 32 + i), Memory::Read8(block + 33 + i), Memory::Read8(block + i)); return true; }
    case 0xE: {
        const uint32_t sub = block + static_cast<uint32_t>(((ly / 4) * 2 + lx / 4) * 8);
        const uint16_t c0 = Memory::Read16(sub), c1 = Memory::Read16(sub + 2);
        const uint8_t bits = Memory::Read8(sub + 4 + (ly % 4));
        const int idx = (bits >> (6 - 2 * (lx % 4))) & 3;
        const auto rgb = [](uint16_t c, int k) { return k == 0 ? ((c >> 11) & 31) * 255 / 31 : k == 1 ? ((c >> 5) & 63) * 255 / 63 : (c & 31) * 255 / 31; };
        for (int k = 0; k < 3; ++k) {
            const int a = rgb(c0, k), b = rgb(c1, k);
            int v = idx == 0 ? a : idx == 1 ? b : c0 > c1 ? (idx == 2 ? (2 * a + b) / 3 : (a + 2 * b) / 3) : (idx == 2 ? (a + b) / 2 : 0);
            out[k] = static_cast<uint8_t>(v);
        }
        out[3] = (c0 <= c1 && idx == 3) ? 0 : 255;
        return true;
    }
    default: return false;
    }
}

// basePt: guest address of the quad's top-left point (x is widened in place, it is a stack copy).
EdgeWiden WidenPictureToScreenEdges(uint32_t pic, uint32_t drawInfo, uint32_t basePt,
                                    uint32_t texCoordNum, uint32_t texCoords) {
    EdgeWiden widen;
    // (not in Retro Rewind: its own menus' pictures reach the 16:9 frame's edge in ways the plain game's don't, and widening them
    // smeared their edge pixels across the screen: the engine class buttons, the countdown. Its menus keep the game's 16:9 picture,
    // ArmPlay 2026-12-15)
    // (its "line" pane, the menus' see-through horizontal stripes over the title picture, is the exception: it carries on to the
    // edges as in the plain game, over the title screen's added panels too, user 2026-12-15: they stopped at the 16:9 frame)
    if (!Extending() || g_armplayProjOrtho == 0 ||
        (RuntimeProduct::IsRetroRewind() && !ArmPlayMidnightMenus() && !(Memory::Read32(pic + 0xBC) == 0x6C696E65u /* "line" */ && Memory::Read8(pic + 0xC0) == 0 &&
                                               Memory::ReadFloat32(pic + 0x4C) >= 800.0f))) {          // (the whole-screen one only)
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
    const float canvas = static_cast<float>(Memory::Read16(ArmPlayFrameRecord()));
    if (!(canvas > ArmPlayFrameWidth() + 8.0f)) {
        return widen;                                          // not wider than the frame (16:9, or 4:3: armplayFold43)
    }
    // The screen's own 2D projection: as wide as one of the canvas records (the menus draw with the
    // framebuffer-width one, 608 x the widening, and scale the layout into it by the view matrix).
    const float canvas43 = static_cast<float>(Memory::Read16(kEggScreenRecord43));
    if (std::fabs(2.0f * screenHalf - canvas) > canvas * 0.02f &&
        std::fabs(2.0f * screenHalf - canvas43) > canvas43 * 0.02f) {
        return widen;
    }
    const float frameHalf = screenHalf * (ArmPlayFrameWidth() / canvas);
    const float reach = screenHalf + 2.0f;
    // ArmPlay: a pane counts as reaching the 16:9 edge within 3 units (was 1): thin lines under the menus' text bars stop a hair short
    const float edge = frameHalf - 3.0f;

    const float left = scaleX * baseX + transX;
    const float right = scaleX * (baseX + width) + transX;
    // ArmPlay: the little shadows at the ends of the menus' bars ("shadow_top_l" and the like, a few units wide) sit at the 16:9 frame's
    // edge, where the bar ended on a 16:9 TV. The bar now runs on to the screen's edge, and they hung under it there as a dark mark:
    // not drawn when they're at or past the frame's edge
    if (right - left < 6.0f && (right > frameHalf - 8.0f || left < -frameHalf + 8.0f)) {
        char name[8] = {};
        for (int i = 0; i < 7; ++i) name[i] = static_cast<char>(Memory::Read8(pic + 0xBC + i));
        if (std::strncmp(name, "shadow", 6) == 0) {
            widen.skip = true;
            return widen;
        }
    }
    // (the award screen: the 2D drawing is cut at the frame's right edge by a scissor, gx_transform.cpp; a wide picture, a backdrop or
    // fade, is drawn whole: Picture_DrawSelf_HLE lifts the cut for it)
    widen.wholeWidth = right - left >= frameHalf;
    // (armplayWideRaceBars, user 2026-12-27: on a race's results board the player's highlight bar, which runs past the frame's left
    // edge, was carried on to the screen's edge and poked out left of every other row. In a race only pictures that reach both edges)
    // (both edges: the highlight bar is nearly as wide as the frame and reaches only its left edge)
    if (Memory::Read32(MKW_GADDR(809BD730)) != 0 && !(left <= -edge && right >= edge)) return widen;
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
    // Midnight's title backdrop (two pictures exactly as wide as the 16:9 frame, one over the other, its logo drawn into the top one):
    // left as the game draws it, black past the frame on both sides (user, 2026-12-26: zoomed, it cut off the logo; carried-on edge
    // colours looked bad). Marker for armplayMidnightTitleZoom kept: Midnight's title backdrop
    if (ArmPlayMidnightMenus() && std::fabs(left + frameHalf) < 3.0f && std::fabs(right - frameHalf) < 3.0f) {
        const uint32_t material = Memory::Read32(pic + 0x28);
        const uint32_t texInfo = material != 0 ? Memory::Read32(material + 0x40) : 0;
        if (texInfo != 0 && ((Memory::Read32(texInfo + 0x18) >> 25) & 3u) == 0) {          // (clamped: not the repeating "line" strip)
            EdgeWiden none;
            none.wholeWidth = widen.wholeWidth;
            return none;
        }
    }
    {
        // a clamped picture running on past the frame on a side being widened: the column just inside the frame carries on there
        const uint32_t material = Memory::Read32(pic + 0x28);
        const uint32_t texInfo = material != 0 ? Memory::Read32(material + 0x40) : 0;
        const bool clamped = texInfo != 0 && ((Memory::Read32(texInfo + 0x18) >> 25) & 3u) == 0;
        // (also a picture that ends right at the frame, such as the menus' top and bottom bars: their texture stopped there, and drawn
        // on past it its last texel was smeared out to the edge)
        const bool colLeft = clamped && extraLeft > 0.0f && left < -frameHalf + 1.0f;
        const bool colRight = clamped && extraRight > 0.0f && right > frameHalf - 1.0f;
        const uint32_t sets = texCoords != 0 ? std::min<uint32_t>(texCoordNum, 2u) : 0u;
#if defined(__ANDROID__)
        // ArmPlay (TEMP-EDGES): every picture widened to the screen's edges, how (WiiCompiled/armplay_edges.txt, each name once)
        const auto edgeNote = [&](const char* what, int a, int b) {
            static int lines = 0;
            if (lines >= 200) return;
            char name[17] = {};
            for (int i = 0; i < 16; ++i) name[i] = static_cast<char>(Memory::Read8(pic + 0xBC + i));
            static std::vector<std::string> seen;
            const std::string tag = std::string(name) + ":" + what;
            if (std::find(seen.begin(), seen.end(), tag) != seen.end()) return;
            seen.push_back(tag);
            ++lines;
            static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_edges.txt").string();
            if (FILE* f = std::fopen(path.c_str(), lines == 1 ? "w" : "a")) {
                const uint32_t bitsW = texInfo != 0 ? Memory::Read32(texInfo + 0x18) : 0;
                std::fprintf(f, "%-16s %-10s %d %d  left %.1f right %.1f frame %.1f width %.1f fmt %u wrap %u tex %ux%u\n", name, what, a, b,
                             left, right, frameHalf, width, bitsW >> 28, (bitsW >> 25) & 3u,
                             texInfo != 0 ? Memory::Read16(texInfo + 8) : 0, texInfo != 0 ? Memory::Read16(texInfo + 10) : 0);
                std::fclose(f);
            }
        };
        edgeNote(clamped ? "clamped" : "wraps", colLeft ? 1 : 0, colRight ? 1 : 0);
#endif
        if ((colLeft || colRight) && sets > 0) {
            const float L = baseX;
            const float R = baseX + width;
            // A picture that reaches past the frame by design (the checkered corner of the menus) is drawn whole, its own pixels out to
            // its own edge (the pattern slants off as drawn), and only past that edge is anything carried on. One that stops at the frame
            // (the top and bottom bars) is carried on from the frame
            const float frameL = (-frameHalf - transX) / scaleX;
            const float frameR = (frameHalf - transX) / scaleX;
            const bool ownL = colLeft && L < frameL - 2.0f / scaleX;
            const bool ownR = colRight && R > frameR + 2.0f / scaleX;
            const float mainL = colLeft ? (ownL ? L : frameL) : L - extraLeft;
            const float mainR = colRight ? (ownR ? R : frameR) : R + extraRight;
            const float inward = 12.0f / scaleX;          // (a few units inside the frame: what was really drawn there, past the seam)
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
            const float overlap = 8.0f / scaleX;
            const float texelU = (std::fabs(savedU[0][1] - savedU[0][0]) > 1e-6f && Memory::Read16(texInfo + 0x08) > 0)
                ? std::fabs(width / ((savedU[0][1] - savedU[0][0]) * static_cast<float>(Memory::Read16(texInfo + 0x08)))) : 1.0f;
            // ArmPlay: a pattern that repeats across the picture (the checkered strips in the menus' corners) carries on repeating past
            // the frame instead of one column smeared out (stripes): its repeat is found in the texture itself, just inside the frame
            // (a little further in when the last texels there fade), and that piece is laid down again and again out to the edge.
            // A plain bar (no repeat wider than a texel or two) is still carried on as one column
            const uint32_t image = Memory::Read32(texInfo + 0x00);
            const uint32_t format = Memory::Read32(texInfo + 0x18) >> 28;
            const int texW = Memory::Read16(texInfo + 0x08);
            const int texH = Memory::Read16(texInfo + 0x0A);
            const float du = savedU[0][1] - savedU[0][0];
            const float v0 = Memory::ReadFloat32(texCoords + 0x04u);
            const float v1 = Memory::ReadFloat32(texCoords + 0x14u);
            // one texel across, in the pane's own units
            const float texel = (texW > 0 && std::fabs(du) > 1e-6f) ? std::fabs(width / (du * static_cast<float>(texW))) : 0.0f;
            const auto texelAtX = [&](float x, float vRow, uint8_t out[4]) {
                const float u = uAt(0, 0, x);
                const int tx = static_cast<int>(std::floor(u * static_cast<float>(texW)));
                const int ty = static_cast<int>(std::floor((v0 + (v1 - v0) * vRow) * static_cast<float>(texH)));
                return TexelRgba(image, format, texW, texH, tx, std::clamp(ty, 0, texH - 1), out);
            };
            // the repeat (in texels) just inside the frame on one side: period p and how far in it starts (m texels in), or false
            const auto findRepeat = [&](float edgeX, float inwardSign, int& pOut, int& mOut) {
                if (!(texel > 0.0f) || texW <= 0 || texH <= 0) return false;
                const float rows[4] = {0.125f, 0.375f, 0.625f, 0.875f};
                const auto same = [&](float xa, float xb) {
                    for (float r : rows) {
                        uint8_t a[4], b[4];
                        if (!texelAtX(xa, r, a) || !texelAtX(xb, r, b)) return false;
                        for (int k = 0; k < 4; ++k) if (std::abs(static_cast<int>(a[k]) - static_cast<int>(b[k])) > 40) return false;
                    }
                    return true;
                };
                const float available = std::fabs(edgeX - (inwardSign > 0 ? R : L)) / texel;
                // a stretch that is all one colour (the faded last texels at the frame) repeats at every size: only a stretch with a
                // pattern in it counts, searched for further in until one is found
                const auto varied = [&](int m, int n) {
                    uint8_t first[4];
                    for (float r : rows) {
                        if (!texelAtX(edgeX + inwardSign * (static_cast<float>(m) + 0.5f) * texel, r, first)) return false;
                        for (int i = 1; i < n; ++i) {
                            uint8_t c[4];
                            if (!texelAtX(edgeX + inwardSign * (static_cast<float>(m + i) + 0.5f) * texel, r, c)) return false;
                            for (int k = 0; k < 4; ++k) if (std::abs(static_cast<int>(c[k]) - static_cast<int>(first[k])) > 48) return true;
                        }
                    }
                    return false;
                };
                for (int m : {0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 160}) {
                    for (int p = 3; p <= 64; ++p) {
                        const int n = std::max(2 * p, 8);
                        if (static_cast<float>(m + n + p + 1) > available) break;
                        bool ok = true;
                        for (int i = 0; i < n && ok; ++i) {
                            const float xa = edgeX + inwardSign * (static_cast<float>(m + i) + 0.5f) * texel;
                            ok = same(xa, xa + inwardSign * static_cast<float>(p) * texel);
                        }
                        if (ok && varied(m, p + 1)) { pOut = p; mOut = m; return true; }
                    }
                }
                return false;
            };
            // lays the found piece down from just inside the frame out to the screen's edge (false: too many pieces, use the column)
            const auto repeatOut = [&](float edgeX, float outwardSign, float outerX) {
                int p = 0, m = 0;
                const bool found = findRepeat(edgeX, -outwardSign, p, m);
#if defined(__ANDROID__)
                edgeNote(found ? "repeat" : "norepeat", p, m);
                {   // (TEMP-EDGES: the texels just inside the frame, once per picture: 20 rows, 64 columns inward, as RGBA hex)
                    static std::vector<std::string> dumped;
                    char nm[17] = {};
                    for (int i = 0; i < 16; ++i) nm[i] = static_cast<char>(Memory::Read8(pic + 0xBC + i));
                    const std::string key = std::string(nm) + (outwardSign > 0 ? ">" : "<");
                    if (dumped.size() < 12 && std::find(dumped.begin(), dumped.end(), key) == dumped.end() && texel > 0.0f) {
                        dumped.push_back(key);
                        static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_texels.txt").string();
                        if (FILE* f = std::fopen(path.c_str(), dumped.size() == 1 ? "w" : "a")) {
                            std::fprintf(f, "== %s side %s texel %.3f units, tex %dx%d fmt %u u0 %.4f u1 %.4f v0 %.4f v1 %.4f\n", nm, outwardSign > 0 ? "right" : "left",
                                         texel, texW, texH, format, savedU[0][0], savedU[0][1], v0, v1);
                            for (int r = 0; r < 20; ++r) {
                                const float vr = (static_cast<float>(r) + 0.5f) / 20.0f;
                                for (int k = 0; k < 64; ++k) {
                                    uint8_t c[4] = {};
                                    const bool ok = texelAtX(edgeX - outwardSign * (static_cast<float>(k) + 0.5f) * texel, vr, c);
                                    std::fprintf(f, ok ? "%02x%02x%02x%02x " : "-------- ", c[0], c[1], c[2], c[3]);
                                }
                                std::fprintf(f, "\n");
                            }
                            std::fclose(f);
                        }
                    }
                }
#endif
                if (!found || p < 3) return false;          // (a repeat of a texel or two: a plain bar)
                const float startX = edgeX - outwardSign * static_cast<float>(m) * texel;          // where the piece ends, inside the frame
                const float pieceW = static_cast<float>(p) * texel;
                const float pieceU0 = startX - outwardSign * pieceW;                               // the piece: [pieceU0, startX] (unordered)
                const int count = static_cast<int>(std::ceil(std::fabs(outerX - startX) / pieceW));
                if (count < 1 || widen.quadCount + count > 40) return false;
                for (int i = 0; i < count; ++i) {
                    const float a = startX + outwardSign * static_cast<float>(i) * pieceW;
                    const float b = a + outwardSign * pieceW;
                    // drawn left to right: the piece's texture runs the same way as the picture's
                    if (outwardSign > 0) add(a, b, pieceU0, startX, true);
                    else add(b, a, startX, pieceU0, true);
                }
                return true;
            };
            // A bar that stops at the frame carries on with its plain part: the nearest column inside the frame where the bar is the same
            // across (its stripes alone), not the column at the frame, which can run through the end of a pattern (the faded checker in
            // the top bar's corner) or the bar's end marks (the dark bits under the top bar), and smeared out those made lines
            const auto plainColumn = [&](float edgeX, float inwardSign) {
                if (texel > 0.0f && texW > 0 && texH > 0) {
                    const float available = std::fabs(edgeX - (inwardSign > 0 ? R : L)) / texel;
                    for (int k = 2; static_cast<float>(k + 8) < available && k < 320; ++k) {
                        bool plain = true;
                        for (int r = 0; r < 12 && plain; ++r) {
                            const float vr = (static_cast<float>(r) + 0.5f) / 12.0f;
                            uint8_t a[4];
                            if (!texelAtX(edgeX + inwardSign * (static_cast<float>(k) + 0.5f) * texel, vr, a)) { plain = false; break; }
                            for (int i = 1; i < 6 && plain; ++i) {
                                uint8_t b[4];
                                if (!texelAtX(edgeX + inwardSign * (static_cast<float>(k + i) + 0.5f) * texel, vr, b)) { plain = false; break; }
                                for (int c = 0; c < 4; ++c) if (std::abs(static_cast<int>(a[c]) - static_cast<int>(b[c])) > 12) { plain = false; break; }
                            }
                        }
                        if (plain) return edgeX + inwardSign * (static_cast<float>(k) + 3.0f) * texel;
                    }
                }
                // no plain part: carrying a column on would smear the picture's detail out to the edge (stretched-looking streaks).
                // The picture is left as the game draws it (user: nothing stretched that distorts the picture, 2026-12-15)
                return std::numeric_limits<float>::quiet_NaN();
            };
            // the picture's own last few texels at its edge are alike (a plain end): its last column can be carried on without streaks
            const auto plainEnd = [&](float edgeX, float inwardSign) {
                if (!(texel > 0.0f) || texW <= 0 || texH <= 0) return true;          // (not readable: as before)
                for (int r = 0; r < 12; ++r) {
                    const float vr = (static_cast<float>(r) + 0.5f) / 12.0f;
                    uint8_t a[4];
                    if (!texelAtX(edgeX + inwardSign * 0.5f * texel, vr, a)) return true;
                    for (int i = 1; i < 6; ++i) {
                        uint8_t b[4];
                        if (!texelAtX(edgeX + inwardSign * (static_cast<float>(i) + 0.5f) * texel, vr, b)) break;
                        for (int c = 0; c < 4; ++c) if (std::abs(static_cast<int>(a[c]) - static_cast<int>(b[c])) > 24) return false;
                    }
                }
                return true;
            };
            // ArmPlay (2026-12-26, armplayEdgeScanCache): the texel scans above (up to tens of thousands of texel reads a picture) ran
            // every frame for every picture at the frame's edge; Midnight's menus have dozens of them (its character icons sit past the
            // frame) and a frame took seconds ("no frame for 19 s", then closed). Each picture's answer is kept for the same picture,
            // texture and place, so the scan runs once
            struct ScanResult { float colL, colR; bool ok; };
            static std::unordered_map<uint64_t, ScanResult> scanCache;
            const uint64_t scanKey = (static_cast<uint64_t>(pic) << 32) ^ (static_cast<uint64_t>(image) * 0x9E3779B1ull) ^
                (static_cast<uint64_t>(static_cast<int32_t>(mainL * 4.0f)) << 20) ^ (static_cast<uint64_t>(static_cast<int32_t>(mainR * 4.0f)) << 8) ^
                (static_cast<uint64_t>(static_cast<int32_t>(width * 4.0f)) << 40) ^ ((colLeft ? 1u : 0u) | (colRight ? 2u : 0u) | (ownL ? 4u : 0u) | (ownR ? 8u : 0u));
            ScanResult scanned;
            if (const auto hit = scanCache.find(scanKey); hit != scanCache.end()) {
                scanned = hit->second;
            } else {
                scanned.colL = colLeft && !ownL ? plainColumn(mainL, 1.0f) : 0.0f;
                scanned.colR = colRight && !ownR ? plainColumn(mainR, -1.0f) : 0.0f;
                scanned.ok = !(std::isnan(scanned.colL) || std::isnan(scanned.colR) || (colLeft && ownL && !plainEnd(L, 1.0f)) ||
                               (colRight && ownR && !plainEnd(R, -1.0f)));
                if (scanCache.size() > 4096) scanCache.clear();
                scanCache.emplace(scanKey, scanned);
            }
            const float colL = scanned.colL;
            const float colR = scanned.colR;
            if (!scanned.ok) {
#if defined(__ANDROID__)
                edgeNote("nosmear", colLeft ? 1 : 0, colRight ? 1 : 0);
#endif
                EdgeWiden none;
                none.wholeWidth = widen.wholeWidth;
                return none;
            }
            (void)repeatOut;          // (a repeating piece: kept for later, not used: a plain carry-on looked right, 2026-12-14 mockup)
            add(mainL, mainR, 0.0f, 0.0f, false);
            // (past a picture's own edge: its last texel column, no overlap; from the frame: its plain column, over the last few units)
            if (colLeft) {
                if (ownL) add(L - extraLeft, mainL, mainL + 0.5f * texelU, mainL + 0.5f * texelU, true);
                else add(L - extraLeft, mainL + overlap, colL, colL, true);
            }
            if (colRight) {
                if (ownR) add(mainR, R + extraRight, mainR - 0.5f * texelU, mainR - 0.5f * texelU, true);
                else add(mainR - overlap, R + extraRight, colR, colR, true);
            }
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
    if (widen.zoomed) Memory::WriteFloat32(pic + 0x50, widen.savedHeight);
    for (uint32_t set = 0; set < widen.texSets; ++set) {
        const uint32_t tc = widen.texCoords + set * 0x20u;
        for (uint32_t row = 0; row < 2; ++row) {
            Memory::WriteFloat32(tc + row * 0x10u, widen.savedU[set][row * 2]);
            Memory::WriteFloat32(tc + row * 0x10u + 8, widen.savedU[set][row * 2 + 1]);
        }
    }
}


// ---------------------------------------------------------------------------------------------------------------------------
// ArmPlay: Retro Rewind's title screen on a screen wider than 16:9 (user, 2026-12-15, from the approved mockup). Its picture is
// nine panels (a Mario in each) over a rainbow with a checker, split by white lines with a soft glow. Past the 16:9 frame the
// pattern carries on: more panels of the same width, without Marios (the background alone, kRrTitleBg*), each with its white line
// and glow, out to the screen's edges, however wide the screen. Nothing is stretched: the panels are drawn new, as quads of the
// picture's own material, its texture read at one white texel (in a white line) and coloured by the vertex colours.
#include "armplay_rr_title_bg.inc"

// 1: title_top (the picture's top 140 rows), 2: title_bottom (its other 316), 0: something else. Checked by the texture itself
// (size, format and a few texels), so another Retro Rewind version's picture is left alone
int ArmPlayRrTitlePart(uint32_t pic) {
    if (!RuntimeProduct::IsRetroRewind() || !Extending()) return 0;
    const uint32_t material = Memory::Read32(pic + 0x28);
    const uint32_t texInfo = material != 0 ? Memory::Read32(material + 0x40) : 0;
    if (texInfo == 0) return 0;
    const uint32_t image = Memory::Read32(texInfo + 0x00);
    const int w = Memory::Read16(texInfo + 0x08), h = Memory::Read16(texInfo + 0x0A);
    const uint32_t format = Memory::Read32(texInfo + 0x18) >> 28;
    if (w != 832 || format != 4 || (h != 140 && h != 316)) return 0;
    static uint32_t knownImage[2] = {0, 0};
    static int knownPart[2] = {0, 0};
    for (int i = 0; i < 2; ++i) if (knownImage[i] == image) return knownPart[i];
    const RrTexel* check = h == 140 ? kRrTitleTopCheck : kRrTitleBottomCheck;
    int part = h == 140 ? 1 : 2;
    for (int i = 0; i < 5; ++i) {
        uint8_t c[4];
        if (!TexelRgba(image, format, w, h, check[i].x, check[i].y, c) ||
            std::abs(c[0] - check[i].r) > 6 || std::abs(c[1] - check[i].g) > 6 || std::abs(c[2] - check[i].b) > 6) { part = 0; break; }
    }
    static int slot = 0;
    knownImage[slot] = image; knownPart[slot] = part; slot ^= 1;
    return part;
}

// the white line's look across it, in texels from its centre: a solid core, then a glow that fades out (as the screen shows
// the real lines: measured in screen pixels on the Xiaomi, 2.53 pixels a texel, and tuned with the user)
float ArmPlayRrLineAlpha(float d) {
    // measured on the game's own lines on the Xiaomi (2026-12-15, the extended title screen side by side): fully white 4 pixels each
    // side of the centre, a quick fall to the edge by 9, then a thin darker ring just outside (negative: towards black), then the
    // wide faint glow fading out by 40 pixels. Pixels here are the Xiaomi's: 2.53 a texel
    const float p = std::fabs(d) * 2.53f;
    if (p <= 4.0f) return 1.0f;
    static const float edge[] = {0.98f, 0.88f, 0.68f, 0.45f, 0.24f, 0.06f, -0.07f, -0.05f, 0.0f};          // (pixels 4..12)
    float a = 0.0f;
    if (p < 12.0f) { const int i = static_cast<int>(p) - 4; const float t = p - static_cast<float>(i + 4); a = edge[i] * (1.0f - t) + edge[i + 1] * t; }
    if (p > 9.0f && p < 40.0f) a += 0.10f * std::pow((40.0f - p) / 31.0f, 1.3f) * std::min(1.0f, (p - 9.0f) / 3.0f);
    return a;
}

} // namespace

// draws the panels past the frame for one of the two title pictures, after the picture itself (its material is set up, with vertex
// colours on). drawQuad draws with the picture's basePt / size / texCoords / colours as they stand in guest memory
// ArmPlay (2026-12-26, armplayMidnightTitleBlack): Midnight's title backdrop (its two 832-wide pictures, 140 and 316 rows) on a screen
// wider than 16:9: black from the picture's sides to the screen's edges (left alone, the sides showed whatever was drawn behind)
static bool ArmPlayMidnightTitlePicture(uint32_t pic) {
    if (!ArmPlayMidnightMenus() || !Extending()) return false;
    const uint32_t material = Memory::Read32(pic + 0x28);
    const uint32_t texInfo = material != 0 ? Memory::Read32(material + 0x40) : 0;
    if (texInfo == 0) return false;
    const int w = Memory::Read16(texInfo + 0x08), h = Memory::Read16(texInfo + 0x0A);
    return w == 832 && (h == 140 || h == 316) && ((Memory::Read32(texInfo + 0x18) >> 25) & 3u) == 0;
}
template <typename DrawQuad>
static void ArmPlayMidnightTitleBlackSides(uint32_t pic, uint32_t drawInfo, uint32_t basePt, uint32_t texCoords, uint32_t texSets,
                                           DrawQuad drawQuad) {
    float scaleX = Memory::ReadFloat32(pic + 0x84);
    float transX = Memory::ReadFloat32(pic + 0x90);
    if (!(scaleX > 1e-4f) || std::fabs(Memory::ReadFloat32(pic + 0x88)) > 1e-4f) return;
    if (drawInfo != 0 && (Memory::Read8(drawInfo + 0x50) & 0x80) != 0) {
        const float view = Memory::ReadFloat32(drawInfo + 0x04);
        scaleX *= view; transX = transX * view + Memory::ReadFloat32(drawInfo + 0x10);
    }
    const float p0 = g_armplayProjScaleX;
    if (!(p0 > 1e-4f) || std::fabs(g_armplayProjOffsetX) > 0.01f || g_armplayProjOrtho == 0) return;
    const float screenHalf = 1.0f / p0;
    const float baseX = Memory::ReadFloat32(basePt);
    const float width = Memory::ReadFloat32(pic + 0x4C);
    if (!(width > 1.0f)) return;
    const float edgeL = (-screenHalf - transX) / scaleX - 2.0f;
    const float edgeR = (screenHalf - transX) / scaleX + 2.0f;
    uint32_t savedTc[16];
    const uint32_t sets = std::min<uint32_t>(texSets, 2u);
    for (uint32_t i = 0; i < sets * 8u; ++i) savedTc[i] = Memory::Read32(texCoords + 4u * i);
    uint32_t savedCol[4];
    for (int i = 0; i < 4; ++i) { savedCol[i] = Memory::Read32(pic + 0xD8u + 4u * i); Memory::Write32(pic + 0xD8u + 4u * i, 0x000000FFu); }
    // every corner at the picture's middle texel (opaque), times black
    for (uint32_t set = 0; set < sets; ++set)
        for (uint32_t k = 0; k < 4; ++k) { Memory::WriteFloat32(texCoords + set * 0x20u + k * 8u, 0.5f); Memory::WriteFloat32(texCoords + set * 0x20u + k * 8u + 4u, 0.5f); }
    if (edgeL < baseX - 0.5f) { Memory::WriteFloat32(basePt, edgeL); Memory::WriteFloat32(pic + 0x4C, baseX - edgeL + 0.5f); drawQuad(); }
    if (edgeR > baseX + width + 0.5f) { Memory::WriteFloat32(basePt, baseX + width - 0.5f); Memory::WriteFloat32(pic + 0x4C, edgeR - (baseX + width - 0.5f)); drawQuad(); }
    Memory::WriteFloat32(basePt, baseX); Memory::WriteFloat32(pic + 0x4C, width);
    for (uint32_t i = 0; i < sets * 8u; ++i) Memory::Write32(texCoords + 4u * i, savedTc[i]);
    for (int i = 0; i < 4; ++i) Memory::Write32(pic + 0xD8u + 4u * i, savedCol[i]);
}

template <typename DrawQuad>
static void ArmPlayRrTitleSides(uint32_t pic, uint32_t drawInfo, uint32_t basePt, uint32_t texCoords, int part, DrawQuad drawQuad) {
    float scaleX = Memory::ReadFloat32(pic + 0x84);
    float transX = Memory::ReadFloat32(pic + 0x90);
    if (!(scaleX > 1e-4f) || std::fabs(Memory::ReadFloat32(pic + 0x88)) > 1e-4f) return;
    if (drawInfo != 0 && (Memory::Read8(drawInfo + 0x50) & 0x80) != 0) {
        const float view = Memory::ReadFloat32(drawInfo + 0x04);
        scaleX *= view; transX = transX * view + Memory::ReadFloat32(drawInfo + 0x10);
    }
    const float p0 = g_armplayProjScaleX;
    if (!(p0 > 1e-4f) || std::fabs(g_armplayProjOffsetX) > 0.01f || g_armplayProjOrtho == 0) return;
    const float screenHalf = 1.0f / p0;
    const float baseX = Memory::ReadFloat32(basePt), baseY = Memory::ReadFloat32(basePt + 4);
    const float width = Memory::ReadFloat32(pic + 0x4C), height = Memory::ReadFloat32(pic + 0x50);
    if (!(width > 1.0f) || !(height > 1.0f)) return;
    const float texPerUnit = 832.0f / width;
    const int texH = part == 1 ? 140 : 316, rowOff = part == 1 ? 0 : 140;
    const float unitsPerRow = height / static_cast<float>(texH);
    // which way the picture's rows go from basePt: nw4r lays out with y up, a quad drawn from basePt down (y - height). A pane whose
    // origin is at its bottom then has basePt.y = +height; if it were the other way round (-height), rows go up instead
    const uint8_t origin = Memory::Read8(pic + 0xBA);
    const float down = (origin / 3 == 2 && Memory::ReadFloat32(basePt + 4) < 0.0f) ? -1.0f : 1.0f;
    // the screen's edges in the picture's own units, then in texels from the picture's left edge
    const float edgeL = ((-screenHalf - transX) / scaleX - baseX) * texPerUnit - 1.0f;
    const float edgeR = ((screenHalf - transX) / scaleX - baseX) * texPerUnit + 1.0f;
    if (!(edgeL < -2.0f) && !(edgeR > 834.0f)) return;          // (no room past the frame: a 16:9 screen)
#if defined(__ANDROID__)
    {   // ArmPlay (TEMP-RRTITLE): once per picture, where the sides go, into WiiCompiled/armplay_rrtitle.txt
        static int said = 0;
        if (said < 2 && !(said == 1 && part == 1)) {
            ++said;
            static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_rrtitle.txt").string();
            if (FILE* f = std::fopen(path.c_str(), said == 1 ? "w" : "a")) {
                std::fprintf(f, "part %d base %.1f,%.1f size %.1fx%.1f edges %.1f..%.1f texels origin %u scaleX %.4f transX %.1f screenHalf %.1f\n", part, baseX,
                             Memory::ReadFloat32(basePt + 4), width, height, edgeL, edgeR, Memory::Read8(pic + 0xBA), scaleX, transX, screenHalf);
                std::fclose(f);
            }
        }
    }
#endif

    // what is changed for the drawing, put back after
    float savedSize[2] = {width, height};
    uint32_t savedTc[8], savedCol[4];
    for (int i = 0; i < 8; ++i) savedTc[i] = Memory::Read32(texCoords + 4u * i);
    for (int i = 0; i < 4; ++i) savedCol[i] = Memory::Read32(pic + 0xD8u + 4u * i);
    // every corner reads the one white texel (in the first white line)
    const float wu = 92.5f / 832.0f, wv = (part == 1 ? 70.5f : 150.5f) / static_cast<float>(texH);
    for (int k = 0; k < 4; ++k) { Memory::WriteFloat32(texCoords + 8u * k, wu); Memory::WriteFloat32(texCoords + 8u * k + 4u, wv); }
    const auto colour = [](const uint8_t c[3], uint8_t a) { return (uint32_t(c[0]) << 24) | (uint32_t(c[1]) << 16) | (uint32_t(c[2]) << 8) | a; };
    const auto quad = [&](float tx0, float tx1, float r0, float r1, uint32_t lt, uint32_t rt, uint32_t lb, uint32_t rb) {
        Memory::WriteFloat32(basePt, baseX + tx0 / texPerUnit);
        Memory::WriteFloat32(basePt + 4, baseY - down * r0 * unitsPerRow);
        Memory::WriteFloat32(pic + 0x4C, (tx1 - tx0) / texPerUnit);
        Memory::WriteFloat32(pic + 0x50, (r1 - r0) * unitsPerRow);
        Memory::Write32(pic + 0xD8, lt); Memory::Write32(pic + 0xDC, rt); Memory::Write32(pic + 0xE0, lb); Memory::Write32(pic + 0xE4, rb);
        drawQuad();
    };
    constexpr float PX = 37.9f, PY = 37.0f, OY = 0.5f, LINE0 = 91.5f, SPACING = 92.428f;
    for (int side = 0; side < 2; ++side) {
        const float a = side == 0 ? std::max(edgeL, -4000.0f) : 832.0f;
        const float b = side == 0 ? 0.0f : std::min(edgeR, 4832.0f);
        if (!(b - a > 0.5f)) continue;
        // the background: bands of a few rows, split where the checker changes (across and down)
        for (float r0 = 0.0f; r0 < static_cast<float>(texH) - 0.01f;) {
            const float full0 = r0 + rowOff;
            const float nextY = (std::floor((full0 - OY) / PY) + 1.0f) * PY + OY - rowOff;
            const float r1 = std::min({r0 + 8.0f, nextY, static_cast<float>(texH)});
            const int cy = static_cast<int>(std::floor((full0 + 0.01f - OY) / PY));
            const int rowA = std::clamp(static_cast<int>(full0), 0, 455), rowB = std::clamp(static_cast<int>(r1 + rowOff) - 1, 0, 455);
            for (float x0 = a; x0 < b - 0.01f;) {
                const float x1 = std::min(b, (std::floor(x0 / PX + 1e-4f) + 1.0f) * PX);
                const int cx = static_cast<int>(std::floor(x0 / PX + 1e-4f));
                const auto& tbl = (((cx + cy) & 1) == 0) ? kRrTitleBg0 : kRrTitleBg1;
                const uint32_t top = colour(tbl[rowA], 255), bottom = colour(tbl[rowB], 255);
                quad(x0, x1, r0, r1, top, top, bottom, bottom);
                x0 = x1;
            }
            r0 = r1;
        }
        // the white lines and their glow, every SPACING texels as in the picture (the one at the frame's edge too, over it)
        const int kFrom = static_cast<int>(std::floor((a - 16.0f - LINE0) / SPACING)), kTo = static_cast<int>(std::ceil((b + 16.0f - LINE0) / SPACING));
        for (int k = kFrom; k <= kTo; ++k) {
            const float c = LINE0 + SPACING * k;
            if (c > 16.0f && c < 816.0f) continue;          // (the picture's own lines)
            // the solid core as one quad, then thin strips across the edges and the ring (a quarter texel: crisp, as the game's own),
            // wider ones through the faint glow. White lightens, black (the ring) darkens
            {
                const float h = 4.0f / 2.53f;
                const float x0 = std::max(c - h, std::max(edgeL, -4000.0f)), x1 = std::min(c + h, std::min(edgeR, 4832.0f));
                static const uint8_t white[3] = {255, 255, 255};
                if (x1 > x0) quad(x0, x1, 0.0f, static_cast<float>(texH), colour(white, 255), colour(white, 255), colour(white, 255), colour(white, 255));
            }
            for (int sideOf = -1; sideOf <= 1; sideOf += 2) {
                for (float d = 4.0f / 2.53f; d < 16.0f;) {
                    const float step = d < 5.0f ? 0.25f : 1.0f;
                    const float da = d, db = std::min(d + step, 16.0f);
                    d = db;
                    const float xa = c + sideOf * da, xb = c + sideOf * db;
                    float x0 = std::min(xa, xb), x1 = std::max(xa, xb);
                    x0 = std::max(x0, std::max(edgeL, -4000.0f)); x1 = std::min(x1, std::min(edgeR, 4832.0f));
                    if (!(x1 > x0)) continue;
                    const float al = ArmPlayRrLineAlpha(x0 - c), ar = ArmPlayRrLineAlpha(x1 - c);
                    if (std::fabs(al) < 0.003f && std::fabs(ar) < 0.003f) continue;
                    // (a strip that crosses from lightening to darkening is split at zero by the steps being small; its sign is its middle's)
                    const bool dark = (al + ar) < 0.0f;
                    static const uint8_t white[3] = {255, 255, 255}, black[3] = {0, 0, 0};
                    const auto toA = [&](float v) { return static_cast<uint8_t>(std::lround(std::clamp(dark ? -v : v, 0.0f, 1.0f) * 255.0f)); };
                    const uint32_t l = colour(dark ? black : white, toA(al)), rr = colour(dark ? black : white, toA(ar));
                    quad(x0, x1, 0.0f, static_cast<float>(texH), l, rr, l, rr);
                }
            }
        }
    }
    Memory::WriteFloat32(basePt, baseX); Memory::WriteFloat32(basePt + 4, baseY);
    Memory::WriteFloat32(pic + 0x4C, savedSize[0]); Memory::WriteFloat32(pic + 0x50, savedSize[1]);
    for (int i = 0; i < 8; ++i) Memory::Write32(texCoords + 4u * i, savedTc[i]);
    for (int i = 0; i < 4; ++i) Memory::Write32(pic + 0xD8u + 4u * i, savedCol[i]);
}


// (armplayBigRacesRankWide, 2026-12-27) a picture whose texture is wider than its box: hle/rank_icons.cpp's position icons for 13th
// and up, at the game's full size (user: "make custom size boxes for them so they stay the same size as the original ones"). Given
// the bound texture's data address, how many times its box's width it is to be drawn (1 for every other picture). Set by rank_icons.
float (*g_armplayPictureWide)(uint32_t textureData) = nullptr;
extern "C" uint32_t ArmPlayBoundTexData(uint32_t tid);  // hle/gx/gx_texture.cpp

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

    // ArmPlay: Retro Rewind's title picture on a wide screen: vertex colours on (the panels past the frame are drawn coloured by them,
    // ArmPlayRrTitleSides); the picture itself is drawn with them all white, as before
    const int rrTitle = ArmPlayRrTitlePart(pic);
    const bool midTitle = rrTitle == 0 && ArmPlayMidnightTitlePicture(pic);
    uint32_t rrSavedCol[4] = {0, 0, 0, 0};
    if (rrTitle != 0 || midTitle) {
        for (int i = 0; i < 4; ++i) rrSavedCol[i] = Memory::Read32(pic + 0xD8u + 4u * i);
        Memory::Write32(pic + 0xD8u, 0xFFFFFFFEu);          // (not all white: IsModulateVertexColor says yes)
    }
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

    if (rrTitle != 0 || midTitle) for (int i = 0; i < 4; ++i) Memory::Write32(pic + 0xD8u + 4u * i, 0xFFFFFFFFu);          // (the picture itself: white, unchanged)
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
    const bool lifted = g_armplayAwardClip && widen.wholeWidth;
    if (lifted) ArmPlayAwardScissorLift(true);
    if (widen.skip) {
        // (not drawn: a bar-end shadow at the frame)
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
        // (armplayBigRacesRankWide) a wide position icon: the box drawn that many times wider, its left edge where the game has it; a
        // scaled pane of the same layout (the icon's glow, 3x) keeps its centre on the icon's: x moves by w(r-1)/2 in the layout,
        // that over its own scale here
        const float wide = g_armplayPictureWide ? g_armplayPictureWide(ArmPlayBoundTexData(0)) : 1.0f;
        if (wide > 1.001f && wide < 4.0f) {
            const float w = Memory::ReadFloat32(pic + 0x4C), x = Memory::ReadFloat32(basePt);
            const float scale = std::max(Memory::ReadFloat32(pic + 0x44), 0.01f);
            Memory::WriteFloat32(pic + 0x4C, w * wide);
            Memory::WriteFloat32(basePt, x + w / 2 - w * wide / 2 + w * (wide - 1) / (2 * scale));
            drawQuad();
            Memory::WriteFloat32(basePt, x);
            Memory::WriteFloat32(pic + 0x4C, w);
        } else {
            drawQuad();
        }
    }

    if (lifted) ArmPlayAwardScissorLift(false);
    PutPictureBack(pic, widen);
    if (rrTitle != 0) {
        if (modulate != 0 && texCoords != 0 && texCoordNum >= 1) ArmPlayRrTitleSides(pic, drawInfo, basePt, texCoords, rrTitle, drawQuad);
        for (int i = 0; i < 4; ++i) Memory::Write32(pic + 0xD8u + 4u * i, rrSavedCol[i]);
    }
    if (midTitle) {
        if (modulate != 0 && texCoords != 0 && texCoordNum >= 1) ArmPlayMidnightTitleBlackSides(pic, drawInfo, basePt, texCoords, texCoordNum, drawQuad);
        for (int i = 0; i < 4; ++i) Memory::Write32(pic + 0xD8u + 4u * i, rrSavedCol[i]);
    }
    ctx->gpr[1] = callerSp;
}
PPC_NATIVE_OVERRIDE_VOID(8007B220, Picture_DrawSelf_HLE_8007b220, (CpuContext* ctx), (ctx));

// ---------------------------------------------------------------------------------------------------------------------------
// ArmPlay: the end of a Grand Prix on a screen wider than 16:9 (g_armplayAwardClip). Its standings, rank and cup name wait just
// past the 16:9 frame's right edge and slide in from there, which a wider screen shows. Here each of those pieces waits past the
// screen's own edge instead and slides in from off the screen, whatever the screen's shape: every 2D piece of a layout is moved
// with its layout's root (the control: a standings row, the cup name), so a row moves as one. A root right of 320 of the frame's
// 416 units is pushed out in proportion (320 stays put, the frame's edge goes well past the screen's), so a root that has
// arrived (left of 320: everything on the finished screen) is where the game puts it, and the slide keeps its shape, faster over
// the stretch the wider screen adds. nw4r::lyt::Pane::LoadMtx (PAL 0x80079770, USA 0x800796D0) and TextBox::LoadMtx (PAL
// 0x8007C6B0, USA 0x8007C610; the same with the y column negated), reimplemented with the shift: matrix = drawInfo's view (when its
// flag is set) x the pane's global matrix (+0x84), loaded as position matrix 0 and made current
float ArmPlayFrameShare() {
    const float canvas = static_cast<float>(Memory::Read16(ArmPlayFrameRecord()));
    if (!(canvas > ArmPlayFrameWidth() + 8.0f)) return 1.0f;
    return ArmPlayFrameWidth() / canvas;
}

// ArmPlay: whether a pane is really drawn: its own global alpha (+0xB9, the alpha it is drawn with: its own times its parent's only when
// it takes its parent's, "influenced alpha") is not 0 and it and every parent are visible (flag +0xBB bit 0). Reading each parent's own
// alpha (+0xB8), as before, counted pieces under a see-through container as hidden although they draw (they don't take its alpha):
// the award screen's "150cc / 1st-6th" board was never moved off for that (2026-12-15)
static bool ArmPlayPaneShows(uint32_t pane) {
    if (Memory::Read8(pane + 0xB9u) == 0) return false;
    for (uint32_t q = pane, i = 0; q != 0 && i < 64; q = Memory::Read32(q + 0x0Cu), ++i)
        if ((Memory::Read8(q + 0xBBu) & 1u) == 0) return false;
    return true;
}

extern "C" int ArmPlayHudBandOn();
extern "C" int ArmPlayLinkViewHalf();
extern "C" float g_armplayProjScaleY;
// In a race the off-frame rule is for the results board's own pieces only (rows "ranking_null", the name lines "chara_name_null"):
// the HUD (minimap, its icons, position, item box) sits past a 4:3 frame on purpose on a wide screen (user 2026-12-27 17:34)
static bool ArmPlayOffFramePane(uint32_t pane) {
    if (Memory::Read32(MKW_GADDR(809BD730)) == 0) return true;
    for (uint32_t q = pane, i = 0; q != 0 && i < 16; q = Memory::Read32(q + 0x0Cu), ++i) {
        char n[17] = {0};
        for (int k = 0; k < 16; ++k) n[k] = static_cast<char>(Memory::Read8(q + 0xBCu + k));
        if (std::strcmp(n, "ranking_null") == 0 || std::strcmp(n, "chara_name_null") == 0) return true;
    }
    return false;
}
// armplayWideOffFrame: whether pieces wholly past the menus' frame are drawn past the screen's edge now (below)
static bool ArmPlayOffFrameNow() {
    const uint32_t raceinfo = Memory::Read32(MKW_GADDR(809BD730));
    if (ArmPlayMidnightMenus() && raceinfo == 0) return true;
    static const bool on = [] { const char* v = std::getenv("ARMPLAY_WIDE_OFFFRAME"); return !(v && v[0] == '0'); }();
    if (!on) return false;
    if (raceinfo == 0) return true;
    // In a race: see ArmPlayOffFramePane (the results board only)
    // Raceinfo +0xC: its players; the first one's state flags +0x38, bit 0x2 finished
    const uint32_t players = Memory::Read32(raceinfo + 0xCu);
    const uint32_t first = players >= 0x80000000u ? Memory::Read32(players) : 0;
    return first >= 0x80000000u && (Memory::Read32(first + 0x38u) & 0x2u) != 0;
}
uint32_t g_armplayWatchPanes[160];
const char* g_armplayWatchWhat[160];
int g_armplayWatchCount = 0;
int g_armplayWatchDraws[160];
extern "C" { extern int32_t g_scissorLeft, g_scissorTop, g_scissorWidth, g_scissorHeight; extern float g_viewportState[6]; extern float g_armplayProjOffsetX; void GXSetScissor(uint32_t left, uint32_t top, uint32_t wd, uint32_t ht); }
uint32_t g_armplayClipBoxPane = 0, g_armplayClipPanes[48];
static int32_t s_classBoxL = 0, s_classBoxT = 0, s_classBoxR = 0, s_classBoxB = 0;   // (armplayBigRacesClassRacers) the Racers box in EFB pixels
static bool s_classBoxOk = false;
int g_armplayClipCount = 0;
float g_armplayClipBoxX = 0.0f, g_armplayClipBoxHalf = 0.0f;
uint32_t g_armplayClipStamp = 0;
static void ArmPlayLoadPaneMtx(CpuContext* ctx, bool textBox) {
    const uint32_t pane = ctx->gpr[3];
    const uint32_t drawInfo = ctx->gpr[4];
    float m[3][4];
    const bool view = (Memory::Read8(drawInfo + 0x50) & 0x80u) != 0;          // (rlwinm 25,31,31: the 0x80 bit)
    const auto rd = [](uint32_t a, float (&out)[3][4]) { for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) out[r][c] = Memory::ReadFloat32(a + static_cast<uint32_t>((r * 4 + c) * 4)); };
    float g[3][4];
    rd(pane + 0x84u, g);
    if (view) {
        float v[3][4];
        rd(drawInfo + 4u, v);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                m[r][c] = v[r][0] * g[0][c] + v[r][1] * g[1][c] + v[r][2] * g[2][c] + (c == 3 ? v[r][3] : 0.0f);
            }
        }
    } else {
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) m[r][c] = g[r][c];
    }
    if (textBox) {
        m[0][1] = -m[0][1];
        m[1][1] = -m[1][1];
        m[2][1] = -m[2][1];
    }
    // (armplayBigRacesClassRacers diagnostics, 2026-12-29: where the class page's Racers row's panes are really drawn, on the phone's 16:9
    // menus and the PC's 4:3 ones: each watched pane once, its drawn middle and x scale, its width, and the screen's half width)
    if (g_armplayWatchCount > 0) {
        for (int i = 0; i < g_armplayWatchCount && i < 160; ++i) {
            if (g_armplayWatchPanes[i] != pane) continue;
            if (++g_armplayWatchDraws[i] != 150) break;          // (once settled: the page's slide-in is over by then)
            g_armplayWatchPanes[i] = 0;
            char nm[17] = {0};
            for (int j = 0; j < 16; ++j) nm[j] = static_cast<char>(Memory::Read8(pane + 0xBCu + j));
            std::fprintf(stderr, "[class-draw] %s %s x %.1f scale %.3f width %.1f (screen half %.1f, frame half %.1f)\n", g_armplayWatchWhat[i], nm, m[0][3], m[0][0],
                         Memory::ReadFloat32(pane + 0x4Cu), g_armplayProjScaleX > 1e-6f ? 1.0f / g_armplayProjScaleX : 0.0f,
                         g_armplayProjScaleX > 1e-6f ? ArmPlayFrameShare() / g_armplayProjScaleX : 0.0f);
            break;
        }
    }
    // ArmPlay (TEMP-EDGE2): every piece that shows past the 16:9 frame's sides, whatever the screen, with its root, whether the award
    // screen's flag was set and the projection, into WiiCompiled/armplay_edge2.txt: the award screen's "150cc / 1st-6th" board still
    // sat at the right edge and went through neither award log (2026-12-15)
    if (g_armplayProjScaleX > 1e-6f) {
        const float share2 = ArmPlayFrameShare();
        const float fh = share2 / g_armplayProjScaleX;
        const float px = m[0][3] + g_armplayProjOffsetX / g_armplayProjScaleX;
        if (share2 < 0.999f && std::fabs(px) > fh * 1.02f && std::fabs(px) < (1.0f / g_armplayProjScaleX) * 1.3f) {
            bool shows2 = true;
            uint32_t root2 = pane;
            for (uint32_t q = pane, i = 0; q != 0 && i < 64; q = Memory::Read32(q + 0x0Cu), ++i) root2 = q;
            shows2 = ArmPlayPaneShows(pane);
            static int lines3 = 0;
            static std::vector<std::string> said3;
            // (from each award screen on only: the menus filled the 400 lines before the first cup ended, 2026-12-15)
            static uint32_t gen3 = 0;
            if (gen3 != g_armplayAwardGen) { gen3 = g_armplayAwardGen; lines3 = 0; said3.clear(); }
            char rn[17] = {0}, pn[17] = {0};
            for (int i = 0; i < 16; ++i) { rn[i] = static_cast<char>(Memory::Read8(root2 + 0xBCu + i)); pn[i] = static_cast<char>(Memory::Read8(pane + 0xBCu + i)); }
            const std::string tag = std::string(rn) + "/" + pn + ":" + std::to_string(static_cast<int>(px / fh * 10.0f)) + (g_armplayAwardClip ? "A" : "-");
            if (shows2 && g_armplayAwardGen != 0 && lines3 < 400 && std::find(said3.begin(), said3.end(), tag) == said3.end()) {
                said3.push_back(tag); ++lines3;
                static const std::string path3 = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_edge2.txt").string();
                if (FILE* f = std::fopen(path3.c_str(), lines3 == 1 ? "w" : "a")) {
                    std::fprintf(f, "award %d root %-16s piece %-16s x %.3f (frame halves) ortho %d offX %.4f scaleX %.6f text %d view %d\n", g_armplayAwardClip ? 1 : 0, rn, pn,
                                 px / fh, static_cast<int>(g_armplayProjOrtho), g_armplayProjOffsetX, g_armplayProjScaleX, textBox ? 1 : 0, view ? 1 : 0);
                    std::fclose(f);
                }
            }
        }
    }
    // ArmPlay (TEMP-SLIDE2): on the award screen, the pieces the slide below doesn't look at (another projection) and where they are,
    // into WiiCompiled/armplay_slide2.txt: the 1st-6th column still showed at the right edge (2026-12-15)
    if (g_armplayAwardClip && !(g_armplayProjOrtho != 0 && std::fabs(g_armplayProjOffsetX) < 0.001f && g_armplayProjScaleX > 1e-6f)) {
        static int lines2 = 0;
        static std::vector<std::string> said2;
        char pn[17] = {0};
        for (int i = 0; i < 16; ++i) pn[i] = static_cast<char>(Memory::Read8(pane + 0xBCu + i));
        const std::string tag = std::string(pn) + ":" + std::to_string(static_cast<int>(m[0][3] / 20.0f));
        if (lines2 < 300 && std::find(said2.begin(), said2.end(), tag) == said2.end()) {
            said2.push_back(tag); ++lines2;
            static const std::string path2 = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_slide2.txt").string();
            if (FILE* f = std::fopen(path2.c_str(), lines2 == 1 ? "w" : "a")) {
                std::fprintf(f, "piece %-16s x %.1f y %.1f ortho %d offX %.4f scaleX %.6f text %d\n", pn, m[0][3], m[1][3], static_cast<int>(g_armplayProjOrtho), g_armplayProjOffsetX, g_armplayProjScaleX, textBox ? 1 : 0);
                std::fclose(f);
            }
        }
    }
    // the slide in from off the screen (award screen, the menus' own centred 2D only)
    if (g_armplayAwardClip && g_armplayProjOrtho != 0 && std::fabs(g_armplayProjOffsetX) < 0.001f && g_armplayProjScaleX > 1e-6f) {
        const float share = ArmPlayFrameShare();
        if (share < 0.999f) {
            uint32_t root = pane;
            for (int i = 0; i < 64; ++i) {
                const uint32_t parent = Memory::Read32(root + 0x0Cu);
                if (parent == 0) break;
                root = parent;
            }
            // the root's place on screen (the same view as the piece)
            const float gx = Memory::ReadFloat32(root + 0x84u + 12u);
            const float gy = Memory::ReadFloat32(root + 0x84u + 28u);
            float x = gx;
            if (view) x = Memory::ReadFloat32(drawInfo + 4u) * gx + Memory::ReadFloat32(drawInfo + 8u) * gy + Memory::ReadFloat32(drawInfo + 16u);
            const float screenHalf = 1.0f / g_armplayProjScaleX;
            const float frameHalf = screenHalf * share;
            // the layout's leftmost piece (each piece's place from its root, the smallest seen): where the layout starts. A layout
            // that waits past the 16:9 frame (its leftmost piece's middle beyond the frame's edge: unseen on a 16:9 TV) is moved on
            // past the phone's edge, and as it slides in it comes back to its own place by the time it's 30% of the frame's
            // half inside the edge. Layouts that never went past the frame aren't moved at all (the final screen as the game draws it)
            struct Seen { float minRel; float maxU; float lastX; int64_t movedMs; };
            static std::unordered_map<uint32_t, Seen> seen;
            static uint32_t seenGen = 0;
            if (seenGen != g_armplayAwardGen) { seen.clear(); seenGen = g_armplayAwardGen; }
            const float rel = m[0][3] - x;
            // only pieces that show count for where the layout starts: the cup award's rows keep pieces at alpha 0 (a separator line
            // and the character icon, far left of the row) until the row has slid in, and counting them kept the rows' leftmost inside
            // the frame, so nothing moved (2026-12-15 log: "line" 0.93 frame halves left of the row's root)
            const bool shows = ArmPlayPaneShows(pane);
            const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            auto it = seen.try_emplace(root, Seen{1e9f, -1e9f, x, nowMs - 10000}).first;          // (a layout first seen counts as standing still)
            if (std::fabs(x - it->second.lastX) > 0.002f * frameHalf) { it->second.lastX = x; it->second.movedMs = nowMs; }
            if (shows) it->second.minRel = std::min(it->second.minRel, rel);
            const float u = x + (it->second.minRel < 1e8f ? it->second.minRel : rel);
            it->second.maxU = std::max(it->second.maxU, u);
            const float edge = frameHalf;
            const float knee = edge - 0.3f * frameHalf;
            const float farU = std::max(it->second.maxU, edge);
            float add = 0.0f;
            if (it->second.maxU >= edge - 0.02f * frameHalf && u > knee) {
                const float t = std::min(1.0f, (u - knee) / std::max(farU - knee, 1e-4f));
                add = (screenHalf - edge + 0.3f * frameHalf) * t + std::max(0.0f, u - farU);
                m[0][3] += add;
            }
            // a piece that shows, standing still past the 16:9 frame's right edge (where a 16:9 TV shows nothing): moved on past the
            // phone's edge, as the TV would have it. The award screen's 1st-6th labels and class still sat at the right edge
            // (2026-12-15, Xiaomi); pieces sliding through still slide (only a layout that hasn't moved for 0.3 s is moved off)
            if (shows && nowMs - it->second.movedMs > 300 && m[0][3] > edge + 0.01f * frameHalf && m[0][3] < screenHalf + frameHalf) {
                const float off = screenHalf + frameHalf - m[0][3];
                m[0][3] += off; add += off;
                static int hid = 0;
                if (hid < 60) { ++hid;
                    char pn3[17] = {0};
                    for (int i = 0; i < 16; ++i) pn3[i] = static_cast<char>(Memory::Read8(pane + 0xBCu + i));
                    static const std::string path3 = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_slide3.txt").string();
                    if (FILE* f = std::fopen(path3.c_str(), hid == 1 ? "w" : "a")) {
                        std::fprintf(f, "hid %-16s rootX %.3f pieceX %.3f text %d\n", pn3, x / frameHalf, (m[0][3] - off) / frameHalf, textBox ? 1 : 0);
                        std::fclose(f);
                    }
                }
            }
            {   // ArmPlay (TEMP-SLIDE): each layout root's and piece's place on the award screen, in frame halves, into WiiCompiled/armplay_slide.txt
                static int lines = 0;
                static std::vector<std::string> said;
                char rn[17] = {0}, pn[17] = {0};
                for (int i = 0; i < 16; ++i) { rn[i] = static_cast<char>(Memory::Read8(root + 0xBCu + i)); pn[i] = static_cast<char>(Memory::Read8(pane + 0xBCu + i)); }
                const std::string tag = std::string(rn) + "/" + pn + ":" + std::to_string(static_cast<int>(x / frameHalf * 20.0f));
                if (lines < 600 && std::find(said.begin(), said.end(), tag) == said.end()) {
                    said.push_back(tag);
                    ++lines;
                    static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_slide.txt").string();
                    if (FILE* f = std::fopen(path.c_str(), lines == 1 ? "w" : "a")) {
                        std::fprintf(f, "gen %u root %-16s piece %-16s rootX %.3f pieceX %.3f leftmost %.3f maxLeftmost %.3f screen %.3f add %.3f shows %d\n", g_armplayAwardGen, rn, pn,
                                     x / frameHalf, (m[0][3] - add) / frameHalf, u / frameHalf, it->second.maxU / frameHalf, screenHalf / frameHalf, add / frameHalf, shows ? 1 : 0);
                        std::fclose(f);
                    }
                }
            }
        }
    }
    // ArmPlay (2026-12-26, armplayMidnightOffFrame): Midnight's menus slide their buttons in from past the 16:9 frame's edge and keep
    // them waiting just outside it (the kart and drift screens: the buttons' bars and karts sat at the left edge of a wider screen for a
    // moment, then slid through). A piece of a menu that is wholly past the 16:9 frame (where a 16:9 TV shows nothing) and isn't part of
    // a widened backdrop (those are centred inside it) is drawn past the phone's edge instead, as the TV would have it; once any of it
    // is inside the frame it is drawn where the game puts it. Menus only (not in a race, not the award screen's own slide above)
    // (armplayWideOffFrame, user 2026-12-27: the base game too, in every menu and on the race's end screens: results, standings and
    // panels showed for a moment at the screen's edges before sliding in or after sliding out. In a race only once the first local
    // player has finished, so name tags and the HUD near the edges of a wide screen are left alone while racing. ARMPLAY_WIDE_OFFFRAME=0
    // turns it off except for Midnight's menus)
    if (!g_armplayAwardClip && ArmPlayOffFrameNow() && ArmPlayOffFramePane(pane) && g_armplayProjOrtho != 0 && std::fabs(g_armplayProjOffsetX) < 0.001f &&
        g_armplayProjScaleX > 1e-6f) {
        const float share = ArmPlayFrameShare();
        if (share < 0.999f) {
            const float screenHalf = 1.0f / g_armplayProjScaleX;
            const float frameHalf = screenHalf * share;
            const float halfW = 0.5f * std::fabs(m[0][0]) * std::fabs(Memory::ReadFloat32(pane + 0x4Cu));
            const float px = m[0][3];
            if (std::fabs(px) - halfW > frameHalf && std::fabs(px) - halfW < screenHalf) {
                m[0][3] += px > 0.0f ? screenHalf + frameHalf : -(screenHalf + frameHalf);
            }
        }
    }
    // (armplayWideRaceBars: a squeeze of wide bars past the frame after the finish was tried and taken out the same evening: it caught
    // the minimap and other HUD pieces, user 2026-12-27 17:34)
    // ArmPlay Link race, each phone full screen (gx_transform.cpp): the 2-player HUD is laid out for half the screen. Each piece of
    // this phone's player's HUD keeps its size but its place is spread from the middle of its half to the whole screen (its layout's
    // distance from the half's middle doubled), so it lands where the 3D view, also stretched from the half, puts things (name tags
    // too). The other player's pieces, and the thin line between the halves, go off the screen. (2026-12-23 13:18, user's screenshots)
    if (ArmPlayHudBandOn() && g_armplayProjScaleY > 1e-6f) {
        const int half = ArmPlayLinkViewHalf();
        const float H = 1.0f / g_armplayProjScaleY;           // (the screen's half height in layout units)
        uint32_t root = pane;
        for (int i = 0; i < 64; ++i) { const uint32_t parent = Memory::Read32(root + 0x0Cu); if (parent == 0) break; root = parent; }
        const float rgx = Memory::ReadFloat32(root + 0x84u + 12u), rgy = Memory::ReadFloat32(root + 0x84u + 28u);
        float ry = rgy;
        if (view) ry = Memory::ReadFloat32(drawInfo + 4u + 16u) * rgx + Memory::ReadFloat32(drawInfo + 4u + 20u) * rgy + Memory::ReadFloat32(drawInfo + 4u + 28u);
        const float yc = half == 0 ? 0.5f * H : -0.5f * H;
        const float eps = 0.04f * H;
        const float ph = Memory::ReadFloat32(pane + 0x50u), pw = Memory::ReadFloat32(pane + 0x4Cu);
        if (std::fabs(m[1][3]) < eps && ph > 0.0f && ph < 0.03f * H && g_armplayProjScaleX > 1e-6f && pw > 0.5f / g_armplayProjScaleX) {
            m[1][3] += 100.0f * H;          // (the line between the halves)
        } else if (std::fabs(ry) >= eps) {
            if ((ry > 0.0f) == (half == 0)) m[1][3] += ry - yc;          // (this phone's player's: spread to the whole screen)
            else m[1][3] += 100.0f * H;                                   // (the other player's)
        }
    }
    // armplayEdgeLog (ARMPLAY_EDGE_LOG=1, tests): every 2D piece that shows on the strips a wide screen adds past the menus' frame,
    // once per piece, parent and place (in tenths of the frame's half), with whether a race is on, to the log: what slides through
    // or waits on the screen's edges that a TV in the game's own shape would not show
    {
        static const bool edgeLog = [] { const char* v = std::getenv("ARMPLAY_EDGE_LOG"); return v && v[0] == '1'; }();
        if (edgeLog && g_armplayProjOrtho != 0 && std::fabs(g_armplayProjOffsetX) < 0.001f && g_armplayProjScaleX > 1e-6f) {
            const float share = ArmPlayFrameShare();
            const float screenHalf = 1.0f / g_armplayProjScaleX, frameHalf = screenHalf * share;
            const float halfW = 0.5f * std::fabs(m[0][0]) * std::fabs(Memory::ReadFloat32(pane + 0x4Cu));
            const float px = m[0][3];
            if (share < 0.999f && std::fabs(px) + halfW > frameHalf * 1.01f && std::fabs(px) - halfW < screenHalf && ArmPlayPaneShows(pane)) {
                static std::unordered_set<std::string> said;
                static int lines = 0;
                const uint32_t parent = Memory::Read32(pane + 0x0Cu);
                const uint32_t grand = parent ? Memory::Read32(parent + 0x0Cu) : 0;
                char pn[17] = {0}, an[17] = {0}, gn[17] = {0};
                for (int i = 0; i < 16; ++i) {
                    pn[i] = static_cast<char>(Memory::Read8(pane + 0xBCu + i));
                    if (parent) an[i] = static_cast<char>(Memory::Read8(parent + 0xBCu + i));
                    if (grand) gn[i] = static_cast<char>(Memory::Read8(grand + 0xBCu + i));
                }
                const bool race = Memory::Read32(MKW_GADDR(809BD730)) != 0;
                const int at = static_cast<int>(px / frameHalf * 10.0f);
                const std::string key = std::string(gn) + "/" + an + "/" + pn + ":" + std::to_string(at) + (race ? "R" : "M");
                if (lines < 3000 && said.insert(key).second) {
                    ++lines;
                    std::fprintf(stderr, "[edge-log] %s %s/%s/%s at %.2f half-width %.2f (frame halves, screen %.2f) text %d\n", race ? "race" : "menu", gn, an, pn,
                                 px / frameHalf, halfW / frameHalf, screenHalf / frameHalf, textBox ? 1 : 0);
                }
            }
        }
    }
    // (armplayBigRacesClassRacers, user 2026-12-30 phone videos: the next number showed past the right arrow as it slid in; held or
    // shortened slides didn't feel like switching) the class page's Racers numbers slide as the game has them, but are drawn only
    // inside their box, cut at its edges like a window: while a number's pane is drawn the GX scissor is the box (the value's
    // "black_base", drawn before them) on top of the game's own, and the game's scissor is put back at the next other pane
    {
        static bool cut = false;
        int32_t& boxL = s_classBoxL; int32_t& boxT = s_classBoxT; int32_t& boxR = s_classBoxR; int32_t& boxB = s_classBoxB;
        bool& boxOk = s_classBoxOk;
        // (only while the class page runs: it stamps g_armplayClipStamp every frame. 4000 pane draws without a new stamp: it isn't on
        // screen (its panes' memory may be another's by then). Not forgotten: the page is built well before it's shown, and clearing it
        // then meant it was never cut, PC 2026-12-30)
        static uint32_t seenStamp = 0, drawsSince = 0;
        if (g_armplayClipStamp != seenStamp) { seenStamp = g_armplayClipStamp; drawsSince = 0; }
        else if (drawsSince < 100000) ++drawsSince;
        const bool active = g_armplayClipBoxPane != 0 && drawsSince <= 4000 && seenStamp != 0;
        if (!active) boxOk = false;
        bool number = false;
        if (active) {
            if (pane == g_armplayClipBoxPane && g_armplayProjScaleX > 1e-6f && g_armplayProjScaleY > 1e-6f && g_viewportState[2] > 1.0f) {
                // the box in EFB pixels: layout units -> the projection (centred, 2D) -> the viewport
                const float hw = 0.5f * std::fabs(m[0][0]) * std::fabs(Memory::ReadFloat32(pane + 0x4Cu));
                const float hh = 0.5f * std::fabs(m[1][1]) * std::fabs(Memory::ReadFloat32(pane + 0x50u));
                const auto ex = [&](float x) { return g_viewportState[0] + (x * g_armplayProjScaleX + g_armplayProjOffsetX + 1.0f) * 0.5f * g_viewportState[2]; };
                const auto ey = [&](float y) { return g_viewportState[1] + (1.0f - y * g_armplayProjScaleY) * 0.5f * g_viewportState[3]; };
                boxL = static_cast<int32_t>(std::floor(ex(m[0][3] - hw))); boxR = static_cast<int32_t>(std::ceil(ex(m[0][3] + hw)));
                boxT = static_cast<int32_t>(std::floor(std::min(ey(m[1][3] + hh), ey(m[1][3] - hh)))); boxB = static_cast<int32_t>(std::ceil(std::max(ey(m[1][3] + hh), ey(m[1][3] - hh))));
                boxOk = boxR > boxL && boxB > boxT;
                g_armplayClipBoxX = m[0][3]; g_armplayClipBoxHalf = hw;
                static int said = 0;
                if (said < 3) { ++said; std::fprintf(stderr, "[class-clip] box at %.1f half %.1f: EFB %d..%d x %d..%d (viewport %.0f %.0f %.0f %.0f, game scissor %d %d %d %d)\n", m[0][3], hw, boxL, boxR, boxT, boxB,
                                                       g_viewportState[0], g_viewportState[1], g_viewportState[2], g_viewportState[3], g_scissorLeft, g_scissorTop, g_scissorWidth, g_scissorHeight); }
            }
            if (boxOk) for (int i = 0; i < g_armplayClipCount; ++i) if (g_armplayClipPanes[i] == pane) { number = true; break; }
            if (textBox) {   // (diagnostics: which text boxes are drawn through here while the class page is on, the first 40 by name)
                static std::unordered_set<uint32_t> seenT; static int saidT = 0;
                if (saidT < 40 && seenT.insert(pane).second) {
                    ++saidT;
                    const uint32_t parent = Memory::Read32(pane + 0x0Cu);
                    char nm[17] = {0}, pn[17] = {0};
                    for (int j = 0; j < 16; ++j) { nm[j] = static_cast<char>(Memory::Read8(pane + 0xBCu + j)); if (parent) pn[j] = static_cast<char>(Memory::Read8(parent + 0xBCu + j)); }
                    bool mine = false; for (int i = 0; i < g_armplayClipCount; ++i) mine = mine || g_armplayClipPanes[i] == pane;
                    std::fprintf(stderr, "[class-clip] text %s/%s %08X at %.1f,%.1f%s\n", pn, nm, pane, m[0][3], m[1][3], mine ? " (a number's)" : "");
                }
            }
        }
        if (number) {
            const int32_t l = std::max(boxL, g_scissorLeft), t = std::max(boxT, g_scissorTop);
            const int32_t r = std::min(boxR, g_scissorLeft + g_scissorWidth), b = std::min(boxB, g_scissorTop + g_scissorHeight);
            GXSetScissor(static_cast<uint32_t>(l), static_cast<uint32_t>(t), static_cast<uint32_t>(std::max(1, r - l)), static_cast<uint32_t>(std::max(1, b - t)));
            cut = true;
            static int said = 0;
            if (said < 6) { ++said; char nm[17] = {0}; for (int j = 0; j < 16; ++j) nm[j] = static_cast<char>(Memory::Read8(pane + 0xBCu + j));
                            std::fprintf(stderr, "[class-clip] number pane %s at %.1f drawn cut to the box\n", nm, m[0][3]); }
        } else if (cut) {
            GXSetScissor(static_cast<uint32_t>(g_scissorLeft), static_cast<uint32_t>(g_scissorTop), static_cast<uint32_t>(g_scissorWidth), static_cast<uint32_t>(g_scissorHeight));
            cut = false;
        }
    }
    const uint32_t callerSp = ctx->gpr[1];
    const uint32_t frame = callerSp - 0x40u;
    Memory::Write32(frame, callerSp);
    ctx->gpr[1] = frame;
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) Memory::WriteFloat32(frame + 8u + static_cast<uint32_t>((r * 4 + c) * 4), m[r][c]);
    ctx->gpr[3] = frame + 8u;
    ctx->gpr[4] = 0;
    InvokeIndirectCpu(MKW_GADDR(8017310C), ctx);          // GXLoadPosMtxImm(m, GX_PNMTX0)
    ctx->gpr[3] = 0;
    InvokeIndirectCpu(MKW_GADDR(80173214), ctx);          // GXSetCurrentMtx(GX_PNMTX0)
    ctx->gpr[1] = callerSp;
}

extern "C" void Pane_LoadMtx_HLE_80079770(CpuContext* ctx) { ArmPlayLoadPaneMtx(ctx, false); }
PPC_NATIVE_OVERRIDE_VOID(80079770, Pane_LoadMtx_HLE_80079770, (CpuContext* ctx), (ctx));
extern "C" void TextBox_LoadMtx_HLE_8007c6b0(CpuContext* ctx) { ArmPlayLoadPaneMtx(ctx, true); }
PPC_NATIVE_OVERRIDE_VOID(8007C6B0, TextBox_LoadMtx_HLE_8007c6b0, (CpuContext* ctx), (ctx));

// (armplayBigRacesClassRacers, 2026-12-30 PC: no text box ever came through TextBox_LoadMtx above, so the number couldn't be cut there)
// A text pane's DrawSelf (nw4r TextBox::DrawSelf, its vtable's slot 6: US 8007B7D0, PAL 8007B870, from the class page's vtable log): a
// Racers number's text is drawn with the GX scissor at its box (on top of the game's own), and the game's scissor is put back after
extern "C" void TextBox_DrawSelf_8007b870(CpuContext* ctx) {
    const uint32_t pane = ctx->gpr[3];
    bool number = false;
    if (s_classBoxOk && g_armplayClipBoxPane != 0) for (int i = 0; i < g_armplayClipCount; ++i) if (g_armplayClipPanes[i] == pane) { number = true; break; }
    if (number) {
        const int32_t l = std::max(s_classBoxL, g_scissorLeft), t = std::max(s_classBoxT, g_scissorTop);
        const int32_t r = std::min(s_classBoxR, g_scissorLeft + g_scissorWidth), b = std::min(s_classBoxB, g_scissorTop + g_scissorHeight);
        GXSetScissor(static_cast<uint32_t>(l), static_cast<uint32_t>(t), static_cast<uint32_t>(std::max(1, r - l)), static_cast<uint32_t>(std::max(1, b - t)));
        static int said = 0;
        if (said < 6) { ++said; char nm[17] = {0}; for (int j = 0; j < 16; ++j) nm[j] = static_cast<char>(Memory::Read8(pane + 0xBCu + j));
                        std::fprintf(stderr, "[class-clip] number text %s drawn cut to the box %d..%d x %d..%d\n", nm, l, r, t, b); }
    }
    MKW_GUEST_NEXT(8007B870)(ctx);
    if (number) GXSetScissor(static_cast<uint32_t>(g_scissorLeft), static_cast<uint32_t>(g_scissorTop), static_cast<uint32_t>(g_scissorWidth), static_cast<uint32_t>(g_scissorHeight));
}
REGISTER_NATIVE_WRAPPER_AS(0x8007B870, TextBox_DrawSelf_8007b870, "TextBox_DrawSelf_8007b870");
