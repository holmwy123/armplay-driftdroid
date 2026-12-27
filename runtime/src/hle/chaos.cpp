// mkw100: chaos options (chaos.h). The ideas are from the Mario Kart Wii modding community (docs/mkw100/race-studio.md names them);
// the code is our own.
//
//  - Speed: cc200.cpp's hooks with another factor. 50, 100 and 150cc are the game's own 0.8, 0.9 and 1.0, 200cc is Pulsar's 1.5,
//    and from there it grows with the square root: 9999cc is 10.6 times 150cc.
//  - Gravity: the game sets a kart's to -1.3 each frame, right before Kart::Status::UpdateFromInput, and gives the same to the
//    wheels; both are wrapped in cc200.cpp.
//  - Size: Kart::Movement::UpdateScale (0x8058160C) makes a kart's scale and the size it is hit with from +0x160 (1.0) and the
//    scale of its animation (lightning, mega). Here +0x160 has another value while it runs.
//  - Explosions of Bob-ombs and blue shells: the item object grows to its full size (and with it what it hits), its fireball is a model
//    with a scale of its own, and a third size tells the game which karts to look at. All three are changed.
//  - Blue shells: racers behind the leaders get one, and use it like any other.
//  - Weight and the rest: the kart's stats after Kart::ComputeStats (cc200.cpp).

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "hle/chaos.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/knockout.h"
#include "hle/netplay.h"
#include "hle/race_moments.h"
#include "hle/tv_camera.h"
#include "kart_workers.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

const std::array<Chaos::Entry, Chaos::kOptions> Chaos::kEntries{{
    {"cc", 0, 9999, 0, "Engine class (cc)", "0: the game's own. 200 is 1.5 times 150cc, 1000 is 3.4 times, 9999 is 10.6 times. Karts can go through walls from about 400."},
    {"gravity", 5, 1000, 100, "Gravity %", "Low: long, high jumps."},
    {"size", 5, 1000, 100, "Size of the karts %", "50 is about as small as after lightning, at full speed: big fields jam much less."},
    {"my_size", 0, 1000, 0, "Size of your kart %", "0: like the others."},
    {"size_mix", 0, 1, 0, "Every kart another size", "From half to twice the size above."},
    {"size_wave", 0, 60, 0, "Karts grow and shrink, seconds", "0: they do not."},
    {"bullet_size", 0, 1000, 0, "Size of Bullet Bills %", "0: as big as the kart. What it hits goes by it too."},
    {"weight", 1, 1000, 100, "Weight %", "How hard karts push each other. Everybody gets it, so the light ones stay the light ones."},
    {"my_weight", 0, 1000, 0, "Weight of your kart %", "0: like the others. Low: everybody pushes you around."},
    {"handling", 10, 500, 100, "Handling %", ""},
    {"acceleration", 5, 1000, 100, "Acceleration %", ""},
    {"grip", 5, 200, 100, "Grip in turns %", "Low: like on ice."},
    {"off_road", 0, 1, 1, "Off-road slows karts down", ""},
    {"item", -2, 0x12, -1, "Items from item boxes", ""},
    {"everyone", 0, 3, 0, "Everybody starts with", ""},
    {"everyone_again", 0, 120, 0, "And again every, seconds", "0: only at the start."},
    {"random_hits", 0, 1, 0, "Every hit does something else", "A banana can squash you, a shell can send you flying."},
    {"go", 0, 1, 0, "You never stop accelerating", ""},
    {"items_every", 0, 600, 0, "An item for everybody, every, seconds", "As from an item box, for all with empty hands. 0: only from item boxes."},
    {"item_rain", 0, 60, 0, "Item rain, items a second", "They fall around you."},
    {"lightning", 0, 600, 0, "Lightning for everybody, every, seconds", "The racer in last place sends it, or the one before you if that is you. 0: only from item boxes."},
    {"lightning_length", 10, 2000, 100, "Lightning lasts %", "How long everybody stays small. From item boxes too; thunder clouds stay as they are."},
    {"explosions", 10, 2000, 100, "Size of explosions %", "Bob-ombs and blue shells: the fireball and what it hits."},
    {"blue_shells", 0, 300, 0, "Blue shells a minute", "Racers further back get them, on top of what the item boxes give."},
    {"bombs_every", 0, 600, 0, "Bob-ombs for other racers every, seconds", "For some of those with empty hands, others each time. 0: only from item boxes."},
    {"bombs_racers", 1, 100, 10, "... for how many of them %", ""},
    {"extra_boxes", 0, 20, 0, "Extra rows of item boxes a lap", "Five boxes across the road each."},
    {"box_rain", 0, 10, 0, "Item box rain, boxes a second", "They fall around you and stay on the road for 12 seconds."},
    {"knockout", 0, 600, 0, "Knockout every, seconds", "The racers at the back go out until one is left. Set enough laps: whoever finishes them ends the race. 0: no knockout."},
    {"knockout_racers", 0, 5000, 0, "Racers out at a time", "0: a tenth of the field, which makes ten rounds."},
    {"knockout_me", 0, 1, 1, "You can be knocked out", "Off: you stay in until the last knockout, which ends the race."},
}};

