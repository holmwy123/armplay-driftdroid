// armplayPerfLog (ARMPLAY_PERF_LOG=1): where a frame's time goes on the game's thread. EGG::SceneManager::calc (PAL 0x8023AE60: the
// game's logic, the karts' loops among it) and EGG::SceneManager::draw (0x8023AEAC: building the frame's drawing) are timed; vi.cpp
// writes the sums next to the frame rate every 5 s.
#include "abi_bridge.h"
#include "guest_function_imports.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include "runtime_config.h"

std::atomic<uint64_t> g_armplayPerfCalcNs{0}, g_armplayPerfDrawNs{0}, g_armplayPerfKartNs{0};

// (armplayBigRacesPhonePerf, 2026-12-27) on a phone it's on by default ([video] perf_log = false turns it off), written to
// WiiCompiled/armplay_perf.txt: the phone's own speed log at 100 racers
bool ArmPlayPerfOn() {
    static const bool on = [] {
        if (const char* v = std::getenv("ARMPLAY_PERF_LOG")) return v[0] == '1';
#if defined(__ANDROID__)
        return RuntimeConfigFile::Get().videoPerfLog.value_or(true);
#else
        return false;
#endif
    }();
    return on;
}
namespace {
bool PerfOn() { return ArmPlayPerfOn(); }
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
