// ArmPlay: the game's "does this racer get the full driver model (arm animations)" check (USA 0x807AEB5C, PAL 0x807BD5BC),
// reimplemented whole, step by step as the game does it (read from the Fold's memory, 2026-12-23).
//
// The game: in game mode 0xC every racer does; otherwise a human on this console (type 0), and types 2 and 3, always do; a
// computer racer, type 4 or 5 only with a screen (player +5 >= 0). Player 4 (index 3) with screen 3 has a special case for
// players 3 and 4's types.
//
// Why: a Link race with each phone full screen (one screen, two humans on the console, ArmLink::OwnScreenOn) crashed both phones
// while the race was built: the human without a screen got DriverLimbs (DriverController::Load reads this check into +0xC8), but
// its arm animations are only loaded for racers with a screen (g3d_resnode_ac.h panic, 2026-12-23 12:20 / 12:56). So, only when
// asked from DriverController::Load during such a race, a human with no screen on this phone gets no arm animations. Everything
// else gets the game's own answer.

#include "armplay_link.h"
#include "guest_abi/guest_region.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"

#include <cstdint>

namespace {
bool TypeIsCpuLike(uint32_t type) {          // (the game: type - 1 in 0..4 with bit 0x19: types 1, 4 and 5)
    const uint32_t t = type - 1u;
    return t <= 4u && ((1u << t) & 0x19u) != 0u;
}
} // namespace

extern "C" void Race_PlayerFullDriver_HLE_807bd5bc(CpuContext* ctx)
{
    if (!ctx) return;
    const uint32_t idx = ctx->gpr[3];
    const uint32_t cfg = Memory::Read32(MKW_GADDR(809BD728));          // RaceConfig::s_instance
    if (Memory::Read32(cfg + 0xB70) == 0xC) { ctx->gpr[3] = 1; return; }
    const int8_t screen = static_cast<int8_t>(Memory::Read8(cfg + idx * 0xF0 + 0x2D));          // (the race's player idx, +5)
    if (idx == 3 && screen == 3) {
        if (!TypeIsCpuLike(Memory::Read32(cfg + 0x218)) && TypeIsCpuLike(Memory::Read32(cfg + 0x308))) { ctx->gpr[3] = 0; return; }
    }
    const uint32_t type = Memory::Read32(cfg + idx * 0xF0 + 0x38);
    uint32_t answer = 1;
    if (TypeIsCpuLike(type) && screen < 0) answer = 0;
    // (ArmPlay Link race, one screen per phone: the other human, with no screen here, gets no arm animations when the driver model
    // is loaded: DriverController::Load's call returns to USA 0x807B9D58 = PAL 0x807C87B8)
    // (21:53: the guest still crashed in DriverLimbs for its own, screen racer even as local player 0: whatever decides which arm
    // animations get loaded, it doesn't follow this phone's screen. So in these races no human gets arm animations at all (the
    // own driver's arms don't turn the wheel); everything else is the game's own)
    // (linkOwnScreenNoLimbs, 21:53, undone: "So in these races no human gets arm animations at all")
    // (22:28: with no arms for anyone, the race got further and then crashed setting up the screen's models (ModelDirector::
    // SetScnMdlOptions: a kart's second model missing), so back to: no arms only for a human without a screen here)
    const uint32_t lr = ctx->lr;
    const bool fromLoad = lr == MKW_GADDR(807C87B8);
    // (linkOwnScreenDriverAll, 22:47: asked from DriverController::Load the other human got 0 but from the other caller (USA
    // 8078e710, the kart's models) 1, so its models expected parts that weren't made. Now the same answer for every caller)
    // (linkOwnScreenArmsBack, 23:09: the one-screen race works (c95892e / 80fa745 put the right player bytes in place, the earlier
    // arm crashes came from the wrong ones), but the other human held its arms straight out (no arm animations). So now the game's
    // own answer for every racer again: a human, screen or not, gets the full driver, like an online racer)
    // (before: if (answer && type == 0 && ArmLink::OwnScreenOn()) { screens = cfg + 0x25; if (screen < 0 || screen >= screens) answer = 0; })
    // TEMP: every ask in an own-screen race, to both phones' logs (which racers, from where, what they got)
    if (ArmLink::OwnScreenOn()) {
        static int asks = 0;
        if (asks < 60) { ++asks; ArmLink::Note("full driver? player %u type %u screen %d local %d -> %u (lr %08x%s)", idx, type, screen,
            static_cast<int8_t>(Memory::Read8(cfg + idx * 0xF0 + 0x2E)), answer, lr, fromLoad ? ", DriverController::Load" : ""); }
    }
    ctx->gpr[3] = answer;
}

PPC_NATIVE_OVERRIDE_VOID(807BD5BC, Race_PlayerFullDriver_HLE_807bd5bc, (CpuContext* ctx), (ctx));