namespace {

constexpr uint32_t kChaosSettings = 0x20 + 0xB48;   // Racedata: the race's settings
const uint32_t kChaosRaceinfo = ::GuestRegion::Translate(0x809BD730u);// Raceinfo*: frames +0x20, stage +0x28
const uint32_t kChaosItemManager = ::GuestRegion::Translate(0x809C3618u);// Item::Manager*: Item::Player array +0x14
const uint32_t kChaosNet = ::GuestRegion::Translate(0x809C20D8u);
const uint32_t kChaosKartManager = ::GuestRegion::Translate(0x809C18F8u);// Kart::Manager*: array of karts +0x20
const uint32_t kChaosCameraManager = ::GuestRegion::Translate(0x809C19B8u);// RaceCameraMgr*: array of cameras +0x14, one for each local player
constexpr uint32_t kChaosItemPlayerSize = 0x248;
const uint32_t kChaosCreateItem = ::GuestRegion::Translate(0x80799FBCu);// Item::Manager::CreateItemDirect(object, position, direction, racer)
const uint32_t kChaosRacedata = ::GuestRegion::Translate(0x809BD728u);
const uint32_t kChaosThunder = ::GuestRegion::Translate(0x807B7C20u);// Item::ObjThunder::ApplyToPlayers(racer who used it)
const uint32_t kChaosSetItem = ::GuestRegion::Translate(0x807BC940u);// Item::PlayerInventory::SetItem(inventory, item, 0)
const uint32_t kChaosDecideItem = ::GuestRegion::Translate(0x80798C38u);// Item::Player::DecideItem(player, box set of a human, of a computer, 0): what a box calls
constexpr uint32_t kChaosBlueShell = 7, kChaosBobomb = 6, kChaosNoItem = 0x14;  // by item, not by object
const uint32_t kChaosStar = ::GuestRegion::Translate(0x80798684u), kChaosMega = ::GuestRegion::Translate(0x807986B4u), kChaosBullet = ::GuestRegion::Translate(0x807986E4u);          // (armplayBigRacesRegions)

constexpr std::array<const char*, 19> kChaosItems{{"Green Shell", "Red Shell", "Banana", "Fake Item Box", "Mushroom", "Triple Mushrooms",
    "Bob-omb", "Spiny Shell", "Lightning", "Star", "Golden Mushroom", "Mega Mushroom", "Blooper", "POW Block", "Thunder Cloud",
    "Bullet Bill", "Triple Green Shells", "Triple Red Shells", "Triple Bananas"}};

// By F10 and Config.toml; and --chaos for this run, which wins.
std::array<std::atomic<int>, Chaos::kOptions>& Settings() {
    static std::array<std::atomic<int>, Chaos::kOptions> values;
    static const bool loaded = [] {
        const RuntimeUserConfig& config = RuntimeConfigFile::Get();
        for (uint32_t i = 0; i < Chaos::kOptions; ++i) {
            const Chaos::Entry& e = Chaos::kEntries[i];
            const auto it = config.chaos.find(e.key);
            values[i] = it == config.chaos.end() ? e.normal : std::clamp(it->second, e.low, e.high);
        }
        return true;
    }();
    (void)loaded;
    return values;
}
std::array<int, Chaos::kOptions> g_chaosRun{};
std::array<bool, Chaos::kOptions> g_chaosRunSet{};

std::array<int, Chaos::kOptions> g_chaos{};  // of the race that runs
bool g_chaosOn = false;                      // one of them is not normal
uint32_t g_chaosFrame = 0, g_chaosEffect = 0, g_chaosStrike = 0, g_chaosFirst = 0, g_chaosCount = 0;
uint32_t g_chaosRandom = 0x2545F491, g_chaosBombs = 0;  // Bob-ombs handed out in this wave
double g_chaosRainDue = 0, g_chaosShellsDue = 0;
MKW_SAVE_STATE(g_chaos, g_chaosOn, g_chaosFrame, g_chaosEffect, g_chaosStrike, g_chaosFirst, g_chaosCount, g_chaosRandom, g_chaosBombs,
               g_chaosRainDue, g_chaosShellsDue);

uint32_t ChaosRandom() {
    g_chaosRandom ^= g_chaosRandom << 13;
    g_chaosRandom ^= g_chaosRandom >> 17;
    g_chaosRandom ^= g_chaosRandom << 5;
    return g_chaosRandom;
}
float ChaosBetween(float low, float high) { return low + (high - low) * float(ChaosRandom() >> 8) / float(1u << 24); }

bool ChaosIs(Chaos::Option option) { return g_chaosOn && g_chaos[option] != Chaos::kEntries[option].normal; }

int ChaosSetting(uint32_t option) { return g_chaosRunSet[option] ? g_chaosRun[option] : Settings()[option].load(); }

float ChaosSize(uint32_t racer) {
    float size = float(g_chaos[Chaos::kSize]) / 100.0f;
    if (racer == 0 && g_chaos[Chaos::kMySize] != 0) size = float(g_chaos[Chaos::kMySize]) / 100.0f;
    if (g_chaos[Chaos::kSizeMix] != 0) size *= std::exp2(float((racer * 2654435761u) >> 16) / 32768.0f - 1.0f);
    if (const int wave = g_chaos[Chaos::kSizeWave]; wave != 0) {
        const float turn = float(g_chaosFrame % uint32_t(wave * 60)) / float(wave * 60);
        size *= std::exp2(std::sin(turn * 6.2831853f));
    }
    return size;
}

bool ChaosSized() { return g_chaosOn && (ChaosIs(Chaos::kSize) || ChaosIs(Chaos::kMySize) || ChaosIs(Chaos::kSizeMix) || ChaosIs(Chaos::kSizeWave) || ChaosIs(Chaos::kBulletSize)); }
// The size of a kart now, by its pointers (Kart::Link +0x0): a Bullet Bill can have one of its own.
float ChaosBulletSize(uint32_t racer) { return ChaosIs(Chaos::kBulletSize) ? float(g_chaos[Chaos::kBulletSize]) / 100.0f : ChaosSize(racer); }
float ChaosSizeNow(uint32_t parts) {
    const uint32_t racer = WideBytes::Read(Memory::Read32(parts) + 0x10);
    return (Memory::Read32(Memory::Read32(parts + 4) + 0xC) & 0x08000000u) != 0 ? ChaosBulletSize(racer) : ChaosSize(racer);
}

void ChaosCall(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0, uint32_t r6 = 0, uint32_t r7 = 0) {
    ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[6] = r6; ctx->gpr[7] = r7;
    InvokeIndirectCpu(function, ctx);
}

// Lightning, as from the item: everybody but the racer who sends it, with the flash and the sound. The game keeps stars and the
// like out of it, and those in front stay small for longer.
void ChaosStrike(CpuContext* ctx, uint32_t raceinfo) {
    const uint32_t racedata = Memory::Read32(kChaosRacedata), players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(racedata) || !Memory::IsObjectRam(players)) return;
    const uint32_t count = WideBytes::Read(racedata + 0x24);
    uint32_t sender = 0, last = 0;
    for (uint32_t i = 1; i < count; ++i) {
        const uint32_t player = Memory::Read32(players + 4 * i);
        const uint32_t place = Memory::IsObjectRam(player) ? WideBytes::Read(player + 0x20) : 0;
        if (place > last && !Knockout::Out(i)) { last = place; sender = i; }
    }
    if (sender == 0) return;
    RT_LOGF("chaos", "race frame %u: lightning from racer %u in place %u\n", g_chaosFrame, sender, last);
    const CpuContext saved = *ctx;
    ChaosCall(ctx, kChaosThunder, sender);
    *ctx = saved;
    RaceMoments::Lightning();
}

