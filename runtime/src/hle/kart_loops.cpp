// mkw100: Kart::Manager::Update (0x8058FFE8) as native loops, the karts on several threads.
// (ArmPlay big races, armplayBigRacesKartThreads, 2026-12-27: ported; its PAL addresses translated (GuestRegion::Translate), the
// wrapper of 0x8058FFE8 that far_cpu.cpp has in MKW100 is at the end of this file, without far_cpu's culling, which isn't ported)
//
// The game updates its karts in three loops: a reset, Kart::Player::UpdateKartSub (0x8058EEB4: input, AI,
// movement) for every kart, then Kart::Player::Update2 (0x8058EEBC: physics, course and kart collision) for
// every kart. The last two are half of the game thread in the biggest races (docs/mkw100/parallel-karts.md). Here
// they run from native code in the same order with the same calls, so that
//  - an MKW100_ACCESS_TRACE build knows which kart every guest access belongs to and can list what karts
//    touch of each other (kart_access_trace.cpp);
//  - karts that do not touch each other can run on several threads.
//
// How the loops run on several threads (kart_workers.h keeps every kart's view that of the game's order):
//  - Which karts wait for which: EntityManager_KartPairs. A kart moves another one only after the search, or through an item or a
//    course object both are at. In the first loop CPU drivers also look at karts elsewhere: KartLoops_DriverPairs.
//  - UpdateSlipStream (0x80586FA8) looks at every kart, but only for the kart that Raceinfo +0x38 names: that one runs alone.
//  - A helper thread has its own CPU context, guest stack, search results and copy of the scratch memory (kart_scratch.h).
//  - Sounds, effects, items and random numbers wait for the karts before (kart_gates.cpp).
//  - A CPU driver at a route point asks where on the road all others are heading (0x8073C394): KartLoops_RoutePlace answers from notes.
//  - Karts can share scene lights (light_pool.cpp) and changing one's models calls the game, so lights are set after the loop.
//  - The last kart runs on the game's thread after all others, so shared scratch memory ends up as the game leaves it.
//  - Two karts that both touch a third one keep their order too (KartLoops_Neighbours): float sums in another order differ.
//  - The search for shared memory (kart_access_trace.cpp) covered parts of one race with 255 karts. A gap it did not meet would
//    show more often with more karts. Online the loops stay on one thread, always.
// MKW100_TEST_KART_PHASES=1/2/3: only the first loop / the second / both (default) in parallel.
//
// On by default ([local_vs] several_cores, F10). It runs where KartLoops_MayShare says so: offline GP and VS races of more than 12 in
// the base game. Everywhere else the game's own function runs.
// Tests: MKW100_TEST_KART_THREADS=<n> sets the number of threads, 1 for none; MKW100_TEST_KART_LOOPS=1 runs the native loops on one
// thread (the race must come out the same); an MKW100_ACCESS_TRACE build always uses them, and records race frames as
// MKW100_TEST_KART_TRACE says.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "abi_bridge.h"
#include "guest_abi/access_trace.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "light_pool.h"
#include "memory.h"
#include "runtime_config.h"
#include "mod_build.h"
#include "netplay.h"
#include "runtime_log.h"
#include "teams.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

void GxSendKartDmaWrites();  // gx_objects.cpp

[[clang::require_constant_initialization]] thread_local uint32_t t_kartScratch = 0;  // guest_abi/kart_scratch.h

namespace AccessTrace {  // kart_access_trace.cpp
void KartPlan(const uint8_t* ordered, uint32_t count);
void KartOrdered();
}  // namespace AccessTrace
// entity_manager.cpp
void EntityManager_OwnResults(int thread, bool on);
void EntityManager_KartPairs(const std::vector<uint32_t>& units, std::vector<std::pair<uint32_t, uint32_t>>& pairs);
void KartSums_Note(uint32_t phase, uint32_t players, uint32_t count);  // kart_sums.cpp, tests only
void ScnGroups_Check();                                                 // scene_groups.cpp, tests only

void OS_HLE_RescheduleAfterKartLoop(CpuContext* cpu);  // os_scheduler.cpp

namespace {

constexpr uint32_t KartLoops_Players = 0x20;           // Kart::Manager: Kart::Player**
constexpr uint32_t KartLoops_Count = 0x24;             // u8, kept wide past 255
constexpr uint32_t KartLoops_FrameSize = 0x30;         // the guest function's stack frame
const uint32_t KartLoops_PowTimer = ::GuestRegion::Translate(0x809C189Au);    // s16, counted down by Kart::Damage::UpdatePOWParams
const uint32_t KartLoops_PowActive = ::GuestRegion::Translate(0x809C1898u);   // u8
const uint32_t KartLoops_CameraMgr = ::GuestRegion::Translate(0x809C19B8u);   // RaceCameraMgr*
const uint32_t KartLoops_Raceinfo = ::GuestRegion::Translate(0x809BD730u);    // Raceinfo*: race frames at +0x20

std::atomic<bool> g_kartAllowed{true};

// How many threads run karts. More than six gained nothing (docs/mkw100/parallel-karts.md), and the graphics thread and the sound need
// a core too: of the real cores, taken as half of the threads the PC has, one stays free. The trace build notes who touches what in
// the game's order, so it stays on one thread.
int KartLoops_Threads() {
    static const int forced = [] {
        const char* v = std::getenv("MKW100_TEST_KART_THREADS");
        return AccessTrace::kEnabled ? 1 : v == nullptr ? 0 : std::clamp(std::atoi(v), 1, 16);
    }();
#if defined(__ANDROID__)
    // (armplayBigRacesPhoneKartThreads) a phone: its cores are real cores (no second thread per core), and the game thread, the graphics
    // thread and the sound need some: up to 4 threads for the karts (the game thread one of them), at most half of the cores.
    // [video] kart_threads overrides (1: all on the game thread)
    static const int own = [] {
        const uint32_t set = RuntimeConfigFile::Get().videoKartThreads.value_or(0);
        return set != 0 ? std::clamp(int(set), 1, 8) : std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 4);
    }();
#else
    static const int own = std::clamp(int(std::thread::hardware_concurrency()) / 2 - 1, 1, 6);
#endif
#if defined(MKW_GUEST_STATE_GLOBAL)
    // (armplayBigRacesKartThreads) Android and Switch keep the guest's current context, dispatch memos and NI mirror in plain globals
    // (ppc_isa_config.h: a thread_local is an out-of-line call there), so guest code runs on one thread only: the karts too
    return 1;
#endif
    return forced != 0 ? forced : g_kartAllowed.load() ? own : 1;
}
// MKW100_TEST_KART_TRACE_PLAN=1 in the recorder build: the loops as a helper thread runs them, but on this one, in order; recorded
// are only accesses of two karts that neither the plan nor a wait keeps in order. Each is a possible difference between runs.
bool KartLoops_CheckPlan() {
    static const bool check = AccessTrace::kEnabled && std::getenv("MKW100_TEST_KART_TRACE_PLAN") != nullptr;
    return check;
}
bool KartLoops_Parallel(int phase) {
    static const int phases = [] {
        const char* v = std::getenv("MKW100_TEST_KART_PHASES");
        return v != nullptr ? std::atoi(v) : 3;
    }();
    return (KartLoops_Threads() > 1 || KartLoops_CheckPlan()) && (phases >> phase & 1) != 0;
}

