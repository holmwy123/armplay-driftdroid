// mkw100: karts on several threads (kart_loops.cpp). The game functions below change what all karts share: sounds, effects, items,
// random numbers. Called from a kart, they first wait until every kart before it in the game's order is done, so they run in that
// order; anywhere else they run as before. Functions with a native wrapper of their own do the same there.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "memory.h"
#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)

#include <atomic>

extern "C" void KartGate_RandomNextFloatLimited_805556a8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(805556A8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805556A8, KartGate_RandomNextFloatLimited_805556a8, "KartGate_RandomNextFloatLimited_805556a8");

extern "C" void KartGate_EffectsItemVan_8068d5e8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8068D5E8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8068D5E8, KartGate_EffectsItemVan_8068d5e8, "KartGate_EffectsItemVan_8068d5e8");

extern "C" void KartGate_EffectsBoostA_806a3948(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806A3948)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806A3948, KartGate_EffectsBoostA_806a3948, "KartGate_EffectsBoostA_806a3948");

extern "C" void KartGate_EffectsBoostB_806a3ac4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806A3AC4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806A3AC4, KartGate_EffectsBoostB_806a3ac4, "KartGate_EffectsBoostB_806a3ac4");

extern "C" void KartGate_EffectsHit_806a65ec(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806A65EC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806A65EC, KartGate_EffectsHit_806a65ec, "KartGate_EffectsHit_806a65ec");

extern "C" void KartGate_EffectsMegaA_806aa1c8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AA1C8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AA1C8, KartGate_EffectsMegaA_806aa1c8, "KartGate_EffectsMegaA_806aa1c8");

extern "C" void KartGate_EffectsMegaB_806aa4cc(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AA4CC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AA4CC, KartGate_EffectsMegaB_806aa4cc, "KartGate_EffectsMegaB_806aa4cc");

extern "C" void KartGate_EffectsMegaC_806aa988(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AA988)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AA988, KartGate_EffectsMegaC_806aa988, "KartGate_EffectsMegaC_806aa988");

extern "C" void KartGate_EffectsOutOfCourse_806ab6b0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AB6B0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AB6B0, KartGate_EffectsOutOfCourse_806ab6b0, "KartGate_EffectsOutOfCourse_806ab6b0");

extern "C" void KartGate_EffectsWater_806ab8a0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AB8A0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AB8A0, KartGate_EffectsWater_806ab8a0, "KartGate_EffectsWater_806ab8a0");

extern "C" void KartGate_EffectsVenice_806abb1c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806ABB1C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806ABB1C, KartGate_EffectsVenice_806abb1c, "KartGate_EffectsVenice_806abb1c");

extern "C" void KartGate_EffectsRespawn_806ac400(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AC400)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AC400, KartGate_EffectsRespawn_806ac400, "KartGate_EffectsRespawn_806ac400");

extern "C" void KartGate_EffectsRespawnBoost_806b2964(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806B2964)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806B2964, KartGate_EffectsRespawnBoost_806b2964, "KartGate_EffectsRespawnBoost_806b2964");

extern "C" void KartGate_EffectsBoostEnd_806b2dac(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806B2DAC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806B2DAC, KartGate_EffectsBoostEnd_806b2dac, "KartGate_EffectsBoostEnd_806b2dac");

extern "C" void KartGate_EffectsOneTime_806b5b28(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806B5B28)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806B5B28, KartGate_EffectsOneTime_806b5b28, "KartGate_EffectsOneTime_806b5b28");

extern "C" void KartGate_SoundHold_80708040(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708040)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708040, KartGate_SoundHold_80708040, "KartGate_SoundHold_80708040");

extern "C" void KartGate_SoundStart_807082d8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(807082D8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807082D8, KartGate_SoundStart_807082d8, "KartGate_SoundStart_807082d8");

extern "C" void KartGate_SoundGround_80708b44(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708B44)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708B44, KartGate_SoundGround_80708b44, "KartGate_SoundGround_80708b44");

extern "C" void KartGate_SoundBoost_80708bac(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708BAC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708BAC, KartGate_SoundBoost_80708bac, "KartGate_SoundBoost_80708bac");

