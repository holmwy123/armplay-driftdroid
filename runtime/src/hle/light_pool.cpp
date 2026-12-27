// mkw100: scene lights for races of more than 12 players.
//
// The race's LightMgrHolder (Pulsar 3D/Scn/Light.hpp) builds its pool of Light objects once,
// LoadBLIGHT (0x80561988): one per light object of the scene's EGG::LightMgr past the first 16,
// each with light set id index + 8 as a signed byte, so the pool cannot pass 120. Every kart takes
// two (Kart::Player::Init, 0x8058E22C, through ScnMgr::AcquireLight 0x80565630), and items take
// more: 48 karts fit, 64 got a null Light and called through it.
//
// A kart's light follows the light number (0 to 7) of the road tile under it (Kart::Link::SetLightObjIdx, 0x8059197C). When karts
// past 48 shared lights, the last kart's tile lit all who shared: at 10,000 racers the last ones start side by side, reached
// a yellow lit part of Daisy Circuit together, and the whole field turned yellow at once (25.12.2026).
//
// Past 48 racers the first 12, the local players among them, keep two real lights each. Every other kart gets a Light object of its
// own that is not in the pool: a copy of one real light that lights nothing, so what the game writes to it does no harm. Eight
// more real lights stay at one light number each, and the kart's models take the light set of the one for its tile. (The scene's own sets 0 to 7
// would not do: they have the light of each number, but all the ambient colour of number 0.) Two things are missing for these
// karts: the soft change from one light to the next, and getting darker by ink.
//
// The game writes a model's light set into the model file's materials (0x8055D920). Past 255 racers all with the same character and
// vehicle share that file (kart_archive_share.cpp), so the last write lit them all: with a light for each kart, every one that came to
// another tile made all of them flash. So the light set is chosen when a kart's model is drawn: LightPool::Drawing tells
// which model it is, and nw4r::g3d::G3DState::LoadLightSet (0x80063FE0) gets the light set of that kart's light.
//
// The rest of the pool is for items. With more than 12 players an AcquireLight that finds the pool empty hands out a light
// already in use, round robin over the acquired list, those of karts only if there is no other. Shared handouts are counted per light,
// and a ReleaseLight (0x80561404, item code only) of a shared light drops one share instead of
// putting a light that is still in use back on the free list. Up to 12 players nothing here
// changes the game's behaviour.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "light_pool.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

const uint32_t kLightRacedataGlobal = ::GuestRegion::Translate(0x809BD728u);// RaceConfig::spInstance
constexpr uint32_t kLightPlayerCount = 0x24;           // u8, race scenario player count
constexpr uint32_t kLightInlinePlayers = 12;
// LightMgrHolder: nw4r::ut::List acquiredLightsList at 0x0 (head, tail, u16 count, u16 link offset)
constexpr uint32_t kAcquiredHead = 0x0;
constexpr uint32_t kAcquiredCount = 0x8;
constexpr uint32_t kAcquiredLinkOffset = 0xA;
constexpr uint32_t kLinkNext = 0x4;  // nw4r::ut::Link {prev, next}

// Extra owners of each shared light, for the current holder; one holder per scene.
std::unordered_map<uint32_t, uint32_t> g_sharedLights;
uint32_t g_nextShared = 0;
MKW_SAVE_STATE(g_sharedLights, g_nextShared);

constexpr uint32_t kLightPoolKarts = 48;     // so many karts fit in the game's pool
constexpr uint32_t kLightKeepKarts = 12;     // past that, so many keep real ones
constexpr uint32_t kLightSize = 0x58;
const uint32_t kLightNew = ::GuestRegion::Translate(0x80229DCCu);// operator new(size), the current heap
const uint32_t kLightInit = ::GuestRegion::Translate(0x80560648u);// (Light*, number, also its scene light and ambient colour)
constexpr uint32_t kLightNumbers = 8;
const uint32_t kLightModelSet = ::GuestRegion::Translate(0x8055D920u);// (ModelDirector*, s8 light set): for all its materials
constexpr uint32_t kLightModelLight = 0x40;  // ModelDirector: the Light it was given
// Light
constexpr uint32_t kLightSet = 0x10, kLightManager = 0x14, kLightNumberBefore = 0x20, kLightNumber = 0x21, kLightColour = 0x44, kLightAmbient = 0x48, kLightShown = 0x4C;