// A blue shell for a computer racer with empty hands who is not among the first quarter. False: found nobody this time.
bool ChaosBlueShell(CpuContext* ctx, uint32_t manager, uint32_t raceinfo) {
    const uint32_t racedata = Memory::Read32(kChaosRacedata), players = Memory::Read32(raceinfo + 0xC), items = Memory::Read32(manager + 0x14);
    if (!Memory::IsObjectRam(racedata) || !Memory::IsObjectRam(players) || !Memory::IsObjectRam(items)) return false;
    const uint32_t count = WideBytes::Read(racedata + 0x24);
    for (uint32_t tries = 0; count > 1 && tries < 24; ++tries) {
        const uint32_t racer = 1 + ChaosRandom() % (count - 1), player = Memory::Read32(players + 4 * racer), item = items + racer * kChaosItemPlayerSize;
        if (!Memory::IsObjectRam(player) || Knockout::Out(racer) || (Memory::Read32(player + 0x38) & 2) != 0) continue;  // out, or over the line
        if (WideBytes::Read(player + 0x20) <= std::max<uint32_t>(count / 4, 1)) continue;
        if (Memory::Read32(item + 0x58) != 0 || Memory::Read32(item + 0x8C) != kChaosNoItem) continue;  // the slot spins, or holds something
        const CpuContext saved = *ctx;
        ChaosCall(ctx, kChaosSetItem, item + 0x88, kChaosBlueShell);
        *ctx = saved;
        return true;
    }
    return false;
}

// One item over the kart of the player, to fall down in front of it or beside it.
void ChaosRain(CpuContext* ctx, uint32_t manager, uint32_t player) {
    struct Drop { uint32_t object, share; };  // Item::ItemObjId, share of 100
    constexpr std::array<Drop, 11> kDrops{{{3, 20}, {2, 17}, {0, 12}, {8, 10}, {4, 10}, {1, 9}, {7, 9}, {9, 5}, {12, 4}, {13, 2}, {5, 2}}};
    uint32_t pick = ChaosRandom() % 100, object = 3;
    for (const Drop& drop : kDrops) {
        if (pick < drop.share) { object = drop.object; break; }
        pick -= drop.share;
    }
    const uint32_t pointers = Memory::Read32(player);
    const uint32_t body = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 8) : 0;
    const uint32_t holder = Memory::IsObjectRam(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = Memory::IsObjectRam(holder) ? Memory::Read32(holder + 4) : 0;
    if (!Memory::IsObjectRam(physics)) return;
    const float fx = Memory::ReadFloat32(holder + 0x9C + 0x08), fz = Memory::ReadFloat32(holder + 0x9C + 0x28);  // forward
    const float ahead = ChaosBetween(1000, 9000), aside = ChaosBetween(-3500, 3500);
    const CpuContext saved = *ctx;
    ctx->gpr[1] -= 0x40;
    const uint32_t position = ctx->gpr[1] + 0x10, direction = ctx->gpr[1] + 0x20;
    Memory::WriteFloat32(position, Memory::ReadFloat32(physics + 0x68) + fx * ahead + fz * aside);
    Memory::WriteFloat32(position + 4, Memory::ReadFloat32(physics + 0x6C) + 1800.0f);
    Memory::WriteFloat32(position + 8, Memory::ReadFloat32(physics + 0x70) + fz * ahead - fx * aside);
    Memory::WriteFloat32(direction, fx);
    Memory::WriteFloat32(direction + 4, 0.0f);
    Memory::WriteFloat32(direction + 8, fz);
    ChaosCall(ctx, kChaosCreateItem, manager, object, position, direction, 0);
    *ctx = saved;
}

} // namespace