bool KartLoops_Forced() {
    static const bool on = [] {
        const char* v = std::getenv("MKW100_TEST_KART_LOOPS");
        return AccessTrace::kEnabled || (v != nullptr && std::atoi(v) > 0);
    }();
    return on;
}

// Whether this frame is recorded: MKW100_TEST_KART_TRACE=<first race frame>,<every>,<how many>.
struct KartTracePlan {
    uint32_t first = 300, every = 120, frames = 10, done = 0;
};
KartTracePlan& KartLoops_Plan() {
    static KartTracePlan plan = [] {
        KartTracePlan p;
        if (const char* v = std::getenv("MKW100_TEST_KART_TRACE")) std::sscanf(v, "%u,%u,%u", &p.first, &p.every, &p.frames);
        if (p.every == 0) p.every = 1;
        return p;
    }();
    return plan;
}
bool KartLoops_RecordFrame() {
    if (!AccessTrace::kEnabled) return false;
    const KartTracePlan& p = KartLoops_Plan();
    const uint32_t info = Memory::Read32(KartLoops_Raceinfo);
    const uint32_t frame = Memory::IsObjectRam(info) ? Memory::Read32(info + 0x20) : 0;
    return p.done < p.frames && frame >= p.first && (frame - p.first) % p.every == 0;
}

// One of the game's two loops. The guest reads the count again for every kart, and so does this.
template <typename Call>
void KartLoops_ForEach(CpuContext* ctx, uint32_t mgr, bool record, int phase, uint32_t returnAddress, Call call) {
    const uint32_t players = Memory::Read32(mgr + KartLoops_Players);
    if (record) AccessTrace::KartPhase(phase, ctx->gpr[1]);
    for (uint32_t i = 0; i < WideBytes::Read(mgr + KartLoops_Count); ++i) {
        ctx->gpr[3] = Memory::Read32(players + 4 * i);
        ctx->lr = returnAddress;
        if (record) AccessTrace::KartBegin(int(i));
        call(ctx);
        if (record) AccessTrace::KartEnd();
    }
}

using KartLoops_Guest = void (*)(CpuContext*);

// Guest memory of the helper threads (region MKW100_KART_THREADS in memory.cpp), 128 KiB each: at the bottom their copy of the memory the
// karts' code keeps between two calls (kart_scratch.h), above it the stack.
constexpr uint32_t kThreadMemory = 0xF0000000, kThreadMemoryEach = 0x20000;
const uint32_t kScratchFrom = ::GuestRegion::Translate(0x809C18D8u);                            // sits at +0x8D8 of a thread's memory
// Objects the code reaches through a pointer at a fixed address and keeps notes in. Their own sit behind the scratch memory.
const uint32_t kCourseMgr = ::GuestRegion::Translate(0x809C2F44u);
constexpr uint32_t kCourseMgrSize = 0x14, kOwnCourseMgr = 0x4400;    // the soft wall it collects for
const uint32_t kObjectsMgr = ::GuestRegion::Translate(0x809C4330u);
constexpr uint32_t kObjectsMgrSize = 0x160, kOwnObjectsMgr = 0x4420;  // the course objects a kart hits:
constexpr std::pair<uint32_t, uint32_t> kOwnHitLists[] = {{0x40, 0x4600}, {0x44, 0x4A00}, {0x48, 0x5400}};  // 200 of 4, 12, 4 bytes
const std::pair<uint32_t, uint32_t> kScratch[] = {{::GuestRegion::Translate(0x809C18D8u), 0x4}, {::GuestRegion::Translate(0x809C38D8u), 0x30C}, {::GuestRegion::Translate(0x809C44F8u), 0x40}};
const uint32_t kScratchClosest = ::GuestRegion::Translate(0x809C3BDCu);                         // points into the second
const uint32_t kKclManager = ::GuestRegion::Translate(0x809C3C10u);
constexpr uint32_t kKclManagerSize = 0x10, kKclSize = 0x2A4;
constexpr uint32_t kOwnKclManager = 0x4000, kOwnKcl = 0x4100;

// What is there as the loop begins, taken by the game's thread before any kart runs: a kart may read what the last one before the
// loop left behind.
struct KartLoops_Scratch {
    uint8_t fixed[3][0x30C];
    uint8_t manager[kKclManagerSize], kcl[kKclSize];  // the map's collision: the triangles near the last place it was asked about
    uint8_t course[kCourseMgrSize], objects[kObjectsMgrSize];
    uint32_t closest, managerAt, kclAt, courseAt, objectsAt;  // where they were; 0: none
};
KartLoops_Scratch g_kartScratch;

