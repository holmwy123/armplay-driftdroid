// mkw100: see knockout.h.
//
// A racer who goes out gets the time of that moment as its finish time and the finished bit, as Retro Rewind does it in its knockout
// modes (rr_ko_modes.cpp), and its kart vanishes the way the game lets a racer vanish who left an online race: it shrinks
// (0x805813E8, part of the kart's update), then the game hides it and sets 0x80000 in its state. From then on the kart is not
// calculated any more (Kart::Player::UpdateKartSub and Update2 below, its items in item_cycler.cpp, its sounds in far_cpu.cpp, bumps
// in teams.cpp's check by far_pairs.cpp). Driving and bumping are most of the work of a big race, so it runs faster with every
// knockout.
//
// So that nobody takes it for a fault, those who go are thrown into the air first, as by a Bob-omb, and shrink up there; for three
// seconds the line at the top says how many went. The recorder puts the texts on its videos too.
//
// Places: whoever goes out is behind everybody still in and ahead of those who went before (race_positions.cpp). The last knockout
// ends the race: those who are left finish in the order they are in. Somebody who drives all laps finishes as in any race, which
// ends it by the game's own rules: with enough laps the knockout decides.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "hle/knockout.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/chaos.h"
#include "hle/race_moments.h"
#include "local_vs.h"
#include "memory.h"
#include "race_recorder.h"
#include "runtime_log.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

const uint32_t kKnockoutRacedata = ::GuestRegion::Translate(0x809BD728u);// Racedata*: racers +0x24, the race's mode +0xB70 (0 Grand Prix, 1 VS)
const uint32_t kKnockoutKarts = ::GuestRegion::Translate(0x809C18F8u);// Kart::Manager*: array of karts +0x20
const uint32_t kKnockoutVanish = ::GuestRegion::Translate(0x805813A4u);// Kart::Movement, 1
const uint32_t kKnockoutVisible = ::GuestRegion::Translate(0x80590A8Cu);// Kart::Link::ToggleKartVisible(link, on)
constexpr uint32_t kKnockoutHidden = 0x80000;       // kart state +0xC: it has vanished
const uint32_t kKnockoutDamage = ::GuestRegion::Translate(0x805675DCu);// Kart::Damage::SetDamage(damage, kind, -, 1: also when mega, kind it became*, -)
constexpr uint32_t kKnockoutThrown = 7;            // the kind of an explosion
constexpr uint32_t kKnockoutFlight = 45;           // race frames in the air before it shrinks
constexpr uint32_t kKnockoutBanner = 180;          // race frames the banner stays
constexpr uint32_t kKnockoutPatience = 300;         // race frames to vanish in; then it is hidden at once

struct KnockoutLeaving { uint32_t racer, since; bool shrinks; };
struct KnockoutRace {
    uint32_t raceinfo = 0, frame = 0, next = 0;
    uint32_t order = 0;  // how many went out
    uint32_t bannerUntil = 0;
    bool over = false;
    std::vector<KnockoutLeaving> leaving;
};
KnockoutRace g_knockout;
// By racer. Written between two updates of the karts, read during them.
std::array<uint32_t, PlayerSlots::kMaxPlayers> g_knockoutOrder{};  // 0: still in, else the how-manieth to go out
std::array<uint8_t, PlayerSlots::kMaxPlayers> g_knockoutGone{};
bool g_knockoutAny = false, g_knockoutAnyGone = false;
MKW_SAVE_STATE(g_knockout, g_knockoutOrder, g_knockoutGone, g_knockoutAny, g_knockoutAnyGone);

// For the text on the screen.
uint32_t g_knockoutLeft = 0;     // racers still in, 0: no text
uint32_t g_knockoutNext = 0;     // of them go next
bool g_knockoutDanger = false;   // the player is one of them
std::mutex g_knockoutTextMutex;
VideoCaption::Text g_knockoutText;  // read by the thread that draws
MKW_SAVE_STATE(g_knockoutLeft, g_knockoutNext, g_knockoutDanger, g_knockoutText);
std::atomic<uint32_t> g_knockoutShown{0};    // counts up while the race runs

void KnockoutShow(const VideoCaption::Text& text);

void KnockoutReset() {
    if (g_knockoutAny) {
        g_knockoutOrder.fill(0);
        g_knockoutGone.fill(0);
    }
    g_knockoutAny = g_knockoutAnyGone = false;
    g_knockout = KnockoutRace{};
    if (g_knockoutLeft != 0) KnockoutShow({});
    g_knockoutLeft = 0;
}