void Chaos::OnInitRace(uint32_t racedata) {
    Knockout::NewRace();
    g_chaosOn = false;
    g_chaosFrame = g_chaosEffect = g_chaosStrike = g_chaosFirst = g_chaosCount = 0;
    g_chaosRainDue = g_chaosShellsDue = 0;
    g_chaosRandom = 0x2545F491;
    g_chaosBombs = 0;
    if (racedata == 0 || Netplay::Active()) return;
    const uint32_t net = Memory::Read32(kChaosNet);
    if (net != 0 && Memory::Read32(net + 0xE8) != 0) return;
    const uint32_t mode = Memory::Read32(racedata + kChaosSettings + 0x8);
    if (mode > 1 && mode != 3) return;  // Grand Prix, VS and battle; not time trials
    std::string text;
    for (uint32_t i = 0; i < kOptions; ++i) {
        g_chaos[i] = std::clamp(ChaosSetting(i), kEntries[i].low, kEntries[i].high);
        if (g_chaos[i] == kEntries[i].normal) continue;
        g_chaosOn = true;
        text += std::string(text.empty() ? "" : ", ") + kEntries[i].key + " " + std::to_string(g_chaos[i]);
    }
    if (g_chaosOn) RT_LOGF("chaos", "this race: %s\n", text.c_str());
}

int Chaos::Value(Option option) { return g_chaosOn ? g_chaos[option] : kEntries[option].normal; }

int Chaos::Cc() { return ChaosIs(kCc) ? g_chaos[kCc] : 0; }

float Chaos::SpeedFactor(int cc) {
    if (cc >= 200) return 1.5f * std::sqrt(float(cc) / 200.0f);
    if (cc >= 150) return 1.0f + 0.5f * float(cc - 150) / 50.0f;
    return std::max(0.7f + 0.1f * float(cc) / 50.0f, 0.05f);  // 50: 0.8, 100: 0.9
}

float Chaos::FieldSize() { return g_chaosOn ? float(g_chaos[kSize]) / 100.0f * (g_chaos[kSizeMix] != 0 ? 2.0f : 1.0f) : 1.0f; }

float Chaos::RacerSize(uint32_t racer) { return g_chaosOn ? ChaosSize(racer) : 1.0f; }
float Chaos::OwnSize() { return g_chaosOn ? ChaosSize(0) : 1.0f; }  // the size wave is at its middle until GO

float Chaos::Gravity() { return ChaosIs(kGravity) ? float(g_chaos[kGravity]) / 100.0f : 1.0f; }

void Chaos::Stats(uint32_t stats, uint32_t racer) {
    if (!g_chaosOn) return;
    const auto scale = [&](uint32_t offset, Option option) {
        if (ChaosIs(option)) Memory::WriteFloat32(stats + offset, Memory::ReadFloat32(stats + offset) * float(g_chaos[option]) / 100.0f);
    };
    if (racer != 0 || !ChaosIs(kMyWeight)) scale(0x10, kWeight);
    else Memory::WriteFloat32(stats + 0x10, Memory::ReadFloat32(stats + 0x10) * float(g_chaos[kMyWeight]) / 100.0f);
    scale(0x1C, kHandling);
    for (uint32_t i = 0; i < 4; ++i) scale(0x24 + 4 * i, kAcceleration);
    for (uint32_t i = 0; i < 32; ++i) {  // by the kind of road: speed at +0x70, turning at +0xF0
        scale(0xF0 + 4 * i, kGrip);
        const uint32_t speed = stats + 0x70 + 4 * i;
        if (ChaosIs(kOffRoad) && Memory::ReadFloat32(speed) < 1.0f) Memory::WriteFloat32(speed, 1.0f);
    }
}

uint32_t Chaos::ItemFor(uint32_t item) {
    if (!ChaosIs(kItem)) return item;
    const int choice = g_chaos[kItem];
    return choice == -2 ? ChaosRandom() % uint32_t(kChaosItems.size()) : choice < int(kChaosItems.size()) ? uint32_t(choice) : item;
}

// The game keeps it in 16 bits with a sign (Kart::Movement +0x18C) and takes the longer one if a kart is small already.
uint32_t Chaos::LightningFrames(uint32_t usual) {
    return ChaosIs(kLightningLength) ? std::clamp<uint32_t>(usual * uint32_t(g_chaos[kLightningLength]) / 100, 1, 0x7FFF) : usual;
}

int Chaos::OnlyItem() {
    return ChaosIs(kItem) && g_chaos[kItem] >= 0 && g_chaos[kItem] < int(kChaosItems.size()) ? g_chaos[kItem] : -1;
}

// Each is on its way for up to about 20 seconds. With more than there is room for, the oldest one goes.
uint32_t Chaos::BlueShellsAtOnce() { return ChaosIs(kBlueShells) ? 4 + uint32_t(g_chaos[kBlueShells]) / 3 : 0; }

