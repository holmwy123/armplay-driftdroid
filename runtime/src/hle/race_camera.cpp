// ArmPlay: RaceCamera::AcosDeg (PAL 0x805A337C, USA 0x80598344), reimplemented whole.
//
// The game's own function checks that its argument lies in [-1, 1] (nw4r triangular.h:286 warns, 287 panics, and the
// panic halts the console), then returns EGG::Math::Acos(x) in degrees. The race camera passes it the dot product of two
// unit vectors; on the Wii that rounds to at most 1.0, but the recompiled float maths can land one step past it
// (1.0000001, 0x3F800001, seen in the crash's registers) and the game stopped at a race start with two players
// (2026-12-18, Xiaomi, the 2-player split screen: "triangular.h:287 Panic" in RaceCamera::AcosDeg <-
// RaceCamera::UpdateCamValues). The value is clamped to [-1, 1] instead, which is what the console's rounding gives.

#include "hle_stubs.h"
#include "ppc_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

extern "C" void RaceCamera_AcosDeg_HLE_805a337c(CpuContext* ctx)
{
    if (!ctx) {
        return;
    }
    const float x = std::clamp(static_cast<float>(ctx->fpr[1].d), -1.0f, 1.0f);
    // EGG::Math::Acos (single precision, frsp), times the game's radians-to-degrees constant (fmuls)
    const float radians = std::acos(x);
    const float degrees = radians * 57.2957795f;
    ctx->fpr[1].d = static_cast<double>(degrees);
}

PPC_NATIVE_OVERRIDE_VOID(805A337C, RaceCamera_AcosDeg_HLE_805a337c, (CpuContext* ctx), (ctx));
