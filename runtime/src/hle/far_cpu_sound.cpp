// (ArmPlay big races, armplayBigRacesFarSound, 2026-12-27) the sound part of MKW100's far_cpu.cpp: in races of more than 12,
// Audio::KartActor::Update (PAL 0x807076D0: a kart's engine, road, drift and collision sound logic) runs only for every human and the
// 12 CPU racers nearest the camera (the squared camera distance the game computes for each kart, its ClipInfo at Kart::Player +0x6C,
// +0xC for screen 0). The far field's held sounds (engine, road) stop by themselves; one-shot sounds already playing finish. Sound only:
// the race takes the same course, so linked phones may each pick their own nearest. MKW100 measured +4% at 128 racers, +10% at 255.
// MKW100's draw distance part isn't ported (karts popping in and out, user 2026-12-27). On by default; [video] far_cpu_sound = false
// or ARMPLAY_FAR_SOUND=0 turns it off.
#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "hle/knockout.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_config.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);

namespace {
const uint32_t kRacedata = ::GuestRegion::Translate(0x809BD728u);
constexpr uint32_t kRacerCount = 0x24, kPlayerType = 0x38, kPlayerClip = 0x6C, kClipDistance = 0xC, kActorLink = 0xDC;
constexpr uint32_t kRacers = PlayerSlots::kMaxPlayers, kKeepSound = 12;
bool g_soundOn[kRacers];

bool On() {
    static const bool on = [] {
        if (const char* v = std::getenv("ARMPLAY_FAR_SOUND")) return v[0] != '0';
        return RuntimeConfigFile::Get().videoFarCpuSound.value_or(true);
    }();
    return on;
}
} // namespace

// From kart_loops.cpp's wrapper of Kart::Manager::Update, once a frame before the karts.
void FarCpuSound_Frame(uint32_t mgr) {
    std::fill(std::begin(g_soundOn), std::end(g_soundOn), true);
    const uint32_t rd = Memory::Read32(kRacedata);
    if (!On() || !Memory::IsObjectRam(mgr) || !Memory::IsObjectRam(rd) || WideBytes::Read(rd + kRacerCount) <= 12) return;
    const uint32_t count = std::min<uint32_t>(WideBytes::Read(mgr + 0x24), kRacers);
    const uint32_t players = Memory::Read32(mgr + 0x20);
    static float d2[kRacers], sorted[kRacers];
    uint32_t cpus = 0;
    for (uint32_t i = 0; i < count; ++i) {
        d2[i] = -1;
        const uint32_t player = Memory::Read32(players + 4 * i);
        const uint32_t clip = Memory::IsObjectRam(player) ? Memory::Read32(player + kPlayerClip) : 0;
        if (!Memory::IsObjectRam(clip) || Memory::Read32(rd + MKW100_PlayerSlotOffset(i) + kPlayerType) != 1) continue;
        d2[i] = Memory::ReadFloat32(clip + kClipDistance);
        sorted[cpus++] = d2[i];
    }
    if (cpus <= kKeepSound) return;
    std::nth_element(sorted, sorted + kKeepSound - 1, sorted + cpus);
    const float limit = sorted[kKeepSound - 1];
    for (uint32_t i = 0; i < count; ++i) g_soundOn[i] = d2[i] < 0 || d2[i] <= limit;
}

// Audio::KartActor::Update (this): the racer is Link accessor -> settings +0x10.
extern "C" void FarCpuSound_KartActorUpdate_807076d0(CpuContext* ctx) {
    if (Knockout::GoneKart(ctx->gpr[3] + kActorLink)) return;
    if (On()) {
        const uint32_t accessor = Memory::Read32(ctx->gpr[3] + kActorLink);
        const uint32_t settings = Memory::IsObjectRam(accessor) ? Memory::Read32(accessor) : 0;
        if (Memory::IsObjectRam(settings)) {
            const uint32_t racer = WideBytes::Read(settings + 0x10);
            if (racer < kRacers && !g_soundOn[racer]) return;
        }
    }
    MKW_GUEST_NEXT(807076D0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807076D0, FarCpuSound_KartActorUpdate_807076d0, "FarCpuSound_KartActorUpdate_807076d0");

// (armplayBigRacesFarBoxSound, 2026-12-28) a far CPU racer breaking an item box breaks it silently: the box's break sound
// (Object::StartSoundLimited, sound 0xF4, from Objects::Itembox::OnCollision) was heard for all 99 CPUs, as loud as the
// player's own (user 2026-12-28). The same 12 nearest as above keep theirs; humans always do. local_vs.cpp's item box
// wrapper sets the flag around the collision, kart_gates.cpp's object sound wrapper reads it (karts may run on several
// threads, so it is per thread).
namespace {
thread_local bool t_muteObjectSound = false;
}
bool FarCpuSound_FarKart(uint32_t link) {
    if (!On() || !Memory::IsObjectRam(link)) return false;
    const uint32_t accessor = Memory::Read32(link);
    const uint32_t settings = Memory::IsObjectRam(accessor) ? Memory::Read32(accessor) : 0;
    if (!Memory::IsObjectRam(settings)) return false;
    const uint32_t racer = WideBytes::Read(settings + 0x10);
    return racer < kRacers && !g_soundOn[racer];
}
void FarCpuSound_SetObjectMute(bool mute) { t_muteObjectSound = mute; }
bool FarCpuSound_ObjectMuted() { return t_muteObjectSound; }
