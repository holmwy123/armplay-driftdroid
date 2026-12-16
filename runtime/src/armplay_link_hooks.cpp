// ArmPlay "Link race" hooks into the game (armplay_link.cpp does the work). Each one calls the game's own function, so with
// no link (ArmLink::Active() false) nothing changes.

#include "armplay_link.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"

// System::InputManager::calc (once per frame, before the game reads its controllers): the link's frame
extern "C" void ArmPlayLink_InputManagerCalc(CpuContext* ctx) {
    ArmLink::OnInputFrame(ctx);
    MKW_GUEST_FUNC(805238F0)(ctx);
}
PPC_NATIVE_OVERRIDE_VOID(805238F0, ArmPlayLink_InputManagerCalc, (CpuContext* ctx), (ctx));

// System::RaceConfig::initRace (a race is set up from the menus' settings)
extern "C" void ArmPlayLink_InitRace(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3];
    ArmLink::BeforeInitRace(self);
    MKW_GUEST_FUNC(805302C4)(ctx);
    ArmLink::AfterInitRace(self);
}
PPC_NATIVE_OVERRIDE_VOID(805302C4, ArmPlayLink_InitRace, (CpuContext* ctx), (ctx));