void KartLoops_TakeScratch(KartLoops_Scratch& t) {
    for (size_t i = 0; i < std::size(kScratch); ++i) std::memcpy(t.fixed[i], Memory::GetPointer(kScratch[i].first, kScratch[i].second), kScratch[i].second);
    t.closest = Memory::Read32(kScratchClosest);
    t.managerAt = Memory::Read32(kKclManager);
    if (!Memory::IsObjectRam(t.managerAt)) t.managerAt = 0;
    t.kclAt = t.managerAt != 0 ? Memory::Read32(t.managerAt) : 0;
    if (!Memory::IsObjectRam(t.kclAt)) t.kclAt = 0;
    if (t.managerAt != 0) std::memcpy(t.manager, Memory::GetPointer(t.managerAt, kKclManagerSize), kKclManagerSize);
    if (t.kclAt != 0) std::memcpy(t.kcl, Memory::GetPointer(t.kclAt, kKclSize), kKclSize);
    t.courseAt = Memory::Read32(kCourseMgr);
    if (!Memory::IsObjectRam(t.courseAt)) t.courseAt = 0;
    if (t.courseAt != 0) std::memcpy(t.course, Memory::GetPointer(t.courseAt, kCourseMgrSize), kCourseMgrSize);
    t.objectsAt = Memory::Read32(kObjectsMgr);
    if (!Memory::IsObjectRam(t.objectsAt)) t.objectsAt = 0;
    if (t.objectsAt != 0) std::memcpy(t.objects, Memory::GetPointer(t.objectsAt, kObjectsMgrSize), kObjectsMgrSize);
}

// Back to where it was taken from.
void KartLoops_PutScratchBack(const KartLoops_Scratch& t) {
    const auto put = [](uint32_t to, const uint8_t* from, uint32_t size) { if (to != 0) std::memcpy(Memory::GetPointer(to, size), from, size); };
    for (size_t i = 0; i < std::size(kScratch); ++i) put(kScratch[i].first, t.fixed[i], kScratch[i].second);
    put(t.managerAt, t.manager, kKclManagerSize);
    put(t.kclAt, t.kcl, kKclSize);
    put(t.courseAt, t.course, kCourseMgrSize);
    put(t.objectsAt, t.objects, kObjectsMgrSize);
}

// A helper thread's copies. `own`: its memory.
void KartLoops_GiveScratch(uint32_t own) {
    const KartLoops_Scratch& t = g_kartScratch;
    const uint32_t delta = own + (kScratchFrom & 0xFFF) - kScratchFrom;
    const auto put = [](uint32_t to, const uint8_t* from, uint32_t size) { std::memcpy(Memory::GetPointer(to, size), from, size); };
    for (size_t i = 0; i < std::size(kScratch); ++i) put(kScratch[i].first + delta, t.fixed[i], kScratch[i].second);
    if (t.closest - kScratch[1].first < kScratch[1].second) Memory::Write32(kScratchClosest + delta, t.closest + delta);
    Memory::Write32(kKclManager + delta, t.managerAt != 0 ? own + kOwnKclManager : 0);
    if (t.managerAt != 0) put(own + kOwnKclManager, t.manager, kKclManagerSize);
    if (t.kclAt != 0) {
        put(own + kOwnKcl, t.kcl, kKclSize);
        Memory::Write32(own + kOwnKclManager, own + kOwnKcl);
        for (const uint32_t at : {0x68u, 0x28Cu, 0x290u}) {  // pointers into itself
            const uint32_t inside = Memory::Read32(own + kOwnKcl + at) - t.kclAt;
            if (inside < kKclSize) Memory::Write32(own + kOwnKcl + at, own + kOwnKcl + inside);
        }
    }
    Memory::Write32(kCourseMgr + delta, t.courseAt != 0 ? own + kOwnCourseMgr : 0);
    if (t.courseAt != 0) put(own + kOwnCourseMgr, t.course, kCourseMgrSize);
    Memory::Write32(kObjectsMgr + delta, t.objectsAt != 0 ? own + kOwnObjectsMgr : 0);
    if (t.objectsAt != 0) {
        put(own + kOwnObjectsMgr, t.objects, kObjectsMgrSize);
        for (const auto& [field, list] : kOwnHitLists) Memory::Write32(own + kOwnObjectsMgr + field, own + list);
    }
    t_kartScratch = delta;
}

struct KartLoops_Shared {
    CpuContext start;            // the game thread's as the loop begins
    uint32_t players, returnAddress;
    KartLoops_Guest call;
    uint32_t hostFp;
};
KartLoops_Shared g_kartLoop;
struct KartLoops_Helper {
    CpuContext ctx;
    std::optional<CpuContextScope> scope;
};
KartLoops_Helper g_kartHelpers[32];
CpuContext* g_kartGameCtx = nullptr;

void KartLoops_Around(void*, int thread, bool begin) {
    if (thread == 0) return;
    KartLoops_Helper& h = g_kartHelpers[thread];
    if (begin) {
        h.ctx = g_kartLoop.start;
        h.ctx.gpr[1] = kThreadMemory + kThreadMemoryEach * uint32_t(thread + 1) - 0x100;
        Memory::Write32(h.ctx.gpr[1], 0);  // the end of the back chain
        MkwWriteHostFpControl(g_kartLoop.hostFp);
        h.scope.emplace(&h.ctx);
        KartLoops_GiveScratch(kThreadMemory + kThreadMemoryEach * uint32_t(thread));
    } else {
        t_kartScratch = 0;
        h.scope.reset();
    }
    EntityManager_OwnResults(thread, begin);
}

// AI::EnemyRouteHolder's list of all racers' AI::EnemyRouteController, as 0x8073C394 reads it: which route point each heads for,
// where on the road's width, and whether that counts yet. `before`: as the loop begins, what a kart sees of the ones after it;
// `after`: noted as each kart is done, what it sees of the ones before it.
struct KartLoops_Route { uint8_t point, counts; float offset; };
struct KartLoops_Routes {
    uint32_t holder = 0;                 // 0: not in use
    std::vector<uint32_t> controllers;
    std::vector<KartLoops_Route> before, after;
};
KartLoops_Routes g_kartRoutes;
const uint32_t KartLoops_AiMgr = ::GuestRegion::Translate(0x809C2BE8u);       // AI::Manager*: racers +0x14, controllers +0x24, humans' +0x54, route +0x88
uint32_t KartLoops_AiController(uint32_t ai, uint32_t field, uint32_t i) { return Memory::Read32(ai + MKW100_IndexScaled(4 * i, 1, 4) + field); }
KartLoops_Route KartLoops_ReadRoute(uint32_t controller) {
    const uint32_t point = Memory::Read32(controller + 0x14);
    return {uint8_t(Memory::Read8(point + 0xA)), uint8_t(Memory::Read8(controller + 0x20)), Memory::ReadFloat32(point + 0x28)};
}

