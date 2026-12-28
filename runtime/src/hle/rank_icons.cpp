// mkw100: position icons for 13th and up on the race HUD's position counter (CtrlRaceRankNum).
//
// The game's counter only has pictures for 1st..12th. The later ones (180x128 like the game's own) are
// drawn from rank_icons/rank_glyphs.bin next to the executable by rank_compose.cpp, coloured by how
// far up the field the place is. That takes about 0.1 s a place, so a worker thread does it: a place
// asked for is composed first, then the places round it (the next ones a racer passes). Until a place
// is ready the counter keeps the icon it shows (or, with none yet, the overlay digits), so the race
// never waits for it. The same way with the racer count under the place (local_vs.cpp's setting, past
// 255 racers). When the glyph file is missing the HUD overlay's vector digits are used instead.
//
// Each race keeps a few buffers (kSlots) in the race scene's structsDebug heap (MEM2): a place shown
// is copied into one and bound as TPLBind does, then handed to the counter's own texture pattern
// animation (see Show). A buffer goes to another place once no counter shows it and it has not been
// shown for kReuseAfter (the GX layer is told its bytes changed), so a race needs a few hundred KB
// however many places a player passes. Textures must sit in MEM1/MEM2: the GX layer rejects texture
// data outside them (a fixed runtime span gave "GXLoadTexObj rejected data-out-of-range").

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "rank_icons.h"
#include "rank_compose.h"
#include "rank_game_look.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "gx_guest_write.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <unordered_map>
#include <vector>

