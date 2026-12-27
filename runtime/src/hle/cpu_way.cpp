// mkw100 racers-1024: CPUs that head for a place behind a wall get a route point they can reach.
//
// A CPU's route controller drives to one ENPT point after the other, and picks the branch where the road splits. A CPU that is
// pushed onto another branch keeps heading for its old point, straight through whatever stands between: on Coconut Mall's upper
// floor (three corridors side by side) one stood against the rail of the right corridor for minutes, its point was in the left
// one (the user's race with 10,000 racers, 25.12.2026). With 12 racers hardly anybody is pushed that far.
//
// Here, past 255 racers, every CPU is looked at once a second. One that has hardly moved for two seconds and has a wall close by on
// the straight way to its point gets the next route point ahead of it that it can drive to: floor all along and no wall. The game's
// own 0x8073BB50 sets it, as after a respawn (Lakitu's points name a route point too).
// MKW100_TEST_CPU_WAY=0 only counts them, =none does not even look, to compare.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "start_route.h"
#include "knockout.h"
#include "start_grid.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "kart_workers.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

namespace cpu_way {
const uint32_t kRacedata = ::GuestRegion::Translate(0x809BD728u);// scenario at +0x20: count (wbyte) at +0x24
const uint32_t kKmpManager = ::GuestRegion::Translate(0x809BD6E8u);// KMP::Manager*: ENPH at +0xC, ENPT at +0x10
const uint32_t kKartManager = ::GuestRegion::Translate(0x809C18F8u);// Kart::Manager*: KartPlayer** at +0x20
const uint32_t kAiManager = ::GuestRegion::Translate(0x809C2BE8u);// AI::Manager*: AI::EnemyRouteHolder at +0x88, its controllers from +4
const uint32_t kSetPoint = ::GuestRegion::Translate(0x8073BB50u);// (AI::EnemyRouteController, a respawn's settings: the route point, u8, at +0x28)
constexpr uint32_t kEvery = 60;                // race frames between two looks at a CPU
constexpr uint32_t kAgain = 300;               // and after its way was looked at
constexpr float kSlow = 600.0f;                // units in that time; driving is about 5000
constexpr float kWallNear = 1000.0f;           // how far ahead a wall counts
constexpr float kNoWay = 1.0e30f;

struct Point { StartGrid::Place at; bool usable; float toLine; std::vector<uint32_t> next; };
struct Racer { float x = 0, z = 0; uint32_t slow = 0, again = 0; };
std::vector<Point> g_points;
std::vector<Racer> g_racers;
float g_lap = 0;
uint32_t g_raceinfo = 0, g_looked = 0, g_behindWall = 0, g_given = 0;
MKW_SAVE_STATE(g_points, g_racers, g_lap, g_raceinfo, g_looked, g_behindWall, g_given);

bool Ram(uint32_t a) { return Memory::IsObjectRam(a); }
float Flat(const StartGrid::Place& a, const StartGrid::Place& b) { return std::hypot(a.x - b.x, a.z - b.z); }

// The route's points, how they follow each other (all branches) and how far it is from each to the start line.
bool LoadPoints() {
    g_points.clear();
    g_lap = 0;
    const uint32_t kmp = Memory::Read32(kKmpManager);
    const uint32_t points = Ram(kmp) ? Memory::Read32(kmp + 0x10) : 0, paths = Ram(kmp) ? Memory::Read32(kmp + 0xC) : 0;
    if (!Ram(points) || !Ram(paths)) return false;
    const uint32_t count = Memory::Read16(points + 4), groups = Memory::Read16(paths + 4);
    if (count < 2 || count > 255 || groups == 0) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t raw = Memory::Read32(Memory::Read32(Memory::Read32(points) + 4 * i) + 4);
        // +0x10: 0 for everyone; else only with a mushroom and the like.
        g_points.push_back({{Memory::ReadFloat32(raw), Memory::ReadFloat32(raw + 4), Memory::ReadFloat32(raw + 8)}, Memory::Read16(raw + 0x10) == 0, kNoWay, {}});
    }
    const uint32_t list = Memory::Read32(paths);
    const auto path = [&](uint32_t g) { return Memory::Read32(Memory::Read32(list + 4 * g)); };
    for (uint32_t g = 0; g < groups; ++g) {
        const uint32_t start = Memory::Read8(path(g)), length = Memory::Read8(path(g) + 1);
        if (length == 0 || start + length > count) continue;
        for (uint32_t i = start; i + 1 < start + length; ++i) g_points[i].next.push_back(i + 1);
        for (uint32_t k = 0; k < 6; ++k) {
            const uint32_t to = Memory::Read8(path(g) + 8 + k);
            if (to < groups && Memory::Read8(path(to)) < count) g_points[start + length - 1].next.push_back(Memory::Read8(path(to)));
        }
    }
    // From the line back, until nothing gets shorter. Point 0 comes right after it.
    bool shorter = true;
    for (uint32_t round = 0; shorter && round <= count; ++round) {
        shorter = false;
        for (Point& p : g_points) {
            for (const uint32_t n : p.next) {
                const float rest = n == 0 ? 0 : g_points[n].toLine, all = Flat(p.at, g_points[n].at) + rest;
                if (rest >= kNoWay || all >= p.toLine - 1.0f) continue;
                p.toLine = all;
                shorter = true;
            }
        }
    }
    g_lap = g_points[0].toLine;
    return g_lap < kNoWay && g_lap > 0;
}