std::unordered_set<uint32_t> g_realKartLights;                       // real ones that belong to a kart
struct OwnLight { std::vector<uint32_t> plain; uint32_t number = kLightNumbers; };  // its one-material models; the number shown, none yet
std::unordered_map<uint32_t, OwnLight> g_ownLights;
std::unordered_map<uint32_t, uint32_t> g_drawLights;              // ScnObj of a kart's model -> the kart's light
thread_local uint32_t t_drawLight = 0;
uint32_t g_numberLights[kLightNumbers] = {};                     // the real light for each number
bool g_numberLightSet[kLightNumbers] = {};                       // has its colours: the course's are there by the first use
std::mutex g_ownLightsLock;
uint32_t g_lightTemplate = 0, g_lightKarts = 0;                  // the real light ours are copies of; karts so far
bool g_kartInit = false;                                         // inside Kart::Player::Init,
uint32_t g_kartInitLights = 0, g_kartInitOwn = 0;                // so many lights so far, and the one of ours
MKW_SAVE_STATE(g_realKartLights, g_ownLights, g_drawLights, g_numberLights, g_numberLightSet, g_lightTemplate, g_lightKarts, g_kartInit,
               g_kartInitLights, g_kartInitOwn);

uint32_t LightPlayers() {
    const uint32_t racedata = Memory::Read32(kLightRacedataGlobal);
    return racedata != 0 ? WideBytes::Read(racedata + kLightPlayerCount) : 0;
}
// ModelDirector: {ScnObj*, type}* of its two models. With type 4 at +0x10 an object there keeps the light set itself (0x8055D920);
// the others read it from the file.
constexpr uint32_t kLightHolders[] = {0x14, 0x18};
constexpr uint32_t kLightPlainHolder = 0x10, kLightPlainType = 4;
uint32_t LightRead(uint32_t address) { return Memory::IsObjectRam(address) ? Memory::Read32(address) : 0; }

// ModelDirector `model` was given `light`.
void LightNoteModel(uint32_t model, uint32_t light) {
    const std::lock_guard lock(g_ownLightsLock);
    const auto own = g_ownLights.find(light);
    const bool karts = own != g_ownLights.end() || g_realKartLights.contains(light);
    for (const uint32_t at : kLightHolders) {
        const uint32_t object = LightRead(LightRead(model + at));
        if (object == 0) continue;
        if (karts) g_drawLights[object] = light;
        else g_drawLights.erase(object);  // an item with a light of its own now
    }
    if (own == g_ownLights.end()) return;
    const uint32_t plain = LightRead(model + kLightPlainHolder);
    if (plain == 0 || LightRead(plain + 4) != kLightPlainType || LightRead(plain) == 0) return;
    std::vector<uint32_t>& models = own->second.plain;
    if (std::find(models.begin(), models.end(), model) == models.end()) models.push_back(model);
}
void LightForgetAll() {
    const std::lock_guard lock(g_ownLightsLock);
    g_ownLights.clear();
    g_drawLights.clear();
}
bool ManyPlayers() { return LightPlayers() > kLightInlinePlayers; }

void LightCall(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4, uint32_t r5 = 0) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    ctx->gpr[5] = r5;
    InvokeIndirectCpu(function, ctx);
    const uint32_t result = ctx->gpr[3];
    *ctx = saved;
    ctx->gpr[3] = result;
}

// A new Light like g_lightTemplate; 0 without memory.
uint32_t LightOfOurOwn(CpuContext* ctx) {
    const uint32_t before = ctx->gpr[3];
    LightCall(ctx, kLightNew, kLightSize, 0);
    const uint32_t light = ctx->gpr[3];
    ctx->gpr[3] = before;
    if (light == 0) return 0;
    for (uint32_t i = 0; i < kLightSize; i += 4) Memory::Write32(light + i, Memory::Read32(g_lightTemplate + i));
    Memory::Write8(light + kLightSet, Memory::Read8(g_numberLights[0] + kLightSet));
    const std::lock_guard lock(g_ownLightsLock);
    g_ownLights[light] = {};
    return light;
}

} // namespace