namespace {

constexpr uint32_t kFirstPlace = 13;
constexpr uint32_t kLastPlace = PlayerSlots::kMaxPlayers;
constexpr uint32_t kMaxTplBytes = 0x40 + RankCompose::kMaxWide * 128 * 4;  // (armplayBigRacesRankFullColour: RGBA8, 4 bytes a pixel)
//  // a 180x128 RGB5A3 TPL is 0xB440 bytes; the game's look at full size is up to kMaxWide wide (armplayBigRacesRankWide)
const uint32_t kIconRkSystem = ::GuestRegion::Translate(0x802A4080u);
constexpr uint32_t kIconSceneManager = 0x54;    // EGG::SceneManager*: current scene at +0xC
constexpr uint32_t kIconStructsDebug = 0xC90;   // GameScene: EGG::ExpHeap* (MEM2; see race_heap.cpp)
constexpr uint32_t kIconRvlHeap = 0x10;
const uint32_t kIconAllocFromExpHeap = ::GuestRegion::Translate(0x80198D88u);// MEMAllocFromExpHeapEx(heap, size, align)

// This race's buffers: the bound copy of `place` at `tpl` (0: not allocated yet).
constexpr uint32_t kSlots = 12;
constexpr auto kReuseAfter = std::chrono::milliseconds(250);
// An icon: the place, the racer count (it decides the colour), and whether the count is drawn too.
constexpr uint32_t kIdBits = 14, kIdMask = (1u << kIdBits) - 1;
static_assert(kLastPlace <= kIdMask);
constexpr uint32_t IconId(uint32_t place, uint32_t racers, bool showRacers) {
    return uint32_t(showRacers) << (2 * kIdBits) | racers << kIdBits | place;
}
constexpr uint32_t IdPlace(uint32_t icon) { return icon & kIdMask; }
constexpr uint32_t IdRacers(uint32_t icon) { return icon >> kIdBits & kIdMask; }
constexpr bool IdShowRacers(uint32_t icon) { return (icon >> (2 * kIdBits) & 1) != 0; }
struct IconSlot { uint32_t tpl = 0, icon = 0; std::chrono::steady_clock::time_point shown{}; float wide = 1.0f; };
std::array<IconSlot, kSlots> g_slots{};

// (armplayBigRacesRankWide) how many times the game's box width a slot's picture is drawn, by its texture data's main-RAM address (any
// view of it): dynamic_aspect.cpp's Picture_DrawSelf asks for every picture it draws
float WideFor(uint32_t textureData) {
    if (textureData == 0) return 1.0f;
    for (const IconSlot& s : g_slots)
        if (s.tpl != 0 && s.wide > 1.0f && ((s.tpl + 0x40) & 0x1FFFFFFFu) == (textureData & 0x1FFFFFFFu)) return s.wide;
    return 1.0f;
}
MKW_SAVE_STATE(g_slots);

// Composed places (rank_compose.cpp), filled by the worker thread.
namespace composer {
constexpr uint32_t kAround = 8;  // places either side composed ahead of time,
constexpr uint32_t kWholeField = 255;  // or the whole field up to this many racers: a place can change every frame
constexpr size_t kMostReady = 256;  // pictures kept, about (46 KB each; a 10240-racer race has 470 MB of them)
std::mutex g_mutex;
std::condition_variable g_wake, g_composed;
std::unordered_map<uint32_t, std::vector<uint8_t>> g_ready;
// The icons asked for last (IconId), newest first: one per split-screen counter, which ask in turn each
// frame. With only the newest kept, the worker could miss the other players' for good.
std::array<uint32_t, 4> g_wanted{};
bool g_started = false, g_glyphs = false;

// Of the race on screen now, and that one small enough to have all its places composed.
bool WholeField(uint32_t icon) { return IdRacers(icon) <= kWholeField && icon >> kIdBits == g_wanted[0] >> kIdBits; }

void Worker() {
    for (;;) {
        uint32_t icon = 0;
        {
            std::unique_lock lock(g_mutex);
            for (;;) {
                for (uint32_t wanted : g_wanted)
                    if (wanted && !icon && !g_ready.count(wanted)) icon = wanted;
                // Then the places round them, nearest first.
                for (uint32_t wanted : g_wanted) {
                    if (!wanted) continue;
                    const uint32_t place = IdPlace(wanted), last = IdRacers(wanted);
                    for (uint32_t d = 1, around = WholeField(wanted) ? last : kAround; d <= around && !icon; ++d) {
                        if (place + d <= last && !g_ready.count(wanted + d)) icon = wanted + d;
                        else if (place >= kFirstPlace + d && !g_ready.count(wanted - d)) icon = wanted - d;
                    }
                }
                if (icon) break;
                g_wake.wait(lock);
            }
        }
        std::vector<uint8_t> tpl = RankCompose::Tpl(IdPlace(icon), IdRacers(icon), IdShowRacers(icon));
        std::lock_guard lock(g_mutex);
        g_ready[icon] = std::move(tpl);
        g_composed.notify_all();
        // Never a wanted one: the game thread may be copying it.
        if (g_ready.size() > kMostReady) {
            std::erase_if(g_ready, [](const auto& e) {
                if (WholeField(e.first)) return false;
                for (uint32_t wanted : g_wanted)
                    if ((e.first > wanted ? e.first - wanted : wanted - e.first) <= 4 * kAround) return false;
                return true;
            });
        }
    }
}

// Asks for an icon; true once it is composed. Loads the glyphs and starts the worker the first time.
bool Want(uint32_t icon) {
    if (!g_started) {
        g_started = true;
        const auto dir = RuntimeConfigFile::ExecutableDirectory();
        std::vector<uint8_t> bytes;
        if (dir) {
            std::ifstream file(*dir / "rank_icons" / "rank_glyphs.bin", std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        g_glyphs = RankCompose::LoadGlyphs(bytes);
        if (RankGameLook::Ready()) g_glyphs = true;          // (armplayBigRacesRankLook: the game's own pictures, even without the glyph file)
        if (g_glyphs) RT_LOGF("rank-icons", "position icons past 12th are composed from rank_icons/rank_glyphs.bin\n");
        else RT_LOGF("rank-icons", "rank_icons/rank_glyphs.bin missing or invalid: using the overlay counter\n");
        if (g_glyphs) std::thread(Worker).detach();
    }
    if (!g_glyphs) return false;
    std::lock_guard lock(g_mutex);
    if (g_wanted[0] != icon) {
        const auto at = std::find(g_wanted.begin(), g_wanted.end(), icon);
        const bool asked = at != g_wanted.end();
        std::rotate(g_wanted.begin(), asked ? at : g_wanted.end() - 1, asked ? at + 1 : g_wanted.end());
        g_wanted[0] = icon;
        if (!asked) g_wake.notify_one();
    }
    return g_ready.count(icon) != 0;
}

// Waits up to `most` for an icon that Want asked for.
bool WaitFor(uint32_t icon, std::chrono::milliseconds most) {
    std::unique_lock lock(g_mutex);
    return g_glyphs && g_composed.wait_for(lock, most, [&] { return g_ready.count(icon) != 0; });
}

// The picture of the icon asked for last.
const std::vector<uint8_t>& Bytes(uint32_t icon) {
    std::lock_guard lock(g_mutex);
    return g_ready.at(icon);
}
} // namespace composer

// The icon's TPL bytes (nullptr while it is being composed, or without the glyph file).
const std::vector<uint8_t>* IconBytes(uint32_t icon) {
    if (!composer::Want(icon)) return nullptr;
    return &composer::Bytes(icon);
}

uint32_t AllocBuffer(CpuContext* ctx) {
    const uint32_t manager = Memory::Read32(kIconRkSystem + kIconSceneManager);
    const uint32_t scene = manager ? Memory::Read32(manager + 0xC) : 0;
    const uint32_t debug = scene ? Memory::Read32(scene + kIconStructsDebug) : 0;
    const uint32_t heap = debug ? Memory::Read32(debug + kIconRvlHeap) : 0;
    if (heap < 0x80000000u) return 0;
    const CpuContext entry = *ctx;
    ctx->gpr[3] = heap;
    ctx->gpr[4] = kMaxTplBytes;
    ctx->gpr[5] = 32;
    InvokeIndirectCpu(kIconAllocFromExpHeap, ctx);
    const uint32_t tpl = ctx->gpr[3];
    *ctx = entry;
    return tpl >= 0x80000000u ? tpl : 0;
}

// This race's bound copy of the icon's TPL: a buffer that holds it already, else a free one, else
// the one shown longest ago that no counter shows (`shown`: the copies the counters hold now).
uint32_t GuestCopy(CpuContext* ctx, uint32_t icon, const std::array<uint32_t, 4>& shown) {
    const auto now = std::chrono::steady_clock::now();
    for (IconSlot& s : g_slots) {
        if (s.tpl != 0 && s.icon == icon) { s.shown = now; return s.tpl; }
    }
    IconSlot* pick = nullptr;
    for (IconSlot& s : g_slots) {
        if (s.tpl == 0) { pick = &s; break; }
        bool held = false;
        for (uint32_t t : shown) held |= t == s.tpl;
        if (held || now - s.shown < kReuseAfter) continue;
        if (!pick || s.shown < pick->shown) pick = &s;
    }
    if (!pick) return 0;  // every buffer just shown: the overlay digits this once
    if (pick->tpl == 0 && (pick->tpl = AllocBuffer(ctx)) == 0) return 0;
    const uint32_t tpl = pick->tpl;
    const std::vector<uint8_t>* picture = IconBytes(icon);
    if (!picture) return 0;
    const auto& bytes = *picture;
    for (uint32_t i = 0; i < bytes.size(); ++i) Memory::Write8(tpl + i, bytes[i]);
    // Bind as TPLBind does: the game's texture tables hold bound TPLs, whose offsets are pointers.
    // Header: version, image count, descriptor table offset; descriptor: image header, palette
    // header; image header +0x8 data, +0x23 "unpacked".
    const uint32_t descriptors = tpl + Memory::Read32(tpl + 8);
    Memory::Write32(tpl + 8, descriptors);
    const uint32_t header = tpl + Memory::Read32(descriptors);
    Memory::Write32(descriptors, header);
    if (Memory::Read32(descriptors + 4) != 0) Memory::Write32(descriptors + 4, tpl + Memory::Read32(descriptors + 4));
    Memory::Write32(header + 8, tpl + Memory::Read32(header + 8));
    Memory::Write8(header + 0x23, 1);
    GxGuestWrite::NotifyWrite(tpl, uint32_t(bytes.size()));  // a reused buffer: re-read the texture
    pick->wide = float((uint32_t(bytes[0x16]) << 8) | bytes[0x17]) / 180.0f;          // (armplayBigRacesRankWide) its width over the game's 180
    pick->icon = icon;
    pick->shown = now;
    return tpl;
}

} // namespace

// (armplayBigRacesRankWide) tells the picture drawing which textures are drawn wider
extern float (*g_armplayPictureWide)(uint32_t textureData);  // dynamic_aspect.cpp
namespace {
const bool g_wideHooked = [] { g_armplayPictureWide = &WideFor; return true; }();
} // namespace

namespace RankIcons {

bool Available(uint32_t place, uint32_t racers, bool showRacers) {
    return place >= kFirstPlace && place <= kLastPlace && racers <= kLastPlace &&
           IconBytes(IconId(place, racers, showRacers)) != nullptr;
}

namespace {
// CtrlRaceRankNum's three pictures (position_sha, position, position_l_00 in Race_E.szs
// game_image_position.brlyt) are switched by a texture pattern, animation group 0 (eRank), whose
// AnimTransformBasic keeps the 12 textures it applies in a table (+0x14). Past 12th the game
// already holds that animation on its last frame (12th); its table entry 11 is pointed at the
// place's icon instead, so the game's own animation draws it, and put back for 1st..12th.
// (Replacing the panes' textures directly lost to the animation, which re-applies the table.)
constexpr uint32_t kAnimator = 0x98;      // UIAnimator: AnimationGroup* groups (0x44 each)
constexpr uint32_t kAnimations = 0x0;     // AnimationGroup: Animation* (0x10 each)
constexpr uint32_t kTransform = 0x0;      // Animation: AnimTransformBasic*
constexpr uint32_t kTextureTable = 0x14;  // AnimTransformBasic: TPL* per pattern texture
constexpr uint32_t kLastStock = 11;       // the 12th place's entry

// One per local player's counter (split screen: up to 4): its table entry and original TPL, and
// whether Show hid it (no icon for its place).
struct IconCounter {
    uint32_t control = 0, entry = 0, stock = 0;
    bool hidden = false;
    std::chrono::steady_clock::time_point asked{};  // the last frame
};
constexpr uint32_t kControlHidden = 0x80;  // LayoutUIControl: hidden
std::array<IconCounter, 4> g_counters{};
MKW_SAVE_STATE(g_counters);

IconCounter& CounterFor(uint32_t control) {
    for (auto& c : g_counters) if (c.control == control) return c;
    for (auto& c : g_counters) if (c.control == 0) { c.control = control; return c; }
    g_counters[0] = IconCounter{control};
    return g_counters[0];
}

// Past 4096 racers the counter's objects can be above MEM2, in the second extra RAM (memory.h).
bool RankInRam(uint32_t a) { return (a >= 0x80000000u && a < Memory::kMem2CachedEnd) || Memory::IsObjectRam(a); }

uint32_t TableEntry(uint32_t control) {
    const uint32_t groups = Memory::Read32(control + kAnimator);
    if (!RankInRam(groups)) return 0;
    const uint32_t animations = Memory::Read32(groups + kAnimations);
    if (!RankInRam(animations)) return 0;
    const uint32_t transform = Memory::Read32(animations + kTransform);
    if (!RankInRam(transform)) return 0;
    const uint32_t table = Memory::Read32(transform + kTextureTable);
    return RankInRam(table) ? table + kLastStock * 4 : 0;
}
} // namespace

// A new race: its scene heaps hold none of our copies, and its counters are new. Split screen has
// a counter per player, which share the copies (one set per race). Called from Raceinfo's
// constructor: the Raceinfo address alone did not tell races apart, as a restarted scene (the
// course intro, then the race; the next race of a series) builds it at the same address, and the
// last race's buffers, freed with its heaps, were handed to the counter (a TPLBind panic, "invalid
// version number for texture palette", on the position counter).
void NewRace() {
    g_counters.fill(IconCounter{});
    g_slots.fill(IconSlot{});
}

namespace {
// A place without an icon hides the counter; the next place with a picture shows it again (only if
// hidden here). Play-test 09.12: a stage with three unreadable icons (rank030..032.tpl) started on
// one, and the counter stayed hidden for every other place.
bool Shown(IconCounter& counter, bool icon) {
    if (!icon) {
        Memory::Write8(counter.control + kControlHidden, 1);
        counter.hidden = true;
    } else if (counter.hidden) {
        Memory::Write8(counter.control + kControlHidden, 0);
        counter.hidden = false;
    }
    return icon;
}
} // namespace

static bool ShowIcon(CpuContext* ctx, uint32_t control, uint32_t place, uint32_t racers, bool showRacers) {
    IconCounter& counter = CounterFor(control);
    const auto now = std::chrono::steady_clock::now();
    const auto frame = std::chrono::duration_cast<std::chrono::milliseconds>(now - std::exchange(counter.asked, now));
    if (place < kFirstPlace) {
        if (counter.entry) Memory::Write32(counter.entry, counter.stock);
        counter.entry = 0;
        return Shown(counter, true);
    }
    if (place > kLastPlace) return Shown(counter, false);
    // Thousands of racers take a second a frame, and the place is another one each time: the counter would never get to a picture
    // that is ready. So a slow race waits for it, at most half a frame's time.
    const bool slow = frame >= std::chrono::milliseconds(60) && frame < std::chrono::seconds(10);
    if (!Available(place, racers, showRacers) &&
        !(slow && composer::WaitFor(IconId(place, racers, showRacers), std::min(frame / 2, std::chrono::milliseconds(300))))) {
        // Being composed: keep the icon this counter shows until it is ready.
        return Shown(counter, counter.entry != 0 && Memory::Read32(counter.entry) != counter.stock);
    }
    const uint32_t entry = TableEntry(control);
    if (!entry) return Shown(counter, false);
    if (!counter.entry) {
        counter.entry = entry;
        counter.stock = Memory::Read32(entry);
    }
    // The copies the other counters hold (split screen) stay put; this counter's own may be reused.
    std::array<uint32_t, 4> shown{};
    for (size_t i = 0; i < g_counters.size(); ++i) {
        const IconCounter& c = g_counters[i];
        if (&c != &counter && c.entry) shown[i] = Memory::Read32(c.entry);
    }
    const uint32_t tpl = GuestCopy(ctx, IconId(place, racers, showRacers), shown);
    if (!tpl) return Shown(counter, false);
    Memory::Write32(entry, tpl);
    return Shown(counter, true);
}

namespace {
// MKW100_TEST_RANK_ICONS=1: each counter's place every 60 frames, and how often and how long it did not show the right picture.
struct IconWatch { uint32_t frames = 0, late = 0, run = 0, longest = 0, hidden = 0; double longestMs = 0; std::chrono::steady_clock::time_point since{}; };
std::array<IconWatch, 4> g_watch{};

void WatchIcon(size_t index, const IconCounter& counter, uint32_t place, uint32_t racers, bool showRacers) {
    IconWatch& w = g_watch[index];
    const auto now = std::chrono::steady_clock::now();
    bool right = place < kFirstPlace;
    if (!right && counter.entry && !counter.hidden) {
        const uint32_t tpl = Memory::Read32(counter.entry);
        for (const IconSlot& s : g_slots) right |= s.tpl != 0 && s.tpl == tpl && s.icon == IconId(place, racers, showRacers);
    }
    ++w.frames;
    w.hidden += counter.hidden;
    if (right) {
        w.run = 0;
    } else {
        if (w.run++ == 0) w.since = now;
        ++w.late;
        const double ms = std::chrono::duration<double, std::milli>(now - w.since).count();
        if (w.run > w.longest) { w.longest = w.run; w.longestMs = ms; }
    }
    const uint32_t info = Memory::Read32(::GuestRegion::Translate(0x809BD730u)), frame = info ? Memory::Read32(info + 0x20) : 0;
    if (w.frames % 60 == 0) {
        RT_LOGF("rank-icons", "counter %zu frame %u: place %u of %u, %s; %u of %u frames late, longest %u (%.0f ms), hidden %u\n", index, frame,
                place, racers, right ? "right" : "late", w.late, w.frames, w.longest, w.longestMs, w.hidden);
    }
}
} // namespace

bool Show(CpuContext* ctx, uint32_t control, uint32_t place, uint32_t racers, bool showRacers) {
    const bool icon = ShowIcon(ctx, control, place, racers, showRacers);
    static const bool watch = std::getenv("MKW100_TEST_RANK_ICONS") != nullptr;
    if (watch) {
        const IconCounter& counter = CounterFor(control);
        WatchIcon(size_t(&counter - g_counters.data()), counter, place, racers, showRacers);
    }
    return icon;
}

} // namespace RankIcons