// From one distance to the line to another, the shorter way round: above 0 for further on.
float Further(float from, float to) {
    float further = from - to;
    if (further > g_lap / 2) further -= g_lap;
    if (further < -g_lap / 2) further += g_lap;
    return further;
}

// How far from the line this place is, by the stretch of route it is beside: kNoWay without one close by.
float ToLine(const StartGrid::Place& at) {
    float best = 5000.0f, line = kNoWay;
    for (const Point& a : g_points) {
        for (const uint32_t n : a.next) {
            const Point& b = g_points[n];
            const float dx = b.at.x - a.at.x, dz = b.at.z - a.at.z, square = dx * dx + dz * dz;
            if (square < 1.0f || a.toLine >= kNoWay) continue;
            const float t = std::clamp(((at.x - a.at.x) * dx + (at.z - a.at.z) * dz) / square, 0.0f, 1.0f);
            const float up = std::fabs(a.at.y + t * (b.at.y - a.at.y) - at.y);
            const float off = std::hypot(at.x - a.at.x - t * dx, at.z - a.at.z - t * dz) + up;
            if (up > 800.0f || off >= best) continue;
            best = off;
            line = a.toLine - t * std::sqrt(square);
        }
    }
    return line;
}

// The point to drive to from `at` instead of `target`: the next one ahead with a free way, else the nearest behind. -1: none.
int32_t Reachable(CpuContext* ctx, const StartGrid::Place& at, uint32_t target) {
    const float here = ToLine(at);
    if (here >= kNoWay || g_points[target].toLine >= kNoWay || Further(g_points[target].toLine, here) > 0.3f * g_lap) return -1;
    std::vector<std::pair<float, uint32_t>> points;
    for (uint32_t i = 0; i < g_points.size(); ++i) {
        const Point& p = g_points[i];
        const float away = Flat(p.at, at);
        if (!p.usable || p.toLine >= kNoWay || away < 600.0f || away > 7000.0f || std::fabs(p.at.y - at.y) > 1500.0f) continue;
        const float further = Further(here, p.toLine);
        if (further < -6000.0f || further > 12000.0f) continue;
        points.push_back({further > 500.0f ? further : 20000.0f - further, i});
    }
    std::sort(points.begin(), points.end());
    for (size_t k = 0; k < points.size() && k < 10; ++k) {
        if (StartGrid::WayFree(ctx, at, g_points[points[k].second].at)) return int32_t(points[k].second);
    }
    return -1;
}
} // namespace cpu_way

