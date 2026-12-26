// ArmPlay: a racer's icon on the race's minimap, CtrlRace2DMapCharacter::OnUpdate (USA 0x807E19A4, PAL 0x807EB250), reimplemented
// whole, step by step as the game does it (read from the game's memory on the phone, 2026-12-23).
//
// The game, each frame, for the icon of racer idx (+0x1B4):
//   the control's own update (vtable +0x3C);
//   hidden (+0x80 = 1) when the race info's racer (+0xC list) has flag 0x10 in +0x38, or is type 3 with flag 0x2;
//   otherwise shown (+0x80 = 0), placed from the kart's position (vtable +0x50, CalculatePosition: USA 0x807E1B20), and its
//   animation group 0 adjusted (the race's +0x38B, the kart's state +8 bit 1).
// CalculatePosition gives every human on this console (race settings player type 0) the arrow showing which way they face, and
// the bigger player icon with the coloured rings.
//
// Why (linkOwnMinimap, 2026-12-23 23:26, user: "the direction of the other players on the minimap are showing for the other
// players, when I'm pretty sure it should only show for the current player"): in a Link race with each phone full screen
// (ArmLink::OwnScreenOn), the other phone's person is a human on this console too (type 0) but has no screen here. So only while
// its icon is placed... (first version: its type read as 3 for that call; now see linkOwnMinimapHead below: the arrow alone is
// hidden after the game placed the icon). UI only: the race itself never runs inside this. Everything else is the game's own.

#include "armplay_link.h"
#include "guest_abi/guest_region.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"

#include <cstdint>
#include <cstring>

namespace {
struct Saved {
    uint32_t gpr[32], cr, lr, ctr, xer;
    explicit Saved(const CpuContext* c) { std::memcpy(gpr, c->gpr, sizeof(gpr)); cr = c->cr; lr = c->lr; ctr = c->ctr; xer = c->xer; }
    void Restore(CpuContext* c) const { std::memcpy(c->gpr, gpr, sizeof(gpr)); c->cr = cr; c->lr = lr; c->ctr = ctr; c->xer = xer; }
};

void CallAt(CpuContext* ctx, uint32_t addr) {
    // (armplayMinimapCallCache, 2026-12-25: BaseTranslation walks the whole function list each time; called for every racer's map
    // icon every frame it was 7.5% of the Xiaomi's game thread. The answer for an address never changes once the game runs, so the
    // last few are kept here: the same function is called)
    struct Slot { uint32_t addr; GuestFunctions::Entry e; };
    thread_local Slot cache[32] = {};
    Slot& slot = cache[(addr >> 2) & 31u];
    if (slot.e == nullptr || slot.addr != addr) { slot.addr = addr; slot.e = GuestFunctions::BaseTranslation(addr); }
    if (slot.e) slot.e(ctx);
}

void CallVirtual(CpuContext* ctx, uint32_t obj, uint32_t slot) {
    const uint32_t vt = Memory::Read32(obj);
    CallAt(ctx, Memory::Read32(vt + slot));
}
} // namespace

