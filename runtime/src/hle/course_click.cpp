// ArmPlay (linkGuestBrowseCourses, 2026-12-25 23:22, user: the visiting phone "still go[es] to the track selection but don't let them
// actually click on a race. Like let them click on cups to see races but they can't click start"). In a Link race (Race together) the
// host picks the track; the guest may browse the cups and courses but a course pressed does nothing there.
//
// CtrlMenuCourseSelectCourse::OnCourseButtonClick (PAL 0x807E5434, USA 0x807df3a4), reimplemented whole: it is two calls, as the
// game does it (read from the game on the phone): Pages::CourseSelect::GetPageById(0x6F) (PAL 0x808401E4), then
// Pages::CourseSelect::LoadNextPage(page, this control, the button, the player) (PAL 0x80840830). On the guest of a one-screen Link
// race the second call is left out. Everything else gets the game's own behaviour.
#include "armplay_link.h"
#include "guest_abi/guest_region.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"

#include <cstdint>

extern "C" void CtrlMenuCourseSelectCourse_OnCourseButtonClick_HLE_807e5434(CpuContext* ctx)
{
    if (!ctx) return;
    const uint32_t control = ctx->gpr[3];
    const uint32_t button = ctx->gpr[4];
    const uint32_t player = ctx->gpr[5];
    if (ArmLink::Active() && !ArmLink::IsHost() && ArmLink::OwnScreenOn()) {
        static int said = 0;
        if (said++ < 8) ArmLink::Note("the guest pressed a course: nothing happens (the host picks the track)");
        return;
    }
    const uint32_t r29 = ctx->gpr[29], r30 = ctx->gpr[30], r31 = ctx->gpr[31];
    const uint32_t lr = ctx->lr;
    ctx->gpr[3] = 0x6F;
    MKW_GUEST_FUNC(808401E4)(ctx);          // Pages::CourseSelect::GetPageById
    const uint32_t page = ctx->gpr[3];
    ctx->gpr[3] = page;
    ctx->gpr[4] = control;
    ctx->gpr[5] = button;
    ctx->gpr[6] = player;
    MKW_GUEST_FUNC(80840830)(ctx);          // Pages::CourseSelect::LoadNextPage
    ctx->gpr[29] = r29; ctx->gpr[30] = r30; ctx->gpr[31] = r31;
    ctx->lr = lr;
}

PPC_NATIVE_OVERRIDE_VOID(807E5434, CtrlMenuCourseSelectCourse_OnCourseButtonClick_HLE_807e5434, (CpuContext* ctx), (ctx));