// False: the list is not one entry per racer in the racers' order.
bool KartLoops_NoteRoutes(uint32_t count) {
    KartLoops_Routes& r = g_kartRoutes;
    r.holder = 0;
    const uint32_t ai = Memory::Read32(KartLoops_AiMgr);
    if (!Memory::IsObjectRam(ai)) return false;
    const uint32_t holder = Memory::Read32(ai + 0x88);
    if (!Memory::IsObjectRam(holder) || Memory::Read32(holder + 0x34) != count) return false;
    r.controllers.resize(count);
    r.before.resize(count);
    r.after.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t kartAi = KartLoops_AiController(ai, 0x24, i);
        const uint32_t route = Memory::Read32(holder + MKW100_IndexScaled(4 * i, 3, 4) + 4);
        if (!Memory::IsObjectRam(kartAi) || !Memory::IsObjectRam(route)) return false;
        const uint32_t player = Memory::Read32(kartAi + 0x10);
        const uint32_t driving = Memory::IsObjectRam(player) ? Memory::Read32(player + 0x144) : 0;
        if (!Memory::IsObjectRam(driving) || Memory::Read32(driving + 0x3C) != route) return false;
        r.controllers[i] = route;
        r.before[i] = KartLoops_ReadRoute(route);
    }
    r.holder = holder;
    return true;
}

// 0x8073C394(r3 holder, r4 the asking kart's route point) -> f1: how far from the road's middle to drive, a place nobody else at the
// same point heads for if there is one. Twelve places across the road.
// Exact arithmetic: the runtime is built with -ffast-math, whose other rounding moved karts (the last bit of a place, seen 50 frames later).
#pragma float_control(push)
#pragma float_control(precise, on)
bool KartLoops_RoutePlace(CpuContext* ctx) {
    const KartLoops_Routes& r = g_kartRoutes;
    if (KartWorkers::CurrentThread() < 0 || r.holder == 0 || ctx->gpr[3] != r.holder) return false;
    const uint32_t me = KartWorkers::CurrentKart(), own = ctx->gpr[4], count = uint32_t(r.controllers.size());
    if (Memory::Read32(r.controllers[me] + 0x14) != own) return false;
    KartWorkers::WaitForEarlier();
    static const uint32_t kTable = ::GuestRegion::Translate(0x808A27C0u);
    const float half = Memory::ReadFloat32(kTable + 0x18), places = Memory::ReadFloat32(kTable + 0xC0);
    const float width = Memory::ReadFloat32(own + 0x24), offset = Memory::ReadFloat32(own + 0x28);
    const auto place = [&](float at) {
        const float part = at / width;  // one rounding a step, as the game
        const float scaled = places * part;
        const float x = scaled - half;
        // fctiwz, and the game's 32-bit sum
        const int32_t whole = std::isnan(x) || x < -2147483648.0f ? INT32_MIN : x >= 2147483648.0f ? INT32_MAX : int32_t(x);
        return std::clamp(int32_t(uint32_t(whole) + 6), 0, 11);
    };
    const uint8_t point = Memory::Read8(own + 0xA);
    uint32_t taken = 0;
    const auto look = [&](const KartLoops_Route* routes, uint32_t from, uint32_t to) {
        for (uint32_t i = from; i < to; ++i) if (routes[i].point == point && routes[i].counts != 0) taken |= 1u << place(routes[i].offset);
    };
    look(r.after.data(), 0, me);
    look(r.before.data(), me + 1, count);
    const int32_t mine = place(offset);
    float result = offset;
    if ((taken >> mine & 1) != 0) {
        for (uint32_t i = 0; i < 20; ++i) {
            const int32_t other = std::clamp(int32_t(uint32_t(mine) + Memory::Read32(kTable + 0x70 + 4 * i)), 0, 11);
            if ((taken >> other & 1) != 0) continue;
            const float from = half + float(other - 6);
            const float part = from / places;
            result = width * part;
            break;
        }
    }
    ctx->fpr[1].d = double(result);
    return true;
}
#pragma float_control(pop)

// The light each kart asked for in the loop (Kart::Link::SetLightObjIdx).
struct KartLoops_Light { uint32_t link = 0; uint8_t index = 0; };
std::vector<KartLoops_Light> g_kartLights;
bool KartLoops_KeepLight(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() < 0) return false;
    g_kartLights[KartWorkers::CurrentKart()] = {ctx->gpr[3], uint8_t(ctx->gpr[4])};
    return true;
}
void KartLoops_SetLights() {
    for (KartLoops_Light& l : g_kartLights) {
        if (l.link == 0) continue;
        const uint32_t pointers = Memory::Read32(l.link);
        for (const uint32_t light : {0x44u, 0x48u}) Memory::Write8(Memory::Read32(pointers + light) + 0x21, l.index);
        LightPool::Show(g_kartGameCtx, Memory::Read32(pointers + 0x44), l.index);
        l.link = 0;
    }
}

// The item roulette asks every kart whether it is a Bullet Bill (Item::SlotData::DecideItem, one there: no second one). Of the karts
// after the one that asks, which may have run already, it gets what they were as the loop began, as in the game's order.
std::vector<uint32_t> g_kartStates;                                    // Kart state +0xC of each kart
constexpr uint32_t kOwnStandIn = 0x5800;                               // a kart with nothing but that word: player, pointers, state
thread_local bool t_kartDecides = false;
void KartLoops_NoteStates(uint32_t players, uint32_t count) {
    g_kartStates.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        g_kartStates[i] = Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(players + 4 * i)) + 4) + 0xC);
    }
}
bool KartLoops_StandIn(CpuContext* ctx) {
    const uint32_t kart = ctx->gpr[4];
    if (!t_kartDecides || KartWorkers::CurrentThread() < 0 || kart <= KartWorkers::CurrentKart() || kart >= g_kartStates.size()) return false;
    const uint32_t player = kThreadMemory + kThreadMemoryEach * uint32_t(KartWorkers::CurrentThread()) + kOwnStandIn;
    Memory::Write32(player, player + 0x10);
    Memory::Write32(player + 0x14, player + 0x20);
    Memory::Write32(player + 0x2C, g_kartStates[kart]);
    ctx->gpr[3] = player;
    return true;
}