extern "C" void KartGate_SoundRamp_80708d48(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708D48)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708D48, KartGate_SoundRamp_80708d48, "KartGate_SoundRamp_80708d48");

extern "C" void KartGate_SoundCannon_80709150(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80709150)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80709150, KartGate_SoundCannon_80709150, "KartGate_SoundCannon_80709150");

extern "C" void KartGate_SoundBush_8070b09c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8070B09C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8070B09C, KartGate_SoundBush_8070b09c, "KartGate_SoundBush_8070b09c");

extern "C" void KartGate_SoundHorn_807091ac(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(807091AC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807091AC, KartGate_SoundHorn_807091ac, "KartGate_SoundHorn_807091ac");

extern "C" void KartGate_SoundNewLimited_80709980(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80709980)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80709980, KartGate_SoundNewLimited_80709980, "KartGate_SoundNewLimited_80709980");

extern "C" void KartGate_SoundOtherKart_8070c8e4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8070C8E4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8070C8E4, KartGate_SoundOtherKart_8070c8e4, "KartGate_SoundOtherKart_8070c8e4");

bool FarCpuSound_ObjectMuted();  // far_cpu_sound.cpp (armplayBigRacesFarBoxSound)

extern "C" void KartGate_SoundObject_808204fc(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    if (FarCpuSound_ObjectMuted()) { ctx->gpr[3] = 0; return; }  // a far CPU's item box: no break sound (nothing reads the result there)
    MKW_GUEST_NEXT(808204FC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808204FC, KartGate_SoundObject_808204fc, "KartGate_SoundObject_808204fc");

extern "C" void KartGate_VoiceConditional_808646f0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(808646F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808646F0, KartGate_VoiceConditional_808646f0, "KartGate_VoiceConditional_808646f0");

extern "C" void KartGate_VoiceA_80865050(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865050)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865050, KartGate_VoiceA_80865050, "KartGate_VoiceA_80865050");

extern "C" void KartGate_VoiceB_80865138(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865138)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865138, KartGate_VoiceB_80865138, "KartGate_VoiceB_80865138");

extern "C" void KartGate_VoiceCollision_80865448(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865448)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865448, KartGate_VoiceCollision_80865448, "KartGate_VoiceCollision_80865448");

extern "C" void KartGate_VoiceC_808654a8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(808654A8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808654A8, KartGate_VoiceC_808654a8, "KartGate_VoiceC_808654a8");

extern "C" void KartGate_VoiceD_80865518(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865518)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865518, KartGate_VoiceD_80865518, "KartGate_VoiceD_80865518");

extern "C" void KartGate_VoiceE_80865534(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865534)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865534, KartGate_VoiceE_80865534, "KartGate_VoiceE_80865534");

extern "C" void KartGate_VoiceF_808655b4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(808655B4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808655B4, KartGate_VoiceF_808655b4, "KartGate_VoiceF_808655b4");

extern "C" void KartGate_ItemTetherEnd_80798a0c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80798A0C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80798A0C, KartGate_ItemTetherEnd_80798a0c, "KartGate_ItemTetherEnd_80798a0c");

extern "C" void KartGate_ItemHitEvent_8079c3c4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8079C3C4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079C3C4, KartGate_ItemHitEvent_8079c3c4, "KartGate_ItemHitEvent_8079c3c4");

extern "C" void KartGate_ItemLostEvent_8079c6e4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8079C6E4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079C6E4, KartGate_ItemLostEvent_8079c6e4, "KartGate_ItemLostEvent_8079c6e4");

extern "C" void KartGate_ItemTable_807ba9d8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(807BA9D8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807BA9D8, KartGate_ItemTable_807ba9d8, "KartGate_ItemTable_807ba9d8");

extern "C" void KartGate_KillerSetup_8059d97c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8059D97C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8059D97C, KartGate_KillerSetup_8059d97c, "KartGate_KillerSetup_8059d97c");

extern "C" void KartGate_KillerCancel_8059c118(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8059C118)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8059C118, KartGate_KillerCancel_8059c118, "KartGate_KillerCancel_8059c118");