uint32_t Chaos::BombsAtOnce(uint32_t racers) { return ChaosIs(kBombsEvery) ? std::min<uint32_t>((racers * uint32_t(g_chaos[kBombsRacers]) + 99) / 100, 255) : 0; }

bool Chaos::AlwaysAccelerate() { return ChaosIs(kGo); }

void Chaos::RacerFrame(CpuContext* ctx, uint32_t player) {
    if (!g_chaosOn) return;
    const uint32_t raceinfo = Memory::Read32(kChaosRaceinfo);
    const uint32_t manager = Memory::Read32(kChaosItemManager);
    if (!Memory::IsObjectRam(raceinfo) || !Memory::IsObjectRam(manager)) return;
    if (Memory::Read32(raceinfo + 0x28) != 2) return;
    const uint32_t racer = (player - Memory::Read32(manager + 0x14)) / kChaosItemPlayerSize;
    const uint32_t frame = Memory::Read32(raceinfo + 0x20);
    if (racer == 0 && frame != g_chaosFrame) {
        const bool first = g_chaosFrame == 0;
        g_chaosFrame = frame;
        const uint32_t again = uint32_t(g_chaos[kEveryoneAgain]) * 60;
        if (first) {
            g_chaosEffect = g_chaosStrike = g_chaosFirst = frame;
            const uint32_t racedata = Memory::Read32(kChaosRacedata);
            g_chaosCount = Memory::IsObjectRam(racedata) ? WideBytes::Read(racedata + 0x24) : 0;
        }
        else if (again != 0 && frame >= g_chaosEffect + again) g_chaosEffect = frame;
        if (ChaosIs(kLightning) && frame >= g_chaosStrike + uint32_t(g_chaos[kLightning]) * 60) {
            g_chaosStrike = frame;
            ChaosStrike(ctx, raceinfo);
        }
        if (g_chaosBombs != 0 && (frame - g_chaosFirst) % (uint32_t(g_chaos[kBombsEvery]) * 60) == 0) {  // those of the wave before
            RT_LOGF("chaos", "race frame %u: %u Bob-ombs handed out\n", frame, g_chaosBombs);
            g_chaosBombs = 0;
        }
        if (ChaosIs(kBlueShells)) {
            g_chaosShellsDue += double(g_chaos[kBlueShells]) / 3600.0;
            while (g_chaosShellsDue >= 1) {
                g_chaosShellsDue -= 1;
                if (!ChaosBlueShell(ctx, manager, raceinfo)) break;
            }
        }
        if (ChaosIs(kRain)) {
            g_chaosRainDue += double(g_chaos[kRain]) / 60.0;
            for (; g_chaosRainDue >= 1; g_chaosRainDue -= 1) ChaosRain(ctx, manager, player);
        }
    }
    // The box's own function: the roulette with the odds of the place, and nothing for those who hold an item, spin for one or are over
    // the line. Each roulette looks at every kart, so a big field gets them within a second and not all in one frame.
    if (ChaosIs(kItemsEvery)) {
        const uint32_t period = uint32_t(g_chaos[kItemsEvery]) * 60, turn = racer % std::clamp<uint32_t>(g_chaosCount / 64, 1, 60);
        const uint32_t since = g_chaosFrame - g_chaosFirst;
        if (since >= period + turn && (since - turn) % period == 0 && !Knockout::Out(racer)) {
            if (racer == 0) RT_LOGF("chaos", "race frame %u: an item for everybody\n", g_chaosFrame);
            const CpuContext saved = *ctx;
            ChaosCall(ctx, kChaosDecideItem, player);
            *ctx = saved;
        }
    }
    // Bob-ombs straight into the hands of some of the others, over one second. Nothing for those who hold an item or spin for one.
    if (ChaosIs(kBombsEvery) && racer != 0) {
        const uint32_t period = uint32_t(g_chaos[kBombsEvery]) * 60, turn = racer % 60, since = g_chaosFrame - g_chaosFirst;
        if (since >= period + turn && (since - turn) % period == 0) {
            uint32_t pick = (racer + 1) * 2654435761u ^ ((since - turn) / period) * 0x9E3779B1u;
            pick = (pick ^ (pick >> 15)) * 0x85EBCA6Bu;
            const uint32_t players = Memory::Read32(raceinfo + 0xC), state = Memory::IsObjectRam(players) ? Memory::Read32(players + 4 * racer) : 0;
            if ((pick >> 16) % 100 < uint32_t(g_chaos[kBombsRacers]) && Memory::IsObjectRam(state) && (Memory::Read32(state + 0x38) & 2) == 0 && !Knockout::Out(racer) &&
                Memory::Read32(player + 0x58) == 0 && Memory::Read32(player + 0x8C) == kChaosNoItem) {
                const CpuContext saved = *ctx;
                ChaosCall(ctx, kChaosSetItem, player + 0x88, kChaosBobomb);
                *ctx = saved;
                ++g_chaosBombs;
            }
        }
    }
    if (!ChaosIs(kEveryone) || g_chaosEffect != g_chaosFrame || Knockout::Out(racer)) return;
    const CpuContext saved = *ctx;
    ChaosCall(ctx, g_chaos[kEveryone] == 1 ? kChaosStar : g_chaos[kEveryone] == 2 ? kChaosMega : kChaosBullet, player);
    *ctx = saved;
}

