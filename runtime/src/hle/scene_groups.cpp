// mkw100: scene group capacity for races of more than 12 players.
//
// ScnMgr::CreateScnGroup (0x80562444) builds each of the race scene's model groups with
// nw4r::g3d::ScnGroup::Construct (0x8006E390: allocator, u32* size, max children) and a fixed 768
// children. ScnGroup::Insert (0x8006EB60) returns false once a group holds that many, and the model
// is then never drawn. In a 100-CPU race (course 0x08) both of the race's groups reached 768 and
// at least 400 inserts failed, from ScnMgr::InsertModelDirectorInScn and 0x80563A14: racers were
// invisible. At 12 players none failed.
//
// For more than 12 players the capacity is scaled by players / 12, twice over (12,800 at 100,
// 4 bytes each). Players / 12 alone still filled up: with items out, a 160-racer Retro Rewind
// session turned away 13,000 models and a 255-racer one 3,000, and a bomb went off with no blast.
// Up to 12 players the group is built unchanged.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "kart_workers.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t kScnStockPlayers = 12;
constexpr uint32_t kScnStockChildren = 768;      // the constant in 0x80562444
const uint32_t kScnRacedata = ::GuestRegion::Translate(0x809BD728u);// Racedata*, u8 player count at +0x24

bool gInCreateScnGroup = false;  // game thread only
std::vector<uint32_t> gSceneGroups;  // the scene's ScnGroups, for ScnGroups_Check
MKW_SAVE_STATE(gSceneGroups);

uint32_t ScnPlayerCount() {
    const uint32_t racedata = Memory::Read32(kScnRacedata);
    return racedata == 0 ? 0 : WideBytes::Read(racedata + 0x24);
}

// ScnMgrMii (vtable 0x808B6920) is the scene MiiRenderMgr draws its Mii models in: in a race one
// ModelDirector and one MiiHeadsModel whose Mii is switched (MiiRenderMgr::InitRaceModels), so its
// size does not depend on the racer count. It is built in MiiRenderMgr's own heap, which the race
// heap fallback (race_heap.cpp) does not cover: scaled for 512 racers its root asked that heap for
// 404,964 bytes, got none, and the race crashed at its first Mii model (r1k-512y). It keeps the
// stock sizes; every other scene manager (race, menu) is scaled as before.
const uint32_t kScnMgrMiiVtable = ::GuestRegion::Translate(0x808B6920u);

bool ScaledScnMgr(uint32_t scnMgr) {
    return scnMgr != 0 && Memory::Read32(scnMgr) != kScnMgrMiiVtable;
}

} // namespace

extern "C" void ScnMgr_CreateScnGroup_80562444(CpuContext* ctx) {
    gInCreateScnGroup = ScaledScnMgr(ctx->gpr[3]);
    MKW_GUEST_NEXT(80562444)(ctx);
    gInCreateScnGroup = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x80562444, ScnMgr_CreateScnGroup_80562444, "ScnMgr_CreateScnGroup_80562444");

extern "C" void ScnGroup_Construct_8006e390(CpuContext* ctx) {
    const uint32_t players = ScnPlayerCount();
    if (gInCreateScnGroup && ctx->gpr[5] == kScnStockChildren && players > kScnStockPlayers) {
        ctx->gpr[5] = 2 * kScnStockChildren * players / kScnStockPlayers;
    }
    MKW_GUEST_NEXT(8006E390)(ctx);
    if (gInCreateScnGroup && ctx->gpr[3] != 0) gSceneGroups.push_back(ctx->gpr[3]);
}
REGISTER_NATIVE_WRAPPER_AS(0x8006E390, ScnGroup_Construct_8006e390, "ScnGroup_Construct_8006e390");

