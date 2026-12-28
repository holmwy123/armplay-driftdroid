// armplayPerfLog (ARMPLAY_PERF_LOG=1): where a frame's time goes on the game's thread. EGG::SceneManager::calc (PAL 0x8023AE60: the
// game's logic, the karts' loops among it) and EGG::SceneManager::draw (0x8023AEAC: building the frame's drawing) are timed; vi.cpp
// writes the sums next to the frame rate every 5 s.
#include "abi_bridge.h"
#include "guest_function_imports.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>

std::atomic<uint64_t> g_armplayPerfCalcNs{0}, g_armplayPerfDrawNs{0};

namespace {
bool PerfOn() {
    static const bool on = [] { const char* v = std::getenv("ARMPLAY_PERF_LOG"); return v && v[0] == '1'; }();
    return on;
}
uint64_t NowNs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

extern "C" void ArmPlayPerf_SceneCalc_8023ae60(CpuContext* ctx) {
    if (!PerfOn()) { MKW_GUEST_NEXT(8023AE60)(ctx); return; }
    const uint64_t t = NowNs();
    MKW_GUEST_NEXT(8023AE60)(ctx);
    g_armplayPerfCalcNs += NowNs() - t;
}
REGISTER_NATIVE_WRAPPER_AS(0x8023AE60, ArmPlayPerf_SceneCalc_8023ae60, "ArmPlayPerf_SceneCalc_8023ae60");

extern "C" void ArmPlayPerf_SceneDraw_8023aeac(CpuContext* ctx) {
    if (!PerfOn()) { MKW_GUEST_NEXT(8023AEAC)(ctx); return; }
    const uint64_t t = NowNs();
    MKW_GUEST_NEXT(8023AEAC)(ctx);
    g_armplayPerfDrawNs += NowNs() - t;
}
REGISTER_NATIVE_WRAPPER_AS(0x8023AEAC, ArmPlayPerf_SceneDraw_8023aeac, "ArmPlayPerf_SceneDraw_8023aeac");