// 9000 as 9,000.
std::string KnockoutNumber(uint32_t number) {
    std::string text = std::to_string(number);
    for (size_t at = text.size(); at > 3; at -= 3) text.insert(at - 3, ",");
    return text;
}

void KnockoutShow(const VideoCaption::Text& text) {
    RaceRecorder::Caption(text);
    std::lock_guard lock(g_knockoutTextMutex);
    if (!(g_knockoutText == text)) g_knockoutText = text;
}

std::string g_knockoutBanner, g_knockoutBelow;
MKW_SAVE_STATE(g_knockoutBanner, g_knockoutBelow);

uint32_t KnockoutKart(uint32_t racer) {  // its Kart::Pointers
    const uint32_t manager = Memory::Read32(kKnockoutKarts);
    const uint32_t karts = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    const uint32_t kart = Memory::IsObjectRam(karts) ? Memory::Read32(karts + 4 * racer) : 0;
    const uint32_t pointers = Memory::IsObjectRam(kart) ? Memory::Read32(kart) : 0;
    return Memory::IsObjectRam(pointers) ? pointers : 0;
}

void KnockoutCall(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4, uint32_t r6 = 0) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    ctx->gpr[5] = 0;
    ctx->gpr[6] = r6;
    ctx->gpr[7] = ctx->gpr[8] = 0;
    InvokeIndirectCpu(function, ctx);
    *ctx = saved;
}

struct KnockoutRacer { uint32_t place, id, player; };
// Those still in, the leader first.
std::vector<KnockoutRacer> KnockoutField(uint32_t raceinfo, uint32_t racers) {
    std::vector<KnockoutRacer> field;
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(players)) return field;
    for (uint32_t id = 0; id < racers; ++id) {
        const uint32_t player = Memory::Read32(players + 4 * id);
        if (Memory::IsObjectRam(player) && (Memory::Read32(player + 0x38) & 2) == 0) field.push_back({WideBytes::Read(player + 0x20), id, player});
    }
    std::sort(field.begin(), field.end(), [](const KnockoutRacer& a, const KnockoutRacer& b) { return a.place < b.place; });
    return field;
}

// How many go at once: the option, or a tenth of the field, which makes ten rounds; all but one if that is what it comes to.
uint32_t KnockoutAmount(uint32_t left, uint32_t racers) {
    const uint32_t set = uint32_t(Chaos::Value(Chaos::kKnockoutRacers));
    return left < 2 ? 0 : std::min(set != 0 ? set : (racers + 9) / 10, left - 1);
}

void KnockoutOut(CpuContext* ctx, const KnockoutRacer& racer, uint32_t ms, uint32_t frame) {
    if (const uint32_t timer = Memory::Read32(racer.player + 0x40); Memory::IsObjectRam(timer)) {
        Memory::Write16(timer + 4, uint16_t(std::min(ms / 60000, 99u)));
        Memory::Write8(timer + 6, uint8_t(ms / 1000 % 60));
        Memory::Write16(timer + 8, uint16_t(ms % 1000));
        Memory::Write8(timer + 0xA, 1);
    }
    Memory::Write32(racer.player + 0x38, Memory::Read32(racer.player + 0x38) | 0x22);  // finished, vanished
    g_knockoutOrder[racer.id] = ++g_knockout.order;
    g_knockoutAny = true;
    const uint32_t pointers = KnockoutKart(racer.id);
    const uint32_t damage = pointers != 0 ? Memory::Read32(pointers + 0x2C) : 0;
    if (!Memory::IsObjectRam(damage) || !Memory::IsObjectRam(Memory::Read32(pointers + 0x28))) return;
    KnockoutCall(ctx, kKnockoutDamage, damage, kKnockoutThrown, 1);  // refused by those in a star, a bullet or Lakitu's hands: they only shrink
    g_knockout.leaving.push_back({racer.id, frame, false});
}