// ScnMgr::InitImpl (0x80562180) builds the scene's root with nw4r::g3d::ScnRoot::Construct
// (0x8006F1A0: allocator, u32* size, max children, max gathered scene objects, lights...) and a
// fixed 768 / 768. The second is the size of the per-frame draw lists (opaque and translucent)
// that ScnRoot::GatherDrawScnObj fills with every visible object; past it, objects are silently
// not drawn. With 100 racers in front of the camera their karts, drivers, wheels and shadows took
// all 768 places and the course models after them were dropped (the track vanished looking
// forward and came back looking backward). Both are scaled by players / 12 like the groups.
namespace {
bool gInScnMgrInit = false;  // game thread only
constexpr uint32_t kScnRootStockObjects = 768;  // the constants in 0x80562180
} // namespace

extern "C" void ScnMgr_InitImpl_80562180(CpuContext* ctx) {
    if (ctx->lr == ::GuestRegion::Translate(0x805B3B20u)) gSceneGroups.clear();  // from ScnMgrRace::Init; a scene's other managers come after it
    gInScnMgrInit = ScaledScnMgr(ctx->gpr[3]);
    MKW_GUEST_NEXT(80562180)(ctx);
    gInScnMgrInit = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x80562180, ScnMgr_InitImpl_80562180, "ScnMgr_InitImpl_80562180");

