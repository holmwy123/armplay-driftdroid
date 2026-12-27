// ArmPlay: RaceConfig::Scenario::initRng (PAL 0x8052F924, USA 0x8052ADDC), reimplemented whole.
//
// The game gives every race two seed numbers (race scenario +0xB74 and +0xB78) when the race is set up; the course objects and
// the computer racers are set up from them while the race loads. For a normal race both come from the console's clock, so in a
// Link race the two phones built their races from different seeds and were out of step from the first frame (2026-12-23 logs:
// "race settings: 6 bytes differ from the host's (+b74 .. +b7b)", every player different at the meeting point; user: the
// characters drift apart and a squashed character is not squashed on the other phone). The guest copied the host's seeds in only
// after its race was already built.
//
// This is the game's own function, step by step (read from StaticR.rel on the phone, USA): time trial / ghost modes (game mode
// 2, 4, 5) and the mode flag 4 use a fixed first seed; the other modes take both from the clock, except game type 1 and game
// modes 7-10, which keep theirs. The one change: in a Link race the guest's race takes the host's two seeds
// (ArmLink::HostRaceSeeds), so both phones build the same race. Everywhere else it does what the game did.

#include "armplay_link.h"
#include "hle_stubs.h"
#include "isa/ppc_isa_int.h"
#include "memory.h"
#include "ppc_runtime.h"

#include <cstdint>

namespace {
constexpr uint32_t kGameMode = 0xB50, kGameType = 0xB54, kModeFlags = 0xB70, kSeed1 = 0xB74, kSeed2 = 0xB78;

constexpr uint32_t Rotl(uint32_t x, uint32_t n) { return n == 0 ? x : (x << n) | (x >> (32 - n)); }
// PowerPC mask: bits mb..me set, bit 0 the highest
constexpr uint32_t Mask(uint32_t mb, uint32_t me) {
    const uint32_t from = 0xFFFFFFFFu >> mb, to = me >= 31 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (me + 1));
    return mb <= me ? (from & to) : (from | to);
}
constexpr uint32_t Rlwinm(uint32_t s, uint32_t sh, uint32_t mb, uint32_t me) { return Rotl(s, sh) & Mask(mb, me); }
constexpr uint32_t Rlwimi(uint32_t a, uint32_t s, uint32_t sh, uint32_t mb, uint32_t me) {
    const uint32_t m = Mask(mb, me);
    return (Rotl(s, sh) & m) | (a & ~m);
}
// the game's OSGetTick: the low word of the time base
uint32_t Tick() { return PPC_Mftb(); }
} // namespace

extern "C" void BigRaces_AfterInitRng(uint32_t scenario);

extern "C" void RaceConfig_Scenario_initRng_HLE_8052f924(CpuContext* ctx)
{
    if (!ctx) {
        return;
    }
    const uint32_t scenario = ctx->gpr[3];
    ArmLink::OwnScreenSetup(ctx, scenario);          // (a Link race, each phone full screen: one screen, this phone's player)
    const int32_t gameMode = static_cast<int32_t>(Memory::Read32(scenario + kGameMode));
    uint32_t seed1 = 0, seed2 = 0;
    if ((gameMode >= 4 && gameMode <= 5) || gameMode == 2) {
        const uint32_t t = Tick();
        seed1 = 0x74A1B095u;
        seed2 = Rlwimi(Rlwinm(t, 29, 3, 15), t, 5, 27, 31);
    } else if (Memory::Read32(scenario + kModeFlags) & 4u) {
        const uint32_t t = Tick();
        seed1 = 0x92BC7D03u;
        seed2 = Rlwimi(Rlwinm(t, 29, 3, 15), t, 5, 27, 31);
    } else {
        if (static_cast<int32_t>(Memory::Read32(scenario + kGameType)) == 1) return;
        if (gameMode >= 7 && gameMode <= 10) return;
        const uint32_t t = Tick();
        const uint32_t r4 = Rlwinm(t, 12, 24, 31);
        const uint32_t r0 = (t >> 20) & Mask(8, 15);
        const uint32_t r5 = Rlwimi(Rlwinm(t, 25, 7, 7), t, 25, 16, 23);
        seed1 = Rotl(t, 24);
        seed2 = r5 | r4 | r0;
    }
    // (ArmPlay Link race: the guest's race takes the host's seeds)
    ArmLink::HostRaceSeeds(scenario, seed1, seed2);
    Memory::Write32(scenario + kSeed1, seed1);
    Memory::Write32(scenario + kSeed2, seed2);
    BigRaces_AfterInitRng(scenario);          // (armplayBigRacesBoot: MKW100's boot races: a Grand Prix's course, fixed seeds)
}

PPC_NATIVE_OVERRIDE_VOID(8052F924, RaceConfig_Scenario_initRng_HLE_8052f924, (CpuContext* ctx), (ctx));