// Kart::Movement::UpdateScale(this)
extern "C" void Chaos_UpdateScale_8058160c(CpuContext* ctx) {
    const uint32_t movement = ctx->gpr[3];
    if (!ChaosSized()) {
        MKW_GUEST_NEXT(8058160C)(ctx);
        return;
    }
    const float own = Memory::ReadFloat32(movement + 0x160);
    Memory::WriteFloat32(movement + 0x160, own * ChaosSizeNow(Memory::Read32(movement)));
    MKW_GUEST_NEXT(8058160C)(ctx);
    Memory::WriteFloat32(movement + 0x160, own);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058160C, Chaos_UpdateScale_8058160c, "Chaos_UpdateScale_8058160c");

// Kart::Killer::Init(this), each frame: puts the Bullet Bill (+0x34) and its shadow (+0x38) where the kart is, a little above its
// middle. The game shows them in the usual size whatever the kart has. A ModelDirector has the matrix of its two models at
// ScnObj +0xC and their size at +0xDC.
extern "C" void Chaos_BulletModel_8059be8c(CpuContext* ctx) {
    const uint32_t killer = ctx->gpr[3];
    MKW_GUEST_NEXT(8059BE8C)(ctx);
    if (!ChaosSized()) return;
    const uint32_t shown = Memory::Read32(Memory::Read32(killer + 0x34) + 4);
    if ((shown & 0x00200000u) == 0 || (shown & 0x04000000u) == 0) return;  // as the game: not on screen, the matrix is an old one
    const uint32_t parts = Memory::Read32(killer), body = Memory::Read32(parts + 8);
    const uint32_t middle = Memory::Read32(Memory::Read32(body + 0x90) + 4) + 0x68;
    const float size = ChaosBulletSize(WideBytes::Read(Memory::Read32(parts) + 0x10));
    for (const uint32_t director : {Memory::Read32(killer + 0x34), Memory::Read32(killer + 0x38)}) {
        for (const uint32_t holder : {0x14u, 0x18u}) {
            const uint32_t object = Memory::Read32(Memory::Read32(director + holder));
            if (object == 0) continue;
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t at = object + 0xC + 16 * i + 12;
                const float kart = Memory::ReadFloat32(middle + 4 * i);
                Memory::WriteFloat32(at, kart + (Memory::ReadFloat32(at) - kart) * size);
                Memory::WriteFloat32(object + 0xDC + 4 * i, size);
            }
        }
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8059BE8C, Chaos_BulletModel_8059be8c, "Chaos_BulletModel_8059be8c");

// A kart that Lakitu puts back: Kart::Movement::Reset sets its size (+0x164) to the usual one, and Movement::Update leaves out
// UpdateScale for as long as he holds it (status +0xC, bit 0x2000). knockout.cpp calls this after each kart's update.
void ChaosHeldSize(uint32_t kart) {
    if (!g_chaosOn || !(ChaosIs(Chaos::kSize) || ChaosIs(Chaos::kMySize) || ChaosIs(Chaos::kSizeMix) || ChaosIs(Chaos::kSizeWave))) return;
    const uint32_t parts = Memory::Read32(kart), movement = Memory::Read32(parts + 0x28);
    if ((Memory::Read32(Memory::Read32(parts + 4) + 0xC) & 0x2000) == 0) return;
    const float size = ChaosSize(WideBytes::Read(Memory::Read32(parts) + 0x10));
    for (uint32_t i = 0; i < 3; ++i) Memory::WriteFloat32(movement + 0x164 + 4 * i, size);
}

// EGG::LookAtCamera::DoUpdateMatrix(this): the view from position (+0x64) and target (+0x70). The race camera of the player keeps
// the distance of a kart of the usual size, which a giant fills the screen with. Position and target move away from the kart in
// proportion, or closer to a small one (by the square root: it should look small). Put back afterwards, as the camera works from
// them in the next frame.
extern "C" void Chaos_CameraMatrix_80214770(CpuContext* ctx) {
    const uint32_t camera = ctx->gpr[3];
    if (TvCamera::Place(camera)) {  // behind another kart: tv_camera.cpp knows the size of that one
        MKW_GUEST_NEXT(80214770)(ctx);
        return;
    }
    const bool sized = ChaosSized();
    const uint32_t manager = sized ? Memory::Read32(kChaosCameraManager) : 0;
    const uint32_t raceinfo = manager != 0 ? Memory::Read32(kChaosRaceinfo) : 0;
    const uint32_t cameras = manager != 0 && raceinfo != 0 ? Memory::Read32(manager + 0x14) : 0;
    const uint32_t stage = cameras != 0 ? Memory::Read32(raceinfo + 0x28) : 0;
    const uint32_t karts = Memory::Read32(kChaosKartManager);
    if (cameras == 0 || Memory::Read32(cameras) != camera || !Memory::IsObjectRam(karts)) {
        MKW_GUEST_NEXT(80214770)(ctx);
        return;
    }
    const uint32_t kart = Memory::Read32(Memory::Read32(karts + 0x20));
    const uint32_t body = Memory::Read32(Memory::Read32(kart) + 8);
    const uint32_t physics = Memory::Read32(Memory::Read32(body + 0x90) + 4) + 0x68;
    static float size = 1.0f;  // to a Bullet Bill of another size and back over some frames, not at once
    MKW_SAVE_STATE_OWN(size);
    const float now = ChaosSizeNow(Memory::Read32(kart));
    size = stage < 2 || now == ChaosSize(0) && std::abs(size - now) < 0.02f * now ? now : size + (now - size) * 0.15f;
    const float factor = size > 1.0f ? size : std::sqrt(size);
    std::array<float, 6> usual{};
    float away = 0;
    for (uint32_t i = 0; i < 6; ++i) usual[i] = Memory::ReadFloat32(camera + 0x64 + 4 * i);
    for (uint32_t i = 0; i < 3; ++i) away += (usual[i] - Memory::ReadFloat32(physics + 4 * i)) * (usual[i] - Memory::ReadFloat32(physics + 4 * i));
    if (away < 3000.0f * 3000.0f) {  // behind the kart, not on a flight over the course
        for (uint32_t i = 0; i < 6; ++i) {
            const float at = Memory::ReadFloat32(physics + 4 * (i % 3));
            Memory::WriteFloat32(camera + 0x64 + 4 * i, at + (usual[i] - at) * factor);
        }
    }
    MKW_GUEST_NEXT(80214770)(ctx);
    for (uint32_t i = 0; i < 6; ++i) Memory::WriteFloat32(camera + 0x64 + 4 * i, usual[i]);
}
REGISTER_NATIVE_WRAPPER_AS(0x80214770, Chaos_CameraMatrix_80214770, "Chaos_CameraMatrix_80214770");