extern "C" void ScnRoot_Construct_8006f1a0(CpuContext* ctx) {
    const uint32_t players = ScnPlayerCount();
    if (gInScnMgrInit && players > kScnStockPlayers) {
        if (ctx->gpr[5] == kScnRootStockObjects) {
            ctx->gpr[5] = kScnRootStockObjects * players / kScnStockPlayers;
        }
        if (ctx->gpr[6] == kScnRootStockObjects) {
            ctx->gpr[6] = kScnRootStockObjects * players / kScnStockPlayers;
        }
    }
    MKW_GUEST_NEXT(8006F1A0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8006F1A0, ScnRoot_Construct_8006f1a0, "ScnRoot_Construct_8006f1a0");

// A model a full group turned away is never drawn (an item on the ground can then be invisible
// yet still collide); counted in the log so a full group shows up.
// ScnGroup::Insert(group, index, obj) fails when index > the group's count (+0xE4), the count reached
// its size (+0xE0), obj is null or obj is in a group already (its parent, +4). The last is the stock
// menus' own doing and harmless: RendererMenu::DrawModels inserts its scene's group 0 again each frame
// (ScnMgr::InsertGroup 0x80564140, from 0x8059F4A8) while it is still in (it stays drawn). It used to
// fill the log as "group full" (test others-ww-d), so only the other failures are counted.
extern "C" void ScnGroup_Insert_8006eb60(CpuContext* ctx) {
    const uint32_t group = ctx->gpr[3], index = ctx->gpr[4], obj = ctx->gpr[5], caller = ctx->lr;
    const uint32_t size = Memory::Read32(group + 0xE0), count = Memory::Read32(group + 0xE4);
    const bool inAGroup = obj != 0 && Memory::Read32(obj + 4) != 0;
    MKW_GUEST_NEXT(8006EB60)(ctx);
    if (ctx->gpr[3] != 0 || inAGroup) return;
    static uint32_t failed = 0;
    if (failed < 12) {
        const char* why = obj == 0 ? "no model" : count >= size ? "group full" : "index past the group's count";
        RT_LOGF("scene", "a model could not join scene group %08X (%s: index %u, %u of %u, model %08X, from %08X)\n",
                group, why, index, count, size, obj, caller);
    }
    if ((failed++ % 1000) == 0) {
        RT_LOGF("scene", "a model could not join its scene group (it is not drawn); %u so far\n", failed);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8006EB60, ScnGroup_Insert_8006eb60, "ScnGroup_Insert_8006eb60");

// ScnGroup::Remove(group, index) (0x8006ECF0) moves every model behind the one taken out up by one place.
// Loading a race hides each racer's unused models, one by one near the front of a group with several per
// racer: half a minute at 10240 racers (23.12.2026). The same with one move of the whole rest.
extern "C" void ScnGroup_Remove_8006ecf0(CpuContext* ctx) {
    const uint32_t group = ctx->gpr[3], index = ctx->gpr[4];
    if (index >= Memory::Read32(group + 0xE4) || !WideBytes::Enabled()) {
        MKW_GUEST_NEXT(8006ECF0)(ctx);
        return;
    }
    const uint32_t model = Memory::Read32(Memory::Read32(group + 0xDC) + 4 * index);
    ctx->gpr[3] = model;  // its G3dProc: it leaves `group`
    ctx->gpr[4] = 0x10003;
    ctx->gpr[5] = 0;
    ctx->gpr[6] = group;
    InvokeIndirectCpu(Memory::Read32(Memory::Read32(model) + 0xC), ctx);
    const uint32_t left = Memory::Read32(group + 0xE4) - 1;
    if (left > index) {
        const uint32_t place = Memory::Read32(group + 0xDC) + 4 * index, bytes = 4 * (left - index);
        uint8_t* models = Memory::GetPointer(place, bytes + 4);
        std::memmove(models, models + 4, bytes);
    }
    Memory::Write32(group + 0xE4, left);
    ctx->gpr[3] = model;
}
REGISTER_NATIVE_WRAPPER_AS(0x8006ECF0, ScnGroup_Remove_8006ecf0, "ScnGroup_Remove_8006ecf0");

// ModelDirector::ToggleVisible(this, on) takes a model out of its two scene groups (one per screen buffer, drawn in turn) or puts
// it back at the end. All karts share those lists. With karts on several threads (kart_loops.cpp) two at once left models in twice
// and others not at all: after a knockout hid 1000 of 10000 karts, others lost their kart or driver every second frame
// (25.12.2026). So a kart about to change the lists waits for the karts before it; the lists then are in the game's own order too.
extern "C" void ScnGroups_ToggleVisible_8055c9f0(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() >= 0) {
        const uint32_t flags = Memory::Read32(ctx->gpr[3] + 4), on = ctx->gpr[4];
        const bool visible = (flags & 0x00200000) != 0, isOut = (flags & 0x01000000) != 0;
        if (on != uint32_t(visible) && (on != 0) == isOut) KartWorkers::WaitForEarlier();
    }
    MKW_GUEST_NEXT(8055C9F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8055C9F0, ScnGroups_ToggleVisible_8055c9f0, "ScnGroups_ToggleVisible_8055c9f0");

// MKW100_TEST_SCENE_LISTS=1 (tests, from kart_loops.cpp): every 60 frames, whether a model is in a group twice or is listed in a group
// that is no longer its parent. Race results do not show that; the models only go missing on screen.
void ScnGroups_Check() {
    static const bool on = std::getenv("MKW100_TEST_SCENE_LISTS") != nullptr;
    static uint32_t frames = 0, checks = 0, wrong = 0;
    if (!on || ++frames % 60 != 0) return;
    static std::vector<uint32_t> models;
    uint32_t listed = 0;
    for (const uint32_t group : gSceneGroups) {
        const uint32_t list = Memory::Read32(group + 0xDC), count = Memory::Read32(group + 0xE4);
        models.clear();
        uint32_t strangers = 0;
        for (uint32_t i = 0; i < count; ++i) {
            models.push_back(Memory::Read32(list + 4 * i));
            strangers += Memory::Read32(models.back() + 4) != group;
        }
        std::sort(models.begin(), models.end());
        const uint32_t twice = count - uint32_t(std::unique(models.begin(), models.end()) - models.begin());
        listed += count;
        if ((twice != 0 || strangers != 0) && wrong++ < 20) {
            RT_LOGF("scene", "WRONG model list %08X: %u models, %u in it twice, %u of another group\n", group, count, twice, strangers);
        }
    }
    if (++checks % 10 == 0) RT_LOGF("scene", "model lists checked %u times, %u wrong; now %u groups, %u models\n", checks, wrong, uint32_t(gSceneGroups.size()), listed);
}