namespace CpuWay {
void RaceFrame(CpuContext* ctx, uint32_t raceinfo) {
    namespace cw = cpu_way;
    static const bool off = [] { const char* t = std::getenv("MKW100_TEST_CPU_WAY"); return t && t[0] == '0'; }();
    static const bool none = [] { const char* t = std::getenv("MKW100_TEST_CPU_WAY"); return t && t[0] == 'n'; }();
    if (!WideBytes::Enabled() || none) return;
    if (Memory::Read32(raceinfo + 0x28) != 2) { cw::g_raceinfo = 0; return; }
    const uint32_t frame = Memory::Read32(raceinfo + 0x20), racedata = Memory::Read32(cw::kRacedata);
    const uint32_t ai = Memory::Read32(cw::kAiManager), manager = Memory::Read32(cw::kKartManager);
    if (!cw::Ram(racedata) || !cw::Ram(ai) || !cw::Ram(manager)) return;
    const uint32_t racers = WideBytes::Read(racedata + 0x24), holder = Memory::Read32(ai + 0x88), karts = Memory::Read32(manager + 0x20);
    if (racers <= 0xFF || !cw::Ram(holder) || Memory::Read32(holder + 0x34) != racers || !cw::Ram(karts)) return;
    if (cw::g_raceinfo != raceinfo) {
        cw::g_raceinfo = raceinfo;
        cw::g_racers.assign(racers, {});
        cw::g_looked = cw::g_behindWall = cw::g_given = 0;
        if (!cw::LoadPoints()) cw::g_points.clear();
    }
    if (cw::g_points.empty() || cw::g_racers.size() != racers) return;
    uint32_t looks = 2 + racers / 1000, searches = 1 + racers / 2500;
    std::optional<KartScratch::Kept> kept;  // the game does not ask about these ways
    for (uint32_t i = frame % cw::kEvery; i < racers; i += cw::kEvery) {
        if (Knockout::Out(i)) continue;
        const uint32_t kart = Memory::Read32(karts + 4 * i), link = cw::Ram(kart) ? Memory::Read32(kart) : 0;
        const uint32_t state = cw::Ram(link) ? Memory::Read32(link + 4) : 0, body = cw::Ram(link) ? Memory::Read32(link + 8) : 0;
        const uint32_t physics = cw::Ram(body) ? Memory::Read32(Memory::Read32(body + 0x90) + 4) : 0;
        if (!cw::Ram(state) || !cw::Ram(physics)) continue;
        const StartGrid::Place at{Memory::ReadFloat32(physics + 0x68), Memory::ReadFloat32(physics + 0x6C), Memory::ReadFloat32(physics + 0x70)};
        cw::Racer& racer = cw::g_racers[i];
        racer.slow = std::hypot(at.x - racer.x, at.z - racer.z) < cw::kSlow ? racer.slow + 1 : 0;
        racer.x = at.x;
        racer.z = at.z;
        // On a floor; no Bullet Bill, not at Lakitu's.
        const bool drives = (Memory::Read32(state + 4) & 0x40000) != 0 && (Memory::Read32(state + 0xC) & 0x08002000) == 0;
        if (racer.slow < 2 || !drives || frame < racer.again || looks == 0 || searches == 0) continue;
        const uint32_t controller = Memory::Read32(holder + MKW100_IndexScaled(4 * i, 3, 4) + 4);
        const uint32_t tracker = cw::Ram(controller) ? Memory::Read32(controller + 0x14) : 0;
        if (!cw::Ram(tracker) || Memory::Read32(tracker + 0x30) != i) continue;
        const uint32_t point = Memory::Read8(tracker + 0xA);
        if (point >= cw::g_points.size()) continue;
        --looks;
        ++cw::g_looked;
        racer.again = frame + cw::kAgain;
        const StartGrid::Place target{Memory::ReadFloat32(tracker + 0x14), Memory::ReadFloat32(tracker + 0x18), Memory::ReadFloat32(tracker + 0x1C)};
        if (!kept) kept.emplace();
        if (!StartGrid::WallAhead(ctx, at, target, cw::kWallNear)) continue;
        ++cw::g_behindWall;
        if (off) continue;
        --searches;
        const int32_t other = cw::Reachable(ctx, at, point);
        if (other < 0 || uint32_t(other) == point) continue;
        ++cw::g_given;
        const CpuContext saved = *ctx;
        ctx->gpr[1] -= 0x40;
        ctx->gpr[3] = controller;
        ctx->gpr[4] = ctx->gpr[1] + 0x10;
        Memory::Write8(ctx->gpr[4] + 0x28, uint8_t(other));
        InvokeIndirectCpu(cw::kSetPoint, ctx);
        *ctx = saved;
        if (cw::g_given <= 12) {
            RT_LOGF("cpu-way", "frame %u: racer %u at (%.0f, %.0f, %.0f) headed for route point %u behind a wall, now for %d\n", frame, i, at.x, at.y, at.z, point, other);
        }
    }
    if (frame % 1800 == 0) {
        RT_LOGF("cpu-way", "frame %u: %u looks at CPUs that hardly moved, %u had a wall in front of their route point, %u of them got another one\n", frame,
                cw::g_looked, cw::g_behindWall, cw::g_given);
    }
}
} // namespace CpuWay
