// ArmPlay (linkResultRowSlot, 2026-12-25): the results board after the first race of a Link race crashed both nights:
// Pages::GPVSLeaderboardUpdate::FillRows -> CtrlRaceResult::Fill -> AnimationGroup::PlayAnimationAtFrame(group 4, hud slot) ->
// Pane::BindAnimation jumped to address 0. A row for a local (human) player gets its "P1/P2" colour from the player's hud slot
// (Racedata::GetHudSlotId, player +0x2D). In a Link race each phone shows only its own player (armplay_link.cpp OwnScreenSetupImpl):
// the other human stays a local player but has no screen (0xFF), so its slot is -1 and the row asked for animation -1.
// Racedata::GetHudSlotId is reimplemented here whole (it is three instructions: the player's +0x2D, sign-extended). Only for that one
// call in CtrlRaceResult::Fill, in a Link race, a slot of -1 becomes 1 (the second player's colour, as in a 2-player race). Every
// other caller gets exactly what the game's own function returns (-1 still means "no screen" for the HUD and the name tags).
#include "armplay_link.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"

#include "runtime_log.h"

#include <cstdint>
#include <iostream>

extern "C" void Racedata_GetHudSlotId_HLE_80531f18(CpuContext* ctx)
{
    if (!ctx) return;
    const uint32_t racedata = ctx->gpr[3];
    const uint32_t player = ctx->gpr[4];
    int32_t slot = static_cast<int8_t>(Memory::Read8(racedata + player * 0xF0u + 0x2Du));
    if (slot < 0 && ctx->lr == MKW_GADDR(807F638C) && ArmLink::Active()) {          // (CtrlRaceResult::Fill+0x3A0 only)
        // (linkMultiPhone, 2026-12-26: players 3 and 4 too: each human's row takes its own player's colour, from its local index
        // (player +6: racedata +0x2E, beside the screen +0x2D); anything else the second player's, as before)
        const int8_t local = static_cast<int8_t>(Memory::Read8(racedata + player * 0xF0u + 0x2Eu));
        slot = local >= 1 && local <= 3 ? local : 1;
        static int said = 0;
        if (said++ < 4) RT_LOG(RT_TAG_RUNTIME) << "link race results: player " << (player + 1) << " has no screen, its row takes a human player's colour" << std::endl;
    }
    ctx->gpr[3] = static_cast<uint32_t>(slot);
}

PPC_NATIVE_OVERRIDE_VOID(80531F18, Racedata_GetHudSlotId_HLE_80531f18, (CpuContext* ctx), (ctx));