// The karts on their way out: which of them are gone by now.
void KnockoutLeave(CpuContext* ctx, uint32_t frame) {
    std::erase_if(g_knockout.leaving, [&](KnockoutLeaving& one) {
        const uint32_t pointers = KnockoutKart(one.racer);
        const uint32_t state = pointers != 0 ? Memory::Read32(pointers + 4) : 0;
        if (!Memory::IsObjectRam(state)) return true;
        if (!one.shrinks) {
            if (frame - one.since < kKnockoutFlight) return false;
            one = {one.racer, frame, true};
            KnockoutCall(ctx, kKnockoutVanish, Memory::Read32(pointers + 0x28), 1);
        }
        if ((Memory::Read32(state + 0xC) & kKnockoutHidden) == 0) {
            if (frame - one.since < kKnockoutPatience) return false;
            KnockoutCall(ctx, kKnockoutVisible, Memory::Read32(pointers + 0x28), 0);
            Memory::Write32(state + 0xC, (Memory::Read32(state + 0xC) & ~0x40000u) | kKnockoutHidden);
        }
        g_knockoutGone[one.racer] = 1;
        g_knockoutAnyGone = true;
        return true;
    });
}

void KnockoutRound(CpuContext* ctx, uint32_t raceinfo, uint32_t racers, uint32_t frame) {
    std::vector<KnockoutRacer> field = KnockoutField(raceinfo, racers);
    const uint32_t left = uint32_t(field.size()), amount = KnockoutAmount(left, racers);
    if (amount == 0) return;
    // The race's clock: Raceinfo's timer manager, its first timer.
    const uint32_t clock = Memory::Read32(raceinfo + 0x14);
    const uint32_t ms = !Memory::IsObjectRam(clock) ? 0 : Memory::Read16(clock + 8) * 60000u + Memory::Read8(clock + 0xA) * 1000u + Memory::Read16(clock + 0xC);
    if (left - amount <= 1) {
        g_knockout.over = true;
        RT_LOGF("knockout", "race frame %u: the last knockout, %u racers left, racer %u wins\n", frame, left, field.front().id);
        RaceMoments::Add("The last knockout: " + std::string(field.front().id == 0 ? "you win" : "the leader wins"));
        LocalVs::FinishRace(ctx, ms);
        return;
    }
    const bool spare = Chaos::Value(Chaos::kKnockoutMe) == 0;
    uint32_t out = 0;
    bool me = false;
    for (auto it = field.rbegin(); it != field.rend() && out < amount; ++it) {
        if (spare && it->id == 0) continue;
        me |= it->id == 0;
        KnockoutOut(ctx, *it, ms, frame);
        ++out;
    }
    RT_LOGF("knockout", "race frame %u: %u out, %u left%s\n", frame, out, left - out, me ? ", the player is out" : "");
    g_knockout.bannerUntil = frame + kKnockoutBanner;
    g_knockoutBanner = "LAST " + KnockoutNumber(out) + " ELIMINATED!";
    g_knockoutBelow = KnockoutNumber(left - out) + " left";
    RaceMoments::Add((me ? "Knocked out, " : "Knockout: " + std::to_string(out) + " out, ") + std::to_string(left - out) + " left");
}

void KnockoutTexts(uint32_t frame) {
    if (g_knockoutLeft < 2 || g_knockoutNext == 0) return KnockoutShow({});
    const uint32_t seconds = (g_knockout.next - std::min(frame, g_knockout.next) + 59) / 60;
    VideoCaption::Text text;
    text.line = KnockoutNumber(g_knockoutLeft) + " left    last " + KnockoutNumber(g_knockoutNext) + " out in " + std::to_string(seconds);
    text.alarm = g_knockoutDanger || seconds <= 5;
    if (frame < g_knockout.bannerUntil) {
        text.line.clear();  // in its place, so that it covers nothing more of the race
        text.banner = g_knockoutBanner + "   " + g_knockoutBelow;
    }
    KnockoutShow(text);
}

} // namespace

void Knockout::NewRace() { KnockoutReset(); }