extern "C" void Race_MapCharacterUpdate_HLE_807eb250(CpuContext* ctx)
{
    if (!ctx) return;
    const Saved saved(ctx);
    const uint32_t self = ctx->gpr[3];
    const uint32_t sp = ctx->gpr[1];
    const uint32_t frame = sp - 0x20;                 // (the game's own frame: 0x20 bytes, its +8 handed to CalculatePosition)
    Memory::Write32(frame, sp);
    ctx->gpr[1] = frame;

    ctx->gpr[3] = self;
    CallVirtual(ctx, self, 0x3C);

    const uint32_t idx = Memory::Read8(self + 0x1B4);
    const uint32_t info = Memory::Read32(MKW_GADDR(809BD730));          // RaceInfo
    const uint32_t racer = Memory::Read32(Memory::Read32(info + 0xC) + idx * 4);
    const uint32_t flags = Memory::Read32(racer + 0x38);
    const uint32_t cfg = Memory::Read32(MKW_GADDR(809BD728));           // RaceConfig
    const uint32_t typeAddr = cfg + idx * 0xF0 + 0x38;
    const uint32_t type = Memory::Read32(typeAddr);
    if ((flags & 0x10u) != 0 || (type == 3 && (flags & 0x2u) != 0)) {
        Memory::Write8(self + 0x80, 1);
        ctx->gpr[1] = sp;
        saved.Restore(ctx);
        return;
    }
    Memory::Write8(self + 0x80, 0);

    ctx->gpr[3] = Memory::Read32(MKW_GADDR(809C18F8));                  // Kart::Manager
    ctx->gpr[4] = idx;
    MKW_GUEST_FUNC(80590100)(ctx);                                      // Kart::Manager::GetKartPlayer
    MKW_GUEST_FUNC(8059020C)(ctx);                                      // Kart::Link::GetKartPosition
    const uint32_t pos = ctx->gpr[3];

    // (the other phone's person: a human on this console with no screen here)
    const int8_t screen = static_cast<int8_t>(Memory::Read8(cfg + idx * 0xF0 + 0x2D));
    const bool otherPerson = ArmLink::OwnScreenOn() && type == 0 && screen < 0;
    ctx->gpr[3] = self;
    ctx->gpr[4] = pos;
    ctx->gpr[5] = frame + 8;
    ctx->gpr[6] = MKW_GADDR(802A4100);
    CallVirtual(ctx, self, 0x50);                                       // CalculatePosition
    // (linkOwnMinimapHead, 23:45, user: keep "the big player head with the black outline, but then not have the arrow": first the
    // type read as 3 while placed (an online racer's small icon); now the game places it as the human it is and only the arrow
    // (pane +0x1C4, which CalculatePosition just turned on and pointed) is hidden again: its visible bit, +0xBB bit 0)
    if (otherPerson) {
        const uint32_t arrow = Memory::Read32(self + 0x1C4);
        if (arrow != 0) Memory::Write8(arrow + 0xBB, Memory::Read8(arrow + 0xBB) & 0xFEu);
    }

    const uint32_t anims = self + 0x98;
    ctx->gpr[3] = anims; ctx->gpr[4] = 0;
    MKW_GUEST_FUNC(8063C820)(ctx);                                      // UIAnimator::GetAnimationGroupById
    uint32_t group = ctx->gpr[3];
    if (Memory::Read32(group + 0x38) == 1) {
        const uint32_t race = Memory::Read32(Memory::Read32(MKW_GADDR(809C1E38)));
        ctx->gpr[3] = anims; ctx->gpr[4] = 0;
        MKW_GUEST_FUNC(8063C820)(ctx);
        group = ctx->gpr[3];
        if (Memory::Read8(race + 0x38B) != 0) {
            Memory::Write8(group + 0x35, 0);
        } else {
            const uint32_t cur = Memory::Read32(group + 0x38);
            if (Memory::Read32(Memory::Read32(group) + cur * 16) != 0) Memory::Write8(group + 0x35, 1);
        }
    } else {
        const uint32_t kp = Memory::Read32(self + 0x1C8);
        if ((Memory::Read32(Memory::Read32(Memory::Read32(kp) + 4) + 8) & 1u) != 0) {
            ctx->gpr[3] = anims; ctx->gpr[4] = 0;
            MKW_GUEST_FUNC(8063C820)(ctx);
            ctx->gpr[4] = 1;
            ctx->fpr[1].d = 0.0;
            MKW_GUEST_FUNC(8063C91C)(ctx);                              // AnimationGroup::PlayAnimationAtFrame
        }
    }
    ctx->gpr[1] = sp;
    saved.Restore(ctx);
}

PPC_NATIVE_OVERRIDE_VOID(807EB250, Race_MapCharacterUpdate_HLE_807eb250, (CpuContext* ctx), (ctx));