bool g_kartRecord = false;  // KartLoops_CheckPlan: this loop is recorded
void KartLoops_Kart(void*, int thread, uint32_t kart) {
    CpuContext* ctx = thread == 0 ? g_kartGameCtx : &g_kartHelpers[thread].ctx;
    ctx->gpr[3] = Memory::Read32(g_kartLoop.players + 4 * kart);
    ctx->lr = g_kartLoop.returnAddress;
    if (g_kartRecord) AccessTrace::KartBegin(int(kart));
    g_kartLoop.call(ctx);
    if (g_kartRecord) AccessTrace::KartEnd();
    if (g_kartRoutes.holder != 0) g_kartRoutes.after[kart] = KartLoops_ReadRoute(g_kartRoutes.controllers[kart]);
}

using KartLoops_Pairs = std::vector<std::pair<uint32_t, uint32_t>>;
void KartLoops_AddPair(KartLoops_Pairs& pairs, uint32_t a, uint32_t b, uint32_t count) {
    if (a != b && a < count && b < count) pairs.emplace_back(std::min(a, b), std::max(a, b));
}

// The karts CPU drivers look at wherever they are, in the first loop only. fences: human drivers, whom every CPU looks at.
void KartLoops_DriverPairs(uint32_t players, uint32_t count, KartLoops_Pairs& pairs, std::vector<uint32_t>& fences) {
    const uint32_t ai = Memory::Read32(KartLoops_AiMgr);
    if (!Memory::IsObjectRam(ai)) return;
    const uint32_t all = Memory::Read32(ai + 0x14);
    const auto racer = [](uint32_t link) { return WideBytes::Read(Memory::Read32(Memory::Read32(link)) + 0x10); };
    const uint32_t humans = Memory::Read8(Memory::Read32(::GuestRegion::Translate(0x809BD728u)) + 0x26);  // Racedata: local players
    for (uint32_t i = 0; i < humans; ++i) {
        const uint32_t human = KartLoops_AiController(ai, 0x54, i);
        if (human != 0 && racer(human) < count) fences.push_back(racer(human));
    }
    if (humans == 0) for (uint32_t i = 0; i < 12; ++i) KartLoops_AddPair(pairs, Memory::Read32(ai + 0x98), i, count);  // 0x80729944
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t controller = KartLoops_AiController(ai, 0x24, i);
        const uint32_t player = controller != 0 ? Memory::Read32(controller + 0x10) : 0;
        if (!Memory::IsObjectRam(player)) continue;
        const auto nextTwo = [&](uint32_t at) {
            for (const uint32_t other : {at, all != 0 ? (at + 1) % all : at}) KartLoops_AddPair(pairs, i, other, count);
        };
        // The kinds of AI::Player differ in what they have there; these two name an object whose first field is the controller.
        const auto of = [&](uint32_t object, uint32_t field) {
            const uint32_t owner = Memory::IsObjectRam(object) ? Memory::Read32(object + field) : 0;
            return Memory::IsObjectRam(owner) && Memory::Read32(owner) == controller;
        };
        const uint32_t character = Memory::Read32(player + 0x158);
        if (of(character, 0x1F0)) {  // AI::Character: a rival to look at
            if (const uint32_t rival = Memory::Read32(character + 0x1F8); rival != 0) KartLoops_AddPair(pairs, i, racer(rival), count);
            nextTwo(Memory::Read32(character + 0x204));
        }
        const uint32_t status = Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(players + 4 * i)) + 4) + 0xC);
        const uint32_t driving = Memory::Read32(player + 0x144);
        if ((status & 0x20008000) != 0 && Memory::IsObjectRam(driving)) {  // with a star or as a mega: karts to run into (0x80726E78)
            const uint32_t aim = Memory::Read32(driving + 0x48);
            if (of(aim, 0x114)) nextTwo(Memory::Read32(aim + 0x154));
        }
    }
}

// Karts that share a light change its darkness in turn while one of them has ink on it (Kart::Movement::UpdateCharacterInk).
void KartLoops_InkPairs(uint32_t players, uint32_t count, KartLoops_Pairs& pairs) {
    static std::vector<uint32_t> inked;                       // lights
    static std::vector<std::pair<uint32_t, uint32_t>> owners;  // light, kart
    inked.clear();
    const auto pointersOf = [&](uint32_t i) { return Memory::Read32(Memory::Read32(players + 4 * i)); };
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t p = pointersOf(i);
        if ((Memory::Read32(Memory::Read32(p + 4) + 0xC) & 0x10000000) != 0 || Memory::Read8(Memory::Read32(p + 0x28) + 0x190) != 0) {
            inked.push_back(Memory::Read32(p + 0x44));
        }
    }
    if (inked.empty()) return;
    std::sort(inked.begin(), inked.end());
    owners.clear();
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t light = Memory::Read32(pointersOf(i) + 0x44);
        if (std::binary_search(inked.begin(), inked.end(), light)) owners.emplace_back(light, i);
    }
    std::sort(owners.begin(), owners.end());
    for (size_t i = 1; i < owners.size(); ++i) if (owners[i].first == owners[i - 1].first) KartLoops_AddPair(pairs, owners[i - 1].second, owners[i].second, count);
}

// Karts near the same kart push it, one after the other, and floats do not add up the same in another order. So of all karts round
// a kart, itself among them, each waits for the one before it.
void KartLoops_Neighbours(KartLoops_Pairs& pairs, uint32_t count) {
    static std::vector<uint32_t> first, around;
    first.assign(count + 2, 0);
    for (const auto& [a, b] : pairs) ++first[a + 2], ++first[b + 2];
    for (uint32_t i = 0; i < count; ++i) first[i + 2] += first[i + 1];
    around.resize(2 * pairs.size());
    for (const auto& [a, b] : pairs) around[first[a + 1]++] = b, around[first[b + 1]++] = a;
    for (uint32_t i = 0; i < count; ++i) {
        std::sort(around.begin() + first[i], around.begin() + first[i + 1]);
        for (uint32_t n = first[i] + 1; n < first[i + 1]; ++n) KartLoops_AddPair(pairs, around[n - 1], around[n], count);
    }
}