void LightPool::Show(CpuContext* ctx, uint32_t light, uint32_t number) {
    static std::vector<uint32_t> models;
    {
        const std::lock_guard lock(g_ownLightsLock);
        const auto own = g_ownLights.find(light);
        if (own == g_ownLights.end() || number >= kLightNumbers || own->second.number == number) return;
        own->second.number = number;
        models = own->second.plain;
    }
    const uint32_t r3 = ctx->gpr[3];
    if (!g_numberLightSet[number]) {
        g_numberLightSet[number] = true;
        LightCall(ctx, kLightInit, g_numberLights[number], number, 1);
        Memory::Write8(g_numberLights[number] + kLightNumberBefore, uint8_t(number));  // nothing to change softly to
    }
    const uint32_t set = Memory::Read8(g_numberLights[number] + kLightSet);
    Memory::Write8(light + kLightSet, uint8_t(set));
    // The colours the game's Light::Update would end at: effects of the kart take them from here (0x805B06B0).
    const uint32_t manager = Memory::Read32(light + kLightManager);
    const uint32_t scene = Memory::Read32(Memory::Read32(manager + 0xC) + 4 * number);
    const uint32_t ambient = Memory::Read32(Memory::Read32(manager + 0x10) + 8 * number);
    Memory::Write32(light + kLightColour, Memory::Read32(scene + 0x2C));
    Memory::Write32(light + kLightAmbient, ambient);
    Memory::Write32(light + kLightShown, ambient);
    // An item it held may have a light of its own by now.
    for (const uint32_t model : models) if (Memory::Read32(model + kLightModelLight) == light) LightCall(ctx, kLightModelSet, model, uint32_t(int32_t(int8_t(set))));
    ctx->gpr[3] = r3;
}

LightPool::Drawing::Drawing(uint32_t object, uint32_t task) : before(t_drawLight) {
    if (task != 6 && task != 7) return;  // G3DPROC_DRAW_OPA, G3DPROC_DRAW_XLU
    const std::lock_guard lock(g_ownLightsLock);
    const auto at = g_drawLights.find(object);
    t_drawLight = at != g_drawLights.end() ? at->second : 0;
}
LightPool::Drawing::~Drawing() { t_drawLight = before; }