// Explosions. Item::ObjBomb (object 9) explodes in its state 2, Item::ObjKouraTogezo (5, the blue shell) in its state 6. Each frame of it
// calls 0x8079ED1C(object, full size f1, a frame's growth f2), and the radius the object hits with follows from its size (0x8079ED4C).
extern "C" void Chaos_ItemGrow_8079ed1c(CpuContext* ctx) {
    if (ChaosIs(Chaos::kExplosions)) {
        const uint32_t object = ctx->gpr[3], kind = Memory::Read32(object + 0x4);
        if ((kind == 9 && Memory::Read16(object + 0x1A8) == 2) || (kind == 5 && Memory::Read16(object + 0x2C0) == 6)) {
            const double factor = double(g_chaos[Chaos::kExplosions]) / 100.0;
            ctx->fpr[1].d *= factor;
            ctx->fpr[2].d *= factor;
        }
    }
    MKW_GUEST_NEXT(8079ED1C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079ED1C, Chaos_ItemGrow_8079ed1c, "Chaos_ItemGrow_8079ed1c");

namespace {
// The start of that state has set the size of the fireball's model (EGG vector of three times `usual`) and how far to look for karts
// (Entity::Resize: +4 the radius, +8 with a margin).
void ChaosExplosion(CpuContext* ctx, uint32_t object, uint32_t fireball, uint32_t usual) {
    if (!ChaosIs(Chaos::kExplosions) || !Memory::IsObjectRam(object)) return;
    const float factor = float(g_chaos[Chaos::kExplosions]) / 100.0f;
    if (const uint32_t entity = Memory::Read32(object + 0xB0); Memory::IsObjectRam(entity)) {
        const float radius = Memory::ReadFloat32(entity + 0x4), margin = Memory::ReadFloat32(entity + 0x8) - radius;
        Memory::WriteFloat32(entity + 0x4, radius * factor);
        Memory::WriteFloat32(entity + 0x8, radius * factor + margin);
    }
    const uint32_t model = Memory::Read32(object + fireball);
    if (!Memory::IsObjectRam(model)) return;
    const CpuContext saved = *ctx;
    ctx->gpr[1] -= 0x30;
    const uint32_t scale = ctx->gpr[1] + 0x10;
    for (uint32_t i = 0; i < 3; ++i) Memory::WriteFloat32(scale + 4 * i, Memory::ReadFloat32(usual) * factor);
    ChaosCall(ctx, Memory::Read32(Memory::Read32(model) + 0x14), model, scale);  // ModelDirector::SetScale
    *ctx = saved;
}
} // namespace

extern "C" void Chaos_BombExplodes_807a45e0(CpuContext* ctx) {
    const uint32_t object = ctx->gpr[3];
    MKW_GUEST_NEXT(807A45E0)(ctx);
    ChaosExplosion(ctx, object, 0x1D4, ::GuestRegion::Translate(0x808A5500u));
}
REGISTER_NATIVE_WRAPPER_AS(0x807A45E0, Chaos_BombExplodes_807a45e0, "Chaos_BombExplodes_807a45e0");

extern "C" void Chaos_BlueShellExplodes_807ae180(CpuContext* ctx) {
    const uint32_t object = ctx->gpr[3];
    MKW_GUEST_NEXT(807AE180)(ctx);
    ChaosExplosion(ctx, object, 0x330, ::GuestRegion::Translate(0x808A5C90u));
}
REGISTER_NATIVE_WRAPPER_AS(0x807AE180, Chaos_BlueShellExplodes_807ae180, "Chaos_BlueShellExplodes_807ae180");

// Kart::Movement::ApplyShockEffect(this, frames, a cloud's, a cloud's): both 0 for lightning. Past 12 racers LocalVs_Lightning_80580438 calls the
// game's function itself, with the frames of LightningFrames.
extern "C" void Chaos_Shock_80580778(CpuContext* ctx) {
    if (ChaosIs(Chaos::kLightningLength) && ctx->gpr[5] == 0 && ctx->gpr[6] == 0) {
        const uint32_t usual = ctx->gpr[4];
        ctx->gpr[4] = Chaos::LightningFrames(usual);
        RT_LOGF("chaos", "race frame %u: small for %u frames instead of %u\n", g_chaosFrame, ctx->gpr[4], usual);
    }
    MKW_GUEST_NEXT(80580778)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80580778, Chaos_Shock_80580778, "Chaos_Shock_80580778");

// Kart::Damage::SetDamage(this, kind, ...)
extern "C" void Chaos_SetDamage_805675dc(CpuContext* ctx) {
    if (ChaosIs(Chaos::kRandomHits)) {
        KartWorkers::WaitForEarlier();  // karts may run on several threads (kart_loops.cpp): in the game's order
        ctx->gpr[4] = ChaosRandom() % 18;
    }
    MKW_GUEST_NEXT(805675DC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805675DC, Chaos_SetDamage_805675dc, "Chaos_SetDamage_805675dc");

bool Chaos::ParseArgument(std::string_view arg) {
    constexpr std::string_view kStart = "--chaos=";
    if (!arg.starts_with(kStart)) return false;
    std::string_view rest = arg.substr(kStart.size());
    while (!rest.empty()) {
        const std::string_view one = rest.substr(0, rest.find(','));
        rest.remove_prefix(std::min(rest.size(), one.size() + 1));
        const size_t colon = one.find(':');
        const std::string_view name = one.substr(0, colon), number = colon == std::string_view::npos ? std::string_view{} : one.substr(colon + 1);
        const auto it = std::find_if(kEntries.begin(), kEntries.end(), [&](const Entry& e) { return name == e.key; });
        int value = 0;
        const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (it == kEntries.end() || number.empty() || ec != std::errc{} || end != number.data() + number.size()) {
            std::string names;
            for (const Entry& e : kEntries) names += std::string(names.empty() ? "" : ", ") + e.key;
            throw std::invalid_argument("--chaos expects <name>:<number>,... with the names " + names);
        }
        if (value < it->low || value > it->high) {
            throw std::invalid_argument("--chaos: " + std::string(name) + " goes from " + std::to_string(it->low) + " to " + std::to_string(it->high));
        }
        g_chaosRun[size_t(it - kEntries.begin())] = value;
        g_chaosRunSet[size_t(it - kEntries.begin())] = true;
    }
    return true;
}

void Chaos::DrawSettings() {
    ImGui::TextUnformatted("Offline races, from the next race on. Extreme values can break a race: that is part of the fun.");
    bool any = false;
    for (uint32_t i = 0; i < kOptions; ++i) {
        const Entry& e = kEntries[i];
        int value = ChaosSetting(i);
        bool changed = false;
        ImGui::PushID(int(i));
        ImGui::SetNextItemWidth(260);
        if (i == kItem) {
            const std::string now = value == -1 ? "The game's own" : value == -2 ? "Completely random" : value < int(kChaosItems.size()) ? std::string("Only ") + kChaosItems[size_t(value)] : "?";
            if (ImGui::BeginCombo(e.label, now.c_str())) {
                for (int choice = -2; choice < int(kChaosItems.size()); ++choice) {
                    const char* name = choice == -2 ? "Completely random" : choice == -1 ? "The game's own" : kChaosItems[size_t(choice)];
                    if (ImGui::Selectable(name, choice == value)) { value = choice; changed = true; }
                }
                ImGui::EndCombo();
            }
        } else if (i == kEveryone) {
            constexpr std::array<const char*, 4> kNames{{"Nothing", "A star", "A Mega Mushroom", "A Bullet Bill"}};
            changed = ImGui::Combo(e.label, &value, kNames.data(), int(kNames.size()));
        } else if (e.low == 0 && e.high == 1) {
            bool on = value != 0;
            changed = ImGui::Checkbox(e.label, &on);
            value = on ? 1 : 0;
        } else {
            const bool logarithmic = e.high >= 200 && e.normal == 100;
            changed = ImGui::SliderInt(e.label, &value, e.low, e.high, i == kCc && value == 0 ? "The game's own" : "%d",
                                       ImGuiSliderFlags_AlwaysClamp | (logarithmic || i == kCc ? ImGuiSliderFlags_Logarithmic : 0));
            if (i == kCc && value != 0) { ImGui::SameLine(); ImGui::Text("x%.1f", SpeedFactor(value)); }
        }
        if (e.help[0] != '\0' && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", e.help);
        ImGui::PopID();
        if (changed) {
            g_chaosRunSet[i] = false;
            Settings()[i] = value;
            RuntimeConfigFile::WriteSetting("chaos", e.key, std::to_string(value));
        }
        any |= value != e.normal;
    }
    ImGui::BeginDisabled(!any);
    if (ImGui::Button("Everything back to normal")) {
        for (uint32_t i = 0; i < kOptions; ++i) {
            if (ChaosSetting(i) == kEntries[i].normal) continue;
            g_chaosRunSet[i] = false;
            Settings()[i] = kEntries[i].normal;
            RuntimeConfigFile::WriteSetting("chaos", kEntries[i].key, std::to_string(kEntries[i].normal));
        }
    }
    ImGui::EndDisabled();
    ImGui::TextUnformatted("Ctrl+click a slider to type a number.");
}