extern "C" void KartGate_SeqSoundShutdown_8009a7c0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8009A7C0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8009A7C0, KartGate_SeqSoundShutdown_8009a7c0, "KartGate_SeqSoundShutdown_8009a7c0");

extern "C" void KartGate_WaveSoundShutdown_800ad5f0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(800AD5F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800AD5F0, KartGate_WaveSoundShutdown_800ad5f0, "KartGate_WaveSoundShutdown_800ad5f0");

extern "C" void KartGate_SoundShutdown_8008f2c0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8008F2C0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8008F2C0, KartGate_SoundShutdown_8008f2c0, "KartGate_SoundShutdown_8008f2c0");

extern "C" void KartGate_Sound3DSetup_8009c410(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8009C410)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8009C410, KartGate_Sound3DSetup_8009c410, "KartGate_Sound3DSetup_8009c410");

extern "C" void KartGate_ItemSlotReset_80798848(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80798848)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80798848, KartGate_ItemSlotReset_80798848, "KartGate_ItemSlotReset_80798848");

// Item::Obj::CheckKartCollision(this, kart, distance only): only a hit goes on to change items. For the exact shape it fills in one
// ball that all items share (*0x809C3628), so one kart at a time; nothing in there waits for another kart.
extern "C" void KartGate_ItemHit_807a14d4(CpuContext* ctx) {
    static std::atomic<bool> busy{false};
    const bool shared = KartWorkers::CurrentThread() >= 0 && ctx->gpr[5] == 0;
    if (shared) while (busy.exchange(true, std::memory_order_acquire)) KartWorkers::Relax();
    MKW_GUEST_NEXT(807A14D4)(ctx);
    if (shared) busy.store(false, std::memory_order_release);
    if (ctx->gpr[3] != 0) KartWorkers::WaitForEarlier();
}
REGISTER_NATIVE_WRAPPER_AS(0x807A14D4, KartGate_ItemHit_807a14d4, "KartGate_ItemHit_807a14d4");

// Item::Manager, from two karts that touched: goes through all thunder clouds for the one to pass on.
extern "C" void KartGate_PassCloud_8079a578(CpuContext* ctx) {
    if (Memory::Read32(Memory::Read32(::GuestRegion::Translate(0x809C3618u)) + 0x254) != 0) KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8079A578)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079A578, KartGate_PassCloud_8079a578, "KartGate_PassCloud_8079a578");

// ObjectsKCLMgr's collision questions (r3 manager, r7 what is known from the last one) first ask the drivable course part the kart is
// on already. The ones near it come from EntityManager::GetNextObjectKCL, which waits by itself.
static void KartGate_CoursePart(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() < 0 || Memory::Read16(ctx->gpr[3] + 4) == 0 || ctx->gpr[7] == 0) return;
    const uint32_t known = Memory::Read32(ctx->gpr[7] + 0x58);
    if (known != 0 && (Memory::Read32(known) & 0x100) != 0 && Memory::Read32(known + 4) != 0) KartWorkers::WaitForEarlier();
}

extern "C" void KartGate_CoursePart_8081be48(CpuContext* ctx) {
    KartGate_CoursePart(ctx);
    MKW_GUEST_NEXT(8081BE48)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BE48, KartGate_CoursePart_8081be48, "KartGate_CoursePart_8081be48");

extern "C" void KartGate_CoursePart_8081bfa0(CpuContext* ctx) {
    KartGate_CoursePart(ctx);
    MKW_GUEST_NEXT(8081BFA0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BFA0, KartGate_CoursePart_8081bfa0, "KartGate_CoursePart_8081bfa0");

extern "C" void KartGate_CoursePart_8081c7c8(CpuContext* ctx) {
    KartGate_CoursePart(ctx);
    MKW_GUEST_NEXT(8081C7C8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C7C8, KartGate_CoursePart_8081c7c8, "KartGate_CoursePart_8081c7c8");

extern "C" void KartGate_CoursePart_8081c958(CpuContext* ctx) {
    KartGate_CoursePart(ctx);
    MKW_GUEST_NEXT(8081C958)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C958, KartGate_CoursePart_8081c958, "KartGate_CoursePart_8081c958");