// nw4r::g3d::ScnMdlSimple::G3dProc(this, task, param, info). ScnMdl's (0x80074770) has its wrapper in race_heap.cpp.
extern "C" void LightPool_SimpleG3dProc_800714b0(CpuContext* ctx) {
    const LightPool::Drawing drawing(ctx->gpr[3], ctx->gpr[4]);
    MKW_GUEST_NEXT(800714B0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800714B0, LightPool_SimpleG3dProc_800714b0, "LightPool_SimpleG3dProc_800714b0");

// nw4r::g3d::G3DState::LoadLightSet(light set, ...), called for each material as it is loaded (0x80064B30); -1: none.
extern "C" void LightPool_LoadLightSet_80063fe0(CpuContext* ctx) {
    if (t_drawLight != 0 && int32_t(ctx->gpr[3]) >= 0) ctx->gpr[3] = Memory::Read8(t_drawLight + kLightSet);
    MKW_GUEST_NEXT(80063FE0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80063FE0, LightPool_LoadLightSet_80063fe0, "LightPool_LoadLightSet_80063fe0");

// LightMgrHolderRace::__dt: menus follow, with other models at the same addresses.
extern "C" void LightPool_Destroy_80561ec0(CpuContext* ctx) {
    LightForgetAll();
    MKW_GUEST_NEXT(80561EC0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561EC0, LightPool_Destroy_80561ec0, "LightPool_Destroy_80561ec0");
extern "C" void LightPool_MenuCtor_80561b18(CpuContext* ctx) {
    LightForgetAll();
    MKW_GUEST_NEXT(80561B18)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561B18, LightPool_MenuCtor_80561b18, "LightPool_MenuCtor_80561b18");

// Kart::Player::Init: takes two lights, then loads the kart's models with the first.
extern "C" void LightPool_KartInit_8058e22c(CpuContext* ctx) {
    g_kartInit = LightPlayers() > kLightPoolKarts;
    g_kartInitLights = g_kartInitOwn = 0;
    if (g_kartInit) ++g_lightKarts;
    MKW_GUEST_NEXT(8058E22C)(ctx);
    g_kartInit = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x8058E22C, LightPool_KartInit_8058e22c, "LightPool_KartInit_8058e22c");

// ModelDirector::SetLight(this, light): notes the models of a light of ours.
extern "C" void LightPool_SetLight_8055f2b4(CpuContext* ctx) {
    if (LightPlayers() > kLightPoolKarts) LightNoteModel(ctx->gpr[3], ctx->gpr[4]);
    MKW_GUEST_NEXT(8055F2B4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8055F2B4, LightPool_SetLight_8055f2b4, "LightPool_SetLight_8055f2b4");

// LightMgrHolder::__ct (race and menu): a new pool, so no light is shared yet.
extern "C" void LightMgrHolder_Ctor_80561688(CpuContext* ctx) {
    g_sharedLights.clear();
    g_nextShared = 0;
    g_realKartLights.clear();
    LightForgetAll();
    g_lightTemplate = g_lightKarts = 0;
    std::fill(std::begin(g_numberLightSet), std::end(g_numberLightSet), false);
    MKW_GUEST_NEXT(80561688)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561688, LightMgrHolder_Ctor_80561688, "LightMgrHolder_Ctor_80561688");

// LightMgrHolder::AcquireLight(this): the first free Light, or null.
extern "C" void LightMgrHolder_AcquireLight_80561398(CpuContext* ctx) {
    const uint32_t holder = ctx->gpr[3];
    const bool forKart = g_kartInit && g_kartInitLights < 2;
    if (forKart) ++g_kartInitLights;
    const bool ours = forKart && g_lightKarts > kLightKeepKarts;
    if (ours && g_lightTemplate != 0) {
        if (g_kartInitOwn == 0) g_kartInitOwn = LightOfOurOwn(ctx);  // both of the kart's
        if (g_kartInitOwn != 0) {
            ctx->gpr[3] = g_kartInitOwn;
            return;
        }
    }
    MKW_GUEST_NEXT(80561398)(ctx);
    if (forKart && ctx->gpr[3] != 0) g_realKartLights.insert(ctx->gpr[3]);
    if (ours && g_lightTemplate == 0 && ctx->gpr[3] != 0) {
        const uint32_t first = ctx->gpr[3];
        bool enough = true;
        for (uint32_t& light : g_numberLights) {
            ctx->gpr[3] = holder;
            MKW_GUEST_NEXT(80561398)(ctx);
            light = ctx->gpr[3];
            if (light == 0) enough = false;
            else g_realKartLights.insert(light);
        }
        ctx->gpr[3] = first;
        if (enough) {
            g_lightTemplate = first;
            if (const uint32_t light = LightOfOurOwn(ctx); light != 0) ctx->gpr[3] = g_kartInitOwn = light;
        }
        RT_LOGF("light-pool", "%u racers: past the first %u %s\n", LightPlayers(), kLightKeepKarts,
                enough ? "every kart has a light of its own" : "karts share lights, the pool is too small");
    }
    if (ctx->gpr[3] != 0 || !ManyPlayers()) {
        return;
    }
    const uint32_t count = Memory::Read16(holder + kAcquiredCount);
    if (count == 0) {
        return;
    }
    const uint32_t offset = Memory::Read16(holder + kAcquiredLinkOffset);
    uint32_t light = Memory::Read32(holder + kAcquiredHead);
    std::vector<uint32_t> all, free;  // free: not a kart's
    for (; light != 0 && all.size() < count; light = Memory::Read32(light + offset + kLinkNext)) {
        all.push_back(light);
        if (!g_realKartLights.contains(light)) free.push_back(light);
    }
    const std::vector<uint32_t>& from = free.empty() ? all : free;
    light = from.empty() ? 0 : from[g_nextShared++ % from.size()];
    if (light != 0) {
        ++g_sharedLights[light];
    }
    ctx->gpr[3] = light;
}
REGISTER_NATIVE_WRAPPER_AS(0x80561398, LightMgrHolder_AcquireLight_80561398, "LightMgrHolder_AcquireLight_80561398");

// LightMgrHolder::ReleaseLight(this, light)
extern "C" void LightMgrHolder_ReleaseLight_80561404(CpuContext* ctx) {
    {
        const std::lock_guard lock(g_ownLightsLock);
        if (g_ownLights.contains(ctx->gpr[4])) return;
    }
    const auto shared = g_sharedLights.find(ctx->gpr[4]);
    if (shared != g_sharedLights.end()) {
        if (--shared->second == 0) {
            g_sharedLights.erase(shared);
        }
        return;
    }
    MKW_GUEST_NEXT(80561404)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561404, LightMgrHolder_ReleaseLight_80561404, "LightMgrHolder_ReleaseLight_80561404");