void KartLoops_FillPlan(KartWorkers::Plan& plan, KartLoops_Pairs& pairs, uint32_t count) {
    std::sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second < b.second : a.first < b.first; });
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    plan.first.assign(count + 1, 0);
    plan.waits.resize(pairs.size());
    for (size_t p = 0; p < pairs.size(); ++p) {
        ++plan.first[pairs[p].second + 1];
        plan.waits[p] = pairs[p].first;
    }
    for (uint32_t i = 0; i < count; ++i) plan.first[i + 1] += plan.first[i];
    std::sort(plan.fences.begin(), plan.fences.end());
    plan.fences.erase(std::unique(plan.fences.begin(), plan.fences.end()), plan.fences.end());
}

// Who waits for whom this frame, per loop. The boxes the search uses do not change in either.
struct KartLoops_Plans { KartWorkers::Plan drive, physics; };
KartLoops_Plans& KartLoops_MakePlans(uint32_t players, uint32_t count) {
    static KartLoops_Plans plans;
    static std::vector<uint32_t> units;
    static KartLoops_Pairs pairs;
    units.assign(count, 0);
    for (uint32_t i = 0; i < count; ++i) units[i] = Memory::Read32(Memory::Read32(Memory::Read32(players + 4 * i)) + 0x4C);
    EntityManager_KartPairs(units, pairs);
    KartLoops_Neighbours(pairs, count);
    plans.physics.fences.clear();
    KartLoops_FillPlan(plans.physics, pairs, count);
    plans.drive.fences.clear();
    const uint32_t info = Memory::Read32(KartLoops_Raceinfo);
    if (Memory::IsObjectRam(info)) {
        const uint32_t looks = uint32_t(std::countl_zero(Memory::Read32(info + 0x38)));  // compared with the whole id (wtrunc site)
        if (looks < count) plans.drive.fences.push_back(looks);
    }
    KartLoops_DriverPairs(players, count, pairs, plans.drive.fences);
    KartLoops_InkPairs(players, count, pairs);
    KartLoops_FillPlan(plans.drive, pairs, count);
    return plans;
}

// The longest chain of karts that have to run one after another, for the log: count / it is the most any number of threads gains.
uint32_t KartLoops_LongestChain(const KartWorkers::Plan& plan, uint32_t count) {
    static std::vector<uint32_t> depth;
    depth.assign(count, 0);
    uint32_t longest = 0, floor = 0;
    size_t f = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const bool fence = f < plan.fences.size() && plan.fences[f] == i;
        uint32_t d = fence ? longest : floor;
        for (uint32_t w = plan.first[i]; w < plan.first[i + 1]; ++w) d = std::max(d, depth[plan.waits[w]]);
        depth[i] = d + 1;
        longest = std::max(longest, depth[i]);
        if (fence) { floor = depth[i]; ++f; }
    }
    return longest;
}

// Per kart and per lower kart: is that one done before this one runs at all?
const uint8_t* KartLoops_Ordered(const KartWorkers::Plan& plan, uint32_t count) {
    static std::vector<uint8_t> ordered;
    ordered.assign(size_t(count) * count, 0);
    size_t f = 0;
    uint32_t fenced = 0;  // karts below this one are done, because of the last fence
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t* row = &ordered[size_t(i) * count];
        const bool fence = (f < plan.fences.size() && plan.fences[f] == i) || i == count - 1;
        std::fill_n(row, fence ? i : fenced, uint8_t(1));
        for (uint32_t w = plan.first[i]; w < plan.first[i + 1]; ++w) {
            const uint8_t* other = &ordered[size_t(plan.waits[w]) * count];
            for (uint32_t k = 0; k < plan.waits[w]; ++k) row[k] |= other[k];
            row[plan.waits[w]] = 1;
        }
        if (fence) fenced = i + 1, ++f;
    }
    return ordered.data();
}

void KartLoops_RunParallel(CpuContext* ctx, uint32_t mgr, const KartWorkers::Plan& plan, uint32_t returnAddress, KartLoops_Guest call, int phase, bool record) {
    KartWorkers::SetThreads(KartLoops_Threads());
    g_kartGameCtx = ctx;
    g_kartLoop = {*ctx, Memory::Read32(mgr + KartLoops_Players), returnAddress, call, MkwReadHostFpControl()};
    KartLoops_TakeScratch(g_kartScratch);
    const uint32_t count = WideBytes::Read(mgr + KartLoops_Count);
    if (phase == 1) KartLoops_NoteStates(g_kartLoop.players, count);
    g_kartLights.assign(count, {});
    if (KartLoops_CheckPlan()) {
        g_kartRecord = record;
        AccessTrace::KartPlan(KartLoops_Ordered(plan, count), count);
        if (record) AccessTrace::KartPhase(phase, ctx->gpr[1]);
        KartWorkers::RunAlone(count, KartLoops_Kart, KartLoops_Around, nullptr, [] { AccessTrace::KartOrdered(); });
        AccessTrace::KartPlan(nullptr, 0);
    } else {
        KartWorkers::Run(plan, count, KartLoops_Kart, KartLoops_Around, nullptr, true);
    }
    GxSendKartDmaWrites();
    g_kartRoutes.holder = 0;
    KartLoops_SetLights();
    OS_HLE_RescheduleAfterKartLoop(ctx);
}

