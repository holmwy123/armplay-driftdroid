// ArmPlay (linkFinishTogether, 2026-12-26): in a Link race every phone ends the race when all the human players have finished.
//
// The game ends a VS or GP race once every local player with a screen has finished (GMDataVS / GMDataGP::CanRaceEnd); the
// others still out get an estimated time and the finished flag (Raceinfo player +0x38, 0x40 | 0x2). In a Link race each phone
// shows only its own player, so the host ended the race when the host finished, while the guests went on racing: the host gave
// the guests' players forced finishes (flags 0x43 at the host's finish frame, 3-phone test 2026-12-26 21:08) and from that frame
// the phones were OUT OF STEP. Here, in a race run in step, CanRaceEnd says yes only once every human player (players 1..n, the
// same on every phone) has the finished bit; until then a finished player's phone shows the race going on, as a split-screen
// player who finished first sees. Outside a Link race the game's own function runs unchanged.
#include "armplay_link.h"
#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "ppc_runtime.h"

#include <cstdint>

namespace {
const uint32_t kRaceinfoPtr = MKW_GADDR(809BD730);  // Raceinfo::spInstance: RaceinfoPlayer** at +0xC
constexpr uint32_t kPlayers = 0xC;
constexpr uint32_t kFlags = 0x38;                   // bit 0x2: finished

// true: a Link race and some human player is still racing (the race goes on)
bool HumanStillRacing() {
    const int humans = ArmLink::Humans();
    if (humans <= 1) return false;
    uint32_t info = 0, list = 0;
    if (!Memory::TryRead32(kRaceinfoPtr, info) || info == 0 || !Memory::TryRead32(info + kPlayers, list) || list == 0) return false;
    for (int pl = 0; pl < humans; ++pl) {
        uint32_t p = 0, flags = 0;
        if (!Memory::TryRead32(list + 4u * pl, p) || p == 0 || !Memory::TryRead32(p + kFlags, flags)) return false;
        if ((flags & 0x2u) == 0) return true;
    }
    return false;
}
} // namespace

extern "C" void GMDataVS_CanRaceEnd_Link_80536054(CpuContext* ctx) {
    if (HumanStillRacing()) { ctx->gpr[3] = 0; return; }
    MKW_GUEST_FUNC(80536054)(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80536054, GMDataVS_CanRaceEnd_Link_80536054, "GMDataVS_CanRaceEnd_Link_80536054");

extern "C" void GMDataGP_CanRaceEnd_Link_80535f28(CpuContext* ctx) {
    if (HumanStillRacing()) { ctx->gpr[3] = 0; return; }
    MKW_GUEST_FUNC(80535F28)(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80535F28, GMDataGP_CanRaceEnd_Link_80535f28, "GMDataGP_CanRaceEnd_Link_80535f28");