void Knockout::RaceFrame(CpuContext* ctx, uint32_t raceinfo) {
    const uint32_t frame = Memory::Read32(raceinfo + 0x20), stage = Memory::Read32(raceinfo + 0x28);
    if (raceinfo != g_knockout.raceinfo || frame < g_knockout.frame || stage < 2) {
        if (g_knockout.raceinfo != 0) KnockoutReset();
        if (stage < 2) return;
        g_knockout.raceinfo = raceinfo;
    }
    g_knockout.frame = frame;
    const uint32_t every = uint32_t(Chaos::Value(Chaos::kKnockout)) * 60, racedata = Memory::Read32(kKnockoutRacedata);
    if (every == 0 || stage != 2 || g_knockout.over || !Memory::IsObjectRam(racedata) || Memory::Read32(racedata + 0xB70) > 1) {
        if (g_knockoutLeft != 0) KnockoutShow({});
        g_knockoutLeft = 0;
        return;
    }
    const uint32_t racers = std::min<uint32_t>(WideBytes::Read(racedata + 0x24), PlayerSlots::kMaxPlayers);
    if (g_knockout.next == 0) g_knockout.next = frame + every;  // from GO on
    KnockoutLeave(ctx, frame);
    if (frame >= g_knockout.next) {
        g_knockout.next += every;
        KnockoutRound(ctx, raceinfo, racers, frame);
    }
    ++g_knockoutShown;
    if (frame % 15 != 0 && g_knockoutLeft != 0) {
        KnockoutTexts(frame);
        return;
    }
    const std::vector<KnockoutRacer> field = KnockoutField(raceinfo, racers);
    const uint32_t left = uint32_t(field.size()), amount = KnockoutAmount(left, racers);
    const auto own = std::find_if(field.begin(), field.end(), [](const KnockoutRacer& r) { return r.id == 0; });
    g_knockoutDanger = own != field.end() && Chaos::Value(Chaos::kKnockoutMe) != 0 && uint32_t(own - field.begin()) >= left - amount;
    g_knockoutNext = amount;
    g_knockoutLeft = left;
    KnockoutTexts(frame);
}

bool Knockout::Any() { return g_knockoutAny; }
bool Knockout::Out(uint32_t racer) { return g_knockoutAny && racer < g_knockoutOrder.size() && g_knockoutOrder[racer] != 0; }
double Knockout::PlaceKey(uint32_t racer) { return -1.0e9 + double(g_knockoutOrder[racer]); }
bool Knockout::Gone(uint32_t racer) { return g_knockoutAnyGone && racer < g_knockoutGone.size() && g_knockoutGone[racer] != 0; }

bool Knockout::GoneKart(uint32_t kart) {
    if (!g_knockoutAnyGone) return false;
    const uint32_t pointers = Memory::Read32(kart), settings = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers) : 0;
    return Memory::IsObjectRam(settings) && Gone(WideBytes::Read(settings + 0x10));
}

void Knockout::DrawHud() {
    static uint32_t last = 0;
    static double since = 0;
    const uint32_t shown = g_knockoutShown;
    const double now = ImGui::GetTime();
    if (shown != last) { last = shown; since = now; }
    VideoCaption::Text text;
    {
        std::lock_guard lock(g_knockoutTextMutex);
        text = g_knockoutText;
    }
    if ((text.line.empty() && text.banner.empty()) || now - since > 3.0) return;  // no race, or it stands still
    const ImGuiViewport* const view = ImGui::GetMainViewport();
    ImDrawList* const list = ImGui::GetForegroundDrawList();
    const auto draw = [&](const std::string& line, float share, float top, ImU32 colour) {
        if (line.empty()) return;
        const float size = view->Size.y * share;
        const ImVec2 wide = ImGui::GetFont()->CalcTextSizeA(size, 10000.0f, 0.0f, line.c_str());
        const ImVec2 at(view->Pos.x + (view->Size.x - wide.x) / 2, view->Pos.y + view->Size.y * top);
        list->AddRectFilled(ImVec2(at.x - size / 2, at.y - size / 6), ImVec2(at.x + wide.x + size / 2, at.y + wide.y + size / 6), IM_COL32(15, 15, 30, 170), size / 4);
        list->AddText(ImGui::GetFont(), size, at, colour, line.c_str());
    };
    draw(text.line, 0.035f, 0.02f, text.alarm ? IM_COL32(255, 90, 80, 255) : IM_COL32(235, 235, 235, 255));
    draw(text.banner, 0.045f, 0.015f, IM_COL32(255, 225, 60, 255));
}

// Kart::Player::UpdateKartSub(this) and Update2(this): one after the other for all karts in Kart::Manager::Update.
void ChaosHeldSize(uint32_t kart);  // chaos.cpp
extern "C" void Knockout_KartSub_8058eeb4(CpuContext* ctx) {
    const uint32_t kart = ctx->gpr[3];
    if (Knockout::GoneKart(kart)) return;
    MKW_GUEST_NEXT(8058EEB4)(ctx);
    ChaosHeldSize(kart);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058EEB4, Knockout_KartSub_8058eeb4, "Knockout_KartSub_8058eeb4");

extern "C" void Knockout_Kart2_8058eebc(CpuContext* ctx) {
    if (Knockout::GoneKart(ctx->gpr[3])) return;
    MKW_GUEST_NEXT(8058EEBC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058EEBC, Knockout_Kart2_8058eebc, "Knockout_Kart2_8058eebc");