void KartLoops_Report(const KartLoops_Plans& plans, uint32_t count, double planSeconds) {
    static uint32_t frames = 0;
    static double planned = 0;
    planned += planSeconds;
    const uint32_t every = count > 2048 ? 30 : 600;  // a frame of a huge race takes about a second
    if (++frames % every != 0) return;
    const KartWorkers::Stats s = KartWorkers::TakeStats();
    if (s.loops == 0) return;
    const double loops = double(s.loops);
    RT_LOGF("kart-loops", "%d threads, %u karts: %.2f ms a loop, work %.2f ms, waiting %.2f ms over all threads, plans %.2f ms a frame; "
            "%.1f waits and %.1f ordered calls a loop; pairs %zu / %zu, longest chain %u / %u\n", KartLoops_Threads(), count,
            1000 * s.wallSeconds / loops, 1000 * s.workSeconds / loops, 1000 * s.waitSeconds / loops, 1000 * planned / every,
            double(s.waits) / loops, double(s.laterWaits) / loops, plans.drive.waits.size(), plans.physics.waits.size(),
            KartLoops_LongestChain(plans.drive, count), KartLoops_LongestChain(plans.physics, count));
    planned = 0;
    std::string who;
    for (size_t i = 0; i < std::min<size_t>(s.later.size(), 10); ++i) {
        char text[128];
        std::snprintf(text, sizeof text, "%s%s %.2f a loop, %.3f ms", i ? "; " : "", s.later[i].who, double(s.later[i].count) / loops, 1000 * s.later[i].seconds / loops);
        who += text;
    }
    RT_LOGF("kart-loops", "waited for all karts before: %s\n", who.c_str());
}

// Which races may use several threads: offline GP and VS races of more than 12 in the base game. Not online (never tried there), not with
// teams (teams.cpp sets a global flag round every hit), not with a mod's or Gecko codes' own kart code, which may share memory that
// nobody has looked for, not in battles or with several people at one PC, which no test has covered.
bool KartLoops_MayShare(uint32_t count) {
    if (count <= 12 || (KartLoops_Threads() <= 1 && !KartLoops_CheckPlan())) return false;
    if (Netplay::Active() || Teams::Active() || ModBuild::Current() != ModBuild::Kind::None) return false;
    const uint32_t race = Memory::Read32(::GuestRegion::Translate(0x809BD728u));  // Racedata: local players +0x26, the race's mode +0xB70 (0 GP, 1 VS)
    return Memory::Read8(race + 0x26) <= 1 && Memory::Read32(race + 0xB70) <= 1;
}

}  // namespace
// (armplayBigRacesPhonePerf) for the speed log (vi.cpp)
int ArmPlayKartThreads() { return KartLoops_Threads(); }

namespace {
// ObjectsKCLMgr: the course's moving floors (escalators and the like), u16 count +4, array +8. The first question of a frame works out
// where such a floor is then (0x8081AD6C) and notes the frame (+0xFC, +0x100): asked before the floor has moved, all karts of that
// frame found it where it was a frame ago. Its place is also in its controller (+0xAC): two matrices from +4 on.
const uint32_t kFloorMgr = ::GuestRegion::Translate(0x809C4310u);
constexpr uint32_t kFloorFrom = 0x2C, kFloorSize = 0x104 - kFloorFrom, kFloorControllerSize = 0x64;
KartLoops_Scratch g_keptScratch;
std::vector<std::pair<uint32_t, std::vector<uint8_t>>> g_keptFloors;

void KartLoops_KeepFloor(uint32_t address, uint32_t size) {
    const uint8_t* const from = Memory::GetPointer(address, size);
    g_keptFloors.push_back({address, std::vector<uint8_t>(from, from + size)});
}
}  // namespace

KartScratch::Kept::Kept() {
    KartLoops_TakeScratch(g_keptScratch);
    EntityManager_OwnResults(0, true);  // the search for moving floors; no kart runs now, and thread 0 never has its own
    g_keptFloors.clear();
    const uint32_t manager = Memory::Read32(kFloorMgr), floors = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 8) : 0;
    const uint32_t count = Memory::IsObjectRam(floors) ? Memory::Read16(manager + 4) : 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t floor = Memory::Read32(floors + 4 * i), controller = Memory::IsObjectRam(floor) ? Memory::Read32(floor + 0xAC) : 0;
        if (!Memory::IsObjectRam(controller)) continue;
        KartLoops_KeepFloor(floor + kFloorFrom, kFloorSize);
        KartLoops_KeepFloor(controller, kFloorControllerSize);
    }
}

KartScratch::Kept::~Kept() {
    for (const auto& [address, bytes] : g_keptFloors) std::memcpy(Memory::GetPointer(address, uint32_t(bytes.size())), bytes.data(), bytes.size());
    EntityManager_OwnResults(0, false);
    KartLoops_PutScratchBack(g_keptScratch);
}

bool KartWorkers::Allowed() { return g_kartAllowed; }
void KartWorkers::SetAllowed(bool on) { g_kartAllowed = on; }

// From far_cpu.cpp's wrapper. False: the caller runs the game's own function.
bool KartLoops_Update(CpuContext* ctx) {
    // MKW100_TEST_KART_SWITCH=<n>: every n frames as if someone clicked the F10 checkbox.
    static const uint32_t switchEvery = [] {
        const char* v = std::getenv("MKW100_TEST_KART_SWITCH");
        return v != nullptr ? uint32_t(std::max(std::atoi(v), 0)) : 0u;
    }();
    if (static uint32_t frames = 0; switchEvery != 0 && ++frames % switchEvery == 0) KartWorkers::SetAllowed(!KartWorkers::Allowed());
    const uint32_t mgr = ctx->gpr[3];
    const bool parallel = KartLoops_MayShare(WideBytes::Read(mgr + KartLoops_Count));
    if (static int told = 0; parallel && told != KartLoops_Threads()) {
        told = KartLoops_Threads();
        RT_LOGF("kart-loops", "karts run on %d threads\n", told);
    }
    if (!parallel && !KartLoops_Forced()) return false;
    const uint32_t callerLr = ctx->lr;
    const bool record = KartLoops_RecordFrame();

    // The callees get the stack they have under the guest function: same depth, a valid back chain.
    const uint32_t callerSp = ctx->gpr[1];
    Memory::Write32(callerSp - KartLoops_FrameSize, callerSp);
    Memory::Write32(callerSp + 4, callerLr);
    ctx->gpr[1] = callerSp - KartLoops_FrameSize;

    const uint32_t players = Memory::Read32(mgr + KartLoops_Players);
    for (uint32_t i = 0; i < WideBytes::Read(mgr + KartLoops_Count); ++i) {
        const uint32_t pointers = Memory::Read32(Memory::Read32(players + 4 * i));  // Kart::Link accessor
        Memory::Write16(Memory::Read32(pointers + 4) + 0x84, 0);
        const uint32_t collision = Memory::Read32(pointers + 0x30);
        for (uint32_t o = 0x30; o <= 0x44; o += 4) Memory::Write32(collision + o, 0);  // six floats, 0.0
    }

    const uint32_t count = WideBytes::Read(mgr + KartLoops_Count);
    // Through the dispatch, so that a native wrapper at either address runs (knockout.cpp skips karts that are out).
    const auto sub = [](CpuContext* c) { InvokeIndirectCpu(MKW_GADDR(8058EEB4), c); };
    const auto update2 = [](CpuContext* c) { InvokeIndirectCpu(MKW_GADDR(8058EEBC), c); };
    const auto from = std::chrono::steady_clock::now();
    const KartLoops_Plans* plans = parallel ? &KartLoops_MakePlans(players, count) : nullptr;
    const bool drive = plans != nullptr && KartLoops_Parallel(0) && KartLoops_NoteRoutes(count);
    if (static bool told = false; plans != nullptr && KartLoops_Parallel(0) && !drive && !told) {
        told = true;
        RT_LOGF("kart-loops", "the drivers' route list is not one entry per racer: driving stays on one thread\n");
    }
    const double planSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
    if (drive) KartLoops_RunParallel(ctx, mgr, plans->drive, ::GuestRegion::Translate(0x80590084u), sub, 0, record);
    else KartLoops_ForEach(ctx, mgr, record, 0, ::GuestRegion::Translate(0x80590084u), sub);
    KartSums_Note(0, players, count);
    if (plans != nullptr && KartLoops_Parallel(1)) KartLoops_RunParallel(ctx, mgr, plans->physics, ::GuestRegion::Translate(0x805900B0u), update2, 1, record);
    else KartLoops_ForEach(ctx, mgr, record, 1, ::GuestRegion::Translate(0x805900B0u), update2);
    KartSums_Note(1, players, count);
    ScnGroups_Check();
    if (plans != nullptr) KartLoops_Report(*plans, count, planSeconds);

    // Kart::Damage::UpdatePOWParams (0x80567594)
    const int16_t timer = int16_t(Memory::Read16(KartLoops_PowTimer) - 1);
    Memory::Write16(KartLoops_PowTimer, timer < 0 ? 0 : uint16_t(timer));
    if (timer < 0) Memory::Write8(KartLoops_PowActive, 0);  // not when it reaches 0

    ctx->gpr[3] = Memory::Read32(KartLoops_CameraMgr);
    ctx->lr = ::GuestRegion::Translate(0x805900D8u);
    InvokeIndirectCpu(MKW_GADDR(805A9430), ctx);
    ctx->gpr[1] = callerSp;
    ctx->lr = callerLr;

    if (record) {
        KartTracePlan& plan = KartLoops_Plan();
        if (++plan.done == plan.frames) AccessTrace::KartDump(plan.done, WideBytes::Read(mgr + KartLoops_Count));
    }
    return true;
}

// From item_limits.cpp, round DecideItem.
void KartLoops_Decides(bool on) { t_kartDecides = on; }

// Kart::Manager::GetKartPlayer(this, index)
extern "C" void KartLoops_GetPlayer_80590100(CpuContext* ctx) {
    if (!KartLoops_StandIn(ctx)) MKW_GUEST_NEXT(80590100)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80590100, KartLoops_GetPlayer_80590100, "KartLoops_GetPlayer_80590100");

// AI::EnemyRouteHolder: the place across the road that no other racer heading for the same route point has.
extern "C" void KartLoops_RoutePlace_8073c394(CpuContext* ctx) {
    if (!KartLoops_RoutePlace(ctx)) MKW_GUEST_NEXT(8073C394)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8073C394, KartLoops_RoutePlace_8073c394, "KartLoops_RoutePlace_8073c394");

// Kart::Link::SetLightObjIdx(this, index)
extern "C" void KartLoops_SetLight_8059197c(CpuContext* ctx) {
    if (KartLoops_KeepLight(ctx)) return;
    const uint32_t link = ctx->gpr[3], number = ctx->gpr[4] & 0xFF;
    MKW_GUEST_NEXT(8059197C)(ctx);
    LightPool::Show(ctx, Memory::Read32(Memory::Read32(link) + 0x44), number);
}
REGISTER_NATIVE_WRAPPER_AS(0x8059197C, KartLoops_SetLight_8059197c, "KartLoops_SetLight_8059197c");

// Kart::Link::InitLights(this, index): the same without the soft change, as after a fall.
extern "C" void KartLoops_InitLights_80591924(CpuContext* ctx) {
    const uint32_t link = ctx->gpr[3], number = ctx->gpr[4] & 0xFF;
    const bool later = KartLoops_KeepLight(ctx);
    MKW_GUEST_NEXT(80591924)(ctx);
    if (!later) LightPool::Show(ctx, Memory::Read32(Memory::Read32(link) + 0x44), number);
}
REGISTER_NATIVE_WRAPPER_AS(0x80591924, KartLoops_InitLights_80591924, "KartLoops_InitLights_80591924");

// (armplayBigRacesKartThreads) Kart::Manager::Update: MKW100 wraps it in far_cpu.cpp (not ported), which first decides the far CPU
// racers' sound and clipping; here only the loops.
void FarCpuSound_Frame(uint32_t mgr);  // far_cpu_sound.cpp (armplayBigRacesFarSound)
// (armplayBigRacesPhonePerf) armplay_perf.cpp; declared out here: inside the extern "C" function below they took C linkage and
// didn't link (the phone's build, 2026-12-27)
bool ArmPlayPerfOn();
extern std::atomic<uint64_t> g_armplayPerfKartNs;
extern "C" void BigRaces_KartManagerUpdate_8058ffe8(CpuContext* ctx) {
    FarCpuSound_Frame(ctx->gpr[3]);
    // (armplayBigRacesPhonePerf) the karts' update timed for the speed log
    const auto t0 = ArmPlayPerfOn() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (!KartLoops_Update(ctx)) MKW_GUEST_NEXT(8058FFE8)(ctx);
    if (ArmPlayPerfOn()) g_armplayPerfKartNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
}
REGISTER_NATIVE_WRAPPER_AS(0x8058FFE8, BigRaces_KartManagerUpdate_8058ffe8, "BigRaces_KartManagerUpdate_8058ffe8");
