#include "sound_core.h"
#include "hle_stubs.h"
#include "memory.h"
#include "abi_bridge.h"
#include "guest_interrupt_context.h"
#include "ppc_runtime.h"
#include "aurora_events.h"
#include "settings_overlay.h"
#include "fiber_manager.h"
#include "runtime_log.h"

#include <dolphin/vi.h>
#include <dolphin/gx/GXAurora.h>
#include <aurora/gfx.h>          // (armplayBigRacesPhonePerf) aurora_get_stats

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <string>
#include <thread>
#include <vector>

#if defined(__ANDROID__)
extern "C" int ArmPlayKeepFastCores() noexcept;  // main.cpp
extern "C" int ArmPlayKeepFastCoresQuick() noexcept;  // main.cpp (armplayFastCoresEveryFrame)
extern int g_armplayUclamp;  // main.cpp
#include <sched.h>
#include <time.h>
#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>
#endif

#include <aurora/aurora.h>

#include <tracy/Tracy.hpp>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// Forward declaration for OSWakeupThread - used to wake threads on VI retrace queue
extern "C" void OSWakeupThread_HLE_801aaaa4(CpuContext* ctx);

// Forward declaration for OSSleepThread - used by VIWaitForRetrace HLE
extern "C" void OSSleepThread_HLE_801aa9b8(CpuContext* cpu);
extern "C" int g_gxFrameCount;
extern "C" int32_t OS__DisableInterrupts_801a65ac();
extern "C" int32_t OS__RestoreInterrupts_801a65d4(int32_t level);

// Aurora frame cycle tracking - needs external linkage for the GX HLE
// (declared in gx_internal.h, consumed by gx_frame.cpp). We need to call
// aurora_begin_frame() before GX commands and aurora_end_frame() after.
std::atomic_bool g_auroraFrameActive{false};
std::atomic_bool g_auroraFrameHadWork{false};

#if defined(__ANDROID__)
double ArmPlayLinkTakeWaitMs();
int g_armplayRepinned = 0;  // ArmPlay (TEMP-FPS): threads put back on the fastest cores this second
// (armplayPinAuto, 2026-12-24) does this phone keep the game's threads where the engine puts them? -1 not known yet, 0 yes, 1 no.
// On the Xiaomi 17 Pro Max (HyperOS) every move is undone within a second and the fight cost frames: with no moves and no speed hint
// the same race ran 42 of 60 seconds on time against 21. So where moves don't hold, the engine stops moving the threads and drops the
// hint session, and Android/Xiaomi place them by their own game rules. Phones that keep the moves (the Fold) are left as they were.
// Remembered in WiiCompiled/armplay_pinauto (the time it was found) for 7 days, then looked at again
int g_armplayPinAuto = -1;
// (armplayThermalGuard, 2026-12-25, user: "if it's getting too hot... have in settings the option to mess with thermal settings and
// even turn it off") the game's threads are let go of the fastest cores while the CPU is at or over the limit (WiiCompiled/
// armplay_thermal.txt: a number in C, or "off"; default 85), and taken back once it is 8 C under it. While let go, WiiCompiled/
// armplay_thermal_hot says so (the corner display shows the CPU in red). The phone's own limits still apply on top
bool g_armplayThermalHold = false;
extern "C" int ArmPlayLetGoFastCores() noexcept;  // main.cpp
namespace {
float ArmPlayCpuTemp() {
    std::vector<float> vals;
    if (DIR* d = opendir("/sys/class/thermal")) {
        while (const dirent* e = readdir(d)) {
            if (std::strncmp(e->d_name, "thermal_zone", 12) != 0) continue;
            const std::string base = std::string("/sys/class/thermal/") + e->d_name;
            char type[64] = {};
            if (FILE* f = std::fopen((base + "/type").c_str(), "r")) { if (!std::fgets(type, sizeof(type), f)) type[0] = 0; std::fclose(f); }
            if (!strcasestr(type, "cpu") || strcasestr(type, "trip") || strcasestr(type, "step") || strcasestr(type, "limit")) continue;
            long v = 0;
            if (FILE* f = std::fopen((base + "/temp").c_str(), "r")) { if (std::fscanf(f, "%ld", &v) != 1) v = 0; std::fclose(f); }
            const float c = v > 1000 ? v / 1000.0f : v > 150 ? v / 10.0f : static_cast<float>(v);
            if (c >= 15.0f && c <= 120.0f) vals.push_back(c);
        }
        closedir(d);
    }
    if (vals.empty()) return -1.0f;
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2];
}
void ArmPlayThermalLook() {
    static int limit = -2;          // -2 not read yet, -1 off
    if (limit == -2) {
        limit = 85;
        if (FILE* f = std::fopen((RuntimeConfigFile::ApplicationDataDirectory() / "armplay_thermal.txt").string().c_str(), "r")) {
            char buf[16] = {};
            if (std::fgets(buf, sizeof(buf), f)) { if (strcasestr(buf, "off")) limit = -1; else if (const int n = std::atoi(buf); n >= 50 && n <= 105) limit = n; }
            std::fclose(f);
        }
        __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "heat limit: %s%d", limit < 0 ? "off " : "", limit < 0 ? 0 : limit);
        std::remove((RuntimeConfigFile::ApplicationDataDirectory() / "armplay_thermal_hot").string().c_str());          // (left from the last game)
    }
    const std::string hotFile = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_thermal_hot").string();
    if (limit < 0) return;
    const float t = ArmPlayCpuTemp();
    if (t < 0) return;
    if (!g_armplayThermalHold && t >= limit) {
        g_armplayThermalHold = true;
        const int n = ArmPlayLetGoFastCores();
        if (FILE* f = std::fopen(hotFile.c_str(), "w")) { std::fprintf(f, "%.0f %d\n", t, limit); std::fclose(f); }
        __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "CPU %.0f C, limit %d: %d threads let go of the fastest cores", t, limit, n);
    } else if (g_armplayThermalHold && t <= limit - 8) {
        g_armplayThermalHold = false;
        std::remove(hotFile.c_str());
        __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "CPU %.0f C: back on the fastest cores", t);
    }
}
std::filesystem::path ArmPlayPinAutoFile() { return RuntimeConfigFile::ApplicationDataDirectory() / "armplay_pinauto"; }
void ArmPlayPinAutoLoad() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    // (armplayPinRecheck, 2026-12-25: looked at again at every start, not remembered for 7 days: on the Xiaomi the moves hold once
    // Joyose is gone, and a phone can change between two games. The old file is removed; the code that read it stays below, unused)
    { std::error_code ec; std::filesystem::remove(ArmPlayPinAutoFile(), ec); }
    if (false) if (FILE* f = std::fopen(ArmPlayPinAutoFile().string().c_str(), "r")) {
        long long t = 0;
        const bool ok = std::fscanf(f, "%lld", &t) == 1;
        std::fclose(f);
        const long long now = static_cast<long long>(std::time(nullptr));
        if (ok && now >= t && now - t < 7LL * 24 * 3600) {
            g_armplayPinAuto = 1;
            __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "this phone undoes core moves (found %lld s ago): no moves, no hint session", now - t);
        }
    }
}
/** one look's result (threads it had to move again): after the first two looks (the start-up pin), 12 looks (about 6 s) decide */
void ArmPlayPinAutoLook(int moved) {
    static int looks = 0, movedLooks = 0;
    if (g_armplayPinAuto != -1) return;
    if (++looks <= 2) return;
    if (moved > 0) ++movedLooks;
    if (looks < 14) return;
    if (movedLooks >= 10) {
        g_armplayPinAuto = 1;          // (armplayPinRecheck: for this game only, not written down)
        __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "core moves undone at %d of 12 looks: this phone places the threads itself; no moves, no hint session", movedLooks);
    } else {
        g_armplayPinAuto = 0;
        std::error_code ec;
        std::filesystem::remove(ArmPlayPinAutoFile(), ec);          // (an old finding that no longer holds)
        __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "core moves hold (%d of 12 looks moved again): moves and hint stay", movedLooks);
    }
}
// Wall time this thread spent in VI pacing sleeps; the hint subtracts it to get the frame's work.
thread_local int64_t t_paceSleepNanos = 0;
// (armplayWaitLog, 2026-12-25) all the pacing sleep, never reset (the frame log takes its own differences)
thread_local int64_t t_armplayPaceTotalNs = 0;

// Android Dynamic Performance Framework hint (API 33+), ported from KartPad (chrissotraidis/wiicompiled 5c195c46).
// Declares the per-frame budget and reports each produced frame's wall-clock work (pacing sleeps excluded) so the OS
// can raise clocks or move the threads to faster cores when frames run long. It only affects scheduling, never game
// logic. Loaded dynamically because the app still supports older API levels.
struct PerformanceHintApi {
    using GetManager = void* (*)();
    using CreateSession = void* (*)(void*, const int32_t*, size_t, int64_t);
    using ReportActual = int (*)(void*, int64_t);
    using CloseSession = void (*)(void*);
    CloseSession closeSession = nullptr;
    GetManager getManager = nullptr;
    CreateSession createSession = nullptr;
    ReportActual reportActual = nullptr;
    void* session = nullptr;
    bool attempted = false;
    int64_t lastReportNanos = -1;
};

bool IsFrameHelperThreadName(const char* name) {
    // Aurora's helper threads on the frame's critical path (aurora.cpp, gx/fifo.cpp).
    for (const char* helper : {"FrameWorker", "Presenter", "GxWorker"}) {
        if (std::strncmp(name, helper, std::strlen(helper)) == 0) return true;
    }
    return false;
}

void ReportGameThreadFrameWork(uint64_t intervalNanos) {
    static PerformanceHintApi api;
    ArmPlayPinAutoLoad();
    if (g_armplayPinAuto == 1) {          // (armplayPinAuto: this phone places the threads itself; the session only fought it)
        if (api.session && api.closeSession) {
            api.closeSession(api.session);
            __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "frame hint session closed (armplayPinAuto)");
        }
        api.session = nullptr;
        api.attempted = true;
        return;
    }
    if (!api.attempted) {
        api.attempted = true;
        // ArmPlay (TEMP-FPS test): no hint session while WiiCompiled/armplay_nohint exists, to see whether the session is what
        // keeps taking the game's threads off the fastest cores
        if (FILE* off = std::fopen((RuntimeConfigFile::ApplicationDataDirectory() / "armplay_nohint").string().c_str(), "r")) {
            std::fclose(off);
            __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "frame hint session off (armplay_nohint)");
            return;
        }
        if (void* library = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL)) {
            api.getManager = reinterpret_cast<PerformanceHintApi::GetManager>(
                dlsym(library, "APerformanceHint_getManager"));
            api.createSession = reinterpret_cast<PerformanceHintApi::CreateSession>(
                dlsym(library, "APerformanceHint_createSession"));
            api.reportActual = reinterpret_cast<PerformanceHintApi::ReportActual>(
                dlsym(library, "APerformanceHint_reportActualWorkDuration"));
            api.closeSession = reinterpret_cast<PerformanceHintApi::CloseSession>(dlsym(library, "APerformanceHint_closeSession"));
        }
        void* manager = api.getManager && api.createSession && api.reportActual ? api.getManager() : nullptr;
        std::vector<int32_t> threads{static_cast<int32_t>(gettid())};
        if (DIR* tasks = opendir("/proc/self/task")) {
            while (const dirent* entry = readdir(tasks)) {
                const int32_t tid = static_cast<int32_t>(std::atoi(entry->d_name));
                if (tid <= 0 || tid == threads.front()) continue;
                char name[32] = {};
                const std::string path = std::string("/proc/self/task/") + entry->d_name + "/comm";
                if (FILE* comm = std::fopen(path.c_str(), "r")) {
                    if (std::fgets(name, sizeof(name), comm) && IsFrameHelperThreadName(name)) {
                        threads.push_back(tid);
                    }
                    std::fclose(comm);
                }
            }
            closedir(tasks);
        }
        const int64_t target = intervalNanos != 0 ? static_cast<int64_t>(intervalNanos) : 16666667LL;
        api.session = manager ? api.createSession(manager, threads.data(), threads.size(), target) : nullptr;
        if (!api.session && manager && threads.size() > 1) {
            api.session = api.createSession(manager, threads.data(), 1, target);
            threads.resize(1);
        }
        __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint",
                            "frame hint session %s (target_ns=%lld, threads=%zu)",
                            api.session ? "active" : "unavailable", static_cast<long long>(target), threads.size());
    }
    if (!api.session) return;
    // Thread CPU time alone would hide waits on the helper threads, so report wall time minus the pacing sleep.
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t slept = t_paceSleepNanos;
    t_paceSleepNanos = 0;
    if (api.lastReportNanos >= 0 && now > api.lastReportNanos) {
        api.reportActual(api.session, std::max<int64_t>(now - api.lastReportNanos - slept, 1000000));
    }
    api.lastReportNanos = now;
}
} // namespace
#endif

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kGuestGxRenderModeCopyBytes = 0x39;

bool ReadGuestRenderModeObj(uint32_t guestPtr, GXRenderModeObj& out) {
    if (guestPtr == 0 || !Memory::Contains(guestPtr, kGuestGxRenderModeCopyBytes)) {
        return false;
    }

    try {
        out.viTVmode = static_cast<VITVMode>(Memory::Read32(guestPtr + 0x00));
        out.fbWidth = Memory::Read16(guestPtr + 0x04);
        out.efbHeight = Memory::Read16(guestPtr + 0x06);
        out.xfbHeight = Memory::Read16(guestPtr + 0x08);
        out.viXOrigin = Memory::Read16(guestPtr + 0x0a);
        out.viYOrigin = Memory::Read16(guestPtr + 0x0c);
        out.viWidth = Memory::Read16(guestPtr + 0x0e);
        out.viHeight = Memory::Read16(guestPtr + 0x10);
        out.xFBmode = static_cast<VIXFBMode>(Memory::Read32(guestPtr + 0x14));
        out.field_rendering = Memory::Read8(guestPtr + 0x18);
        out.aa = Memory::Read8(guestPtr + 0x19);

        for (size_t i = 0; i < 12; ++i) {
            out.sample_pattern[i][0] = Memory::Read8(guestPtr + 0x1a + static_cast<uint32_t>(i * 2));
            out.sample_pattern[i][1] = Memory::Read8(guestPtr + 0x1a + static_cast<uint32_t>(i * 2) + 1);
        }
        for (size_t i = 0; i < 7; ++i) {
            out.vfilter[i] = Memory::Read8(guestPtr + 0x32 + static_cast<uint32_t>(i));
        }
    } catch (const Memory::AccessViolation&) {
        return false;
    }

    return true;
}

struct ViState {
    bool initialized = false;
    uint32_t tvFormat = 0; // VIGetTvFormat returns VI_NTSC before VIInit
    uint32_t nextFrameBuffer = 0;
    uint32_t currentFrameBuffer = 0;
    uint32_t retraceCount = 0;
    bool black = false;
    uint32_t preRetraceCallback = 0;
    uint32_t postRetraceCallback = 0;
    uint32_t renderWidth = 640;
    uint32_t renderHeight = 480;
    uint32_t viXOrigin = 0;
    uint32_t viYOrigin = 0;
    uint32_t xfbWidth = 640;
    uint32_t xfbHeight = 480;
    bool fieldOdd = false;
    Clock::time_point lastRetrace = Clock::now();
    std::chrono::microseconds retraceInterval{16666us}; // ~60 Hz
    bool hasValidXfb = false; // True once we've received at least one GXCopyDisp
    uint32_t readyXfb = 0;    // XFB address from the most recent GXCopyDisp

    // VIConfigure/VISetNextFrameBuffer/VISetBlack only write pending values below; VIFlush arms them but
    // the commit happens at the next retrace, matching real VI hardware. A VIFlush called from a
    // pre-retrace callback therefore misses the imminent field and lands one field late.

    // Pending values (written by VISetNextFrameBuffer, VISetBlack, VIConfigure)
    uint32_t pendingNextFrameBuffer = 0;
    bool pendingBlack = false;
    // Matches the active-state default (NTSC before VIInit) and the pending
    // 16666us interval below; a flush before any VIConfigure must not commit
    // PAL timing onto an NTSC-interval state.
    uint32_t pendingTvFormat = 0;
    uint32_t pendingRenderWidth = 640;
    uint32_t pendingRenderHeight = 480;
    uint32_t pendingViXOrigin = 0;
    uint32_t pendingViYOrigin = 0;
    uint32_t pendingXfbWidth = 640;
    uint32_t pendingXfbHeight = 480;
    std::chrono::microseconds pendingRetraceInterval{16666us};
    
    // Set by VIFlush(); cleared after commit in AdvanceRetrace
    bool flushArmed = false;
};

std::mutex g_viMutex;
ViState g_vi;


// Guest-side state addresses used by the SDK's VI globals.
const uint32_t kViInitializedFlagAddr   = MKW_GADDR(80386b38);
const uint32_t kViTvFormatAddr          = MKW_GADDR(80386ba8);
const uint32_t kViRenderWidthAddr       = MKW_GADDR(80350864);
const uint32_t kViRenderHeightAddr      = MKW_GADDR(80350866);
const uint32_t kViXfbWidthAddr          = MKW_GADDR(80350872);
const uint32_t kViXfbHeightAddr         = MKW_GADDR(8035087c);
const uint32_t kViRetraceCountAddr      = MKW_GADDR(80386be4); // matches VIWaitForRetrace/handler
const uint32_t kViTimingGuardAddr       = MKW_GADDR(80386b44);
const uint32_t kViPreRetraceCallback    = MKW_GADDR(80386bb8);
const uint32_t kViPostRetraceCallback   = MKW_GADDR(80386bb4);
const uint32_t kViNextFrameBufferAddr   = MKW_GADDR(80386ba0);
const uint32_t kViNextFrameBufferHwAddr = MKW_GADDR(80350890);
const uint32_t kViRetraceQueueAddr      = MKW_GADDR(80386bc0); // Thread queue for VIWaitForRetrace

// EGG::BaseSystem::sSystem pointer - must be non-null before post-retrace callback is valid
const uint32_t kEggSSystemAddr = MKW_GADDR(80386F60);

std::chrono::microseconds IntervalForFormat(uint32_t tvFormat) {
    // NTSC-ish defaults to 60 Hz; PAL uses 50 Hz.
    return tvFormat == 1 ? 20000us : 16666us;
}

// Shared busy-wait budget for deadline-precise sleeps (matches Aurora's
// presenter spin window). Larger windows burn a core for no visible gain.
constexpr std::chrono::microseconds kFinalSpinWindow{500};

void SleepPreciselyUntilImpl(Clock::time_point deadline, bool finishWithSpin, std::chrono::microseconds spinWindow);

void SleepPreciselyUntil(Clock::time_point deadline, bool finishWithSpin = false,
                         std::chrono::microseconds spinWindow = 750us) {
#if defined(__ANDROID__)
    const auto sleepStart = Clock::now();
    SleepPreciselyUntilImpl(deadline, finishWithSpin, spinWindow);
    const int64_t sleptNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - sleepStart).count();
    t_paceSleepNanos += sleptNs;
    t_armplayPaceTotalNs += sleptNs;
#else
    SleepPreciselyUntilImpl(deadline, finishWithSpin, spinWindow);
#endif
}

void SleepPreciselyUntilImpl(Clock::time_point deadline, bool finishWithSpin, std::chrono::microseconds spinWindow) {
    const auto now = Clock::now();
    if (now >= deadline) {
        return;
    }
    const auto timerDeadline =
        finishWithSpin && deadline - now > spinWindow ? deadline - spinWindow : deadline;
#if defined(_WIN32)
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
    struct HighResolutionTimer {
        HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_MODIFY_STATE | SYNCHRONIZE);
        ~HighResolutionTimer() {
            if (handle != nullptr) {
                CloseHandle(handle);
            }
        }
    };
    static thread_local HighResolutionTimer timer;
    if (timer.handle != nullptr) {
        const auto remaining100ns =
            std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10000000>>>(timerDeadline - now);
        LARGE_INTEGER due{};
        due.QuadPart = -std::max<int64_t>(remaining100ns.count(), 1);
        if (SetWaitableTimerEx(timer.handle, &due, 0, nullptr, nullptr, nullptr, 0) != FALSE) {
            WaitForSingleObject(timer.handle, INFINITE);
            if (!finishWithSpin) {
                return;
            }
        }
    }
#endif
    if (!finishWithSpin) {
        std::this_thread::sleep_until(deadline);
        return;
    }
    if (Clock::now() < timerDeadline) {
        std::this_thread::sleep_until(timerDeadline);
    }
    // This runs only for the final fraction of a VI interval. Do not yield the
    // host thread here: a scheduler quantum is larger than the remaining
    // budget and would recreate the 17-18 ms sawtooth this path removes.
    while (Clock::now() < deadline) {
#if defined(_WIN32)
        YieldProcessor();
#endif
    }
}

void ViSetR3(CpuContext* ctx, uint32_t value)
{
    if (ctx) {
        ctx->gpr[3] = value;
    }
}

void WriteGuestStateLocked() {
    try {
        Memory::Write8(kViInitializedFlagAddr, 1);
        Memory::Write8(kViTimingGuardAddr, 1);
        Memory::Write32(kViTvFormatAddr, g_vi.tvFormat);
        Memory::Write16(kViRenderWidthAddr, static_cast<uint16_t>(g_vi.renderWidth));
        Memory::Write16(kViRenderHeightAddr, static_cast<uint16_t>(g_vi.renderHeight));
        Memory::Write16(kViXfbWidthAddr, static_cast<uint16_t>(g_vi.xfbWidth));
        Memory::Write16(kViXfbHeightAddr, static_cast<uint16_t>(g_vi.xfbHeight));
        Memory::Write32(kViRetraceCountAddr, g_vi.retraceCount);
        Memory::Write32(kViPreRetraceCallback, g_vi.preRetraceCallback);
        Memory::Write32(kViPostRetraceCallback, g_vi.postRetraceCallback);
        // Write PENDING frame buffer to guest memory so SDK code sees the queued value
        Memory::Write32(kViNextFrameBufferAddr, g_vi.pendingNextFrameBuffer);
        Memory::Write32(kViNextFrameBufferHwAddr, g_vi.pendingNextFrameBuffer);
    } catch (const ::Memory::AccessViolation& e) {
        LogMemoryError(RT_TAG_VI, "WriteGuestStateLocked", e);
    }
}

void EnsureInitializedLocked() {
    if (g_vi.initialized) {
        return;
    }
    g_vi.initialized = true;
    g_vi.retraceInterval = IntervalForFormat(g_vi.tvFormat);
    g_vi.lastRetrace = Clock::now();
    WriteGuestStateLocked();
}

// GXRenderModeObj::viTVmode encodes the output family (0 NTSC, 1 PAL, 2 MPAL,
// 5 EURGB60) in bits [4:2].
uint32_t ExtractTvFormat(uint32_t tvMode) {
    return (tvMode >> 2) & 0x7;
}

// Re-entry guard to prevent AdvanceRetrace calling itself via OSWakeupThread -> SelectThread
static std::atomic<bool> s_inAdvanceRetrace{false};

// Set while VI_HLE_PresentFrame runs its seal/pace/pre-warm sequence. Guest callbacks
// serviced during that window (pace-loop alarms, GX timing polls) still see the stale
// hasValidXfb/g_auroraFrameActive flags; a retrace-context present fired from them would
// end the freshly pre-warmed empty frame and show it as a black frame group.
static std::atomic<bool> s_presentSequenceActive{false};

void AdvanceRetrace(CpuContext* ctx, Clock::time_point retraceStamp, bool serviceAurora) {
    // Prevent re-entry - this can happen if OSWakeupThread triggers SelectThread
    // which goes idle and calls ProcessTimerEvents again
    if (s_inAdvanceRetrace.exchange(true)) {
        return;
    }
    
    uint32_t preCb = 0;
    uint32_t postCb = 0;
    uint32_t retraceValue = 0;
    bool hasXfbReady = false;
    uint32_t readyXfb = 0;
    uint32_t currentFb = 0;
    bool isBlack = false;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        
        // Commit pending state if VIFlush armed it (see ViState).
        if (g_vi.flushArmed) {
            // Commit pending -> active
            g_vi.nextFrameBuffer = g_vi.pendingNextFrameBuffer;
            g_vi.black = g_vi.pendingBlack;
            g_vi.tvFormat = g_vi.pendingTvFormat;
            g_vi.renderWidth = g_vi.pendingRenderWidth;
            g_vi.renderHeight = g_vi.pendingRenderHeight;
            g_vi.viXOrigin = g_vi.pendingViXOrigin;
            g_vi.viYOrigin = g_vi.pendingViYOrigin;
            g_vi.xfbWidth = g_vi.pendingXfbWidth;
            g_vi.xfbHeight = g_vi.pendingXfbHeight;
            g_vi.retraceInterval = g_vi.pendingRetraceInterval;
            
            // Clear flush armed flag
            g_vi.flushArmed = false;
            
        }
        
        g_vi.retraceCount++;
        g_vi.fieldOdd = !g_vi.fieldOdd;
        g_vi.currentFrameBuffer = g_vi.nextFrameBuffer;
        currentFb = g_vi.currentFrameBuffer;
        g_vi.lastRetrace = retraceStamp;
        retraceValue = g_vi.retraceCount;
        preCb = g_vi.preRetraceCallback;
        postCb = g_vi.postRetraceCallback;
        hasXfbReady = g_vi.hasValidXfb;
        readyXfb = g_vi.readyXfb;
        isBlack = g_vi.black;
        WriteGuestStateLocked();
    }

    // Wake up threads sleeping on the VI retrace queue (VIWaitForRetrace).
    // The retrace count has been incremented and written to guest memory.
    if (ctx) {
        ctx->gpr[3] = kViRetraceQueueAddr;
        OSWakeupThread_HLE_801aaaa4(ctx);
    }

    if (serviceAurora) {
        // Process window events (but don't present - that happens in GXCopyDisp)
        UpdateAuroraAndProcessEvents();

        // Start a new Aurora frame if one isn't already active
        if (!g_auroraFrameActive.load(std::memory_order_acquire)) {
            if (BeginAuroraFrame()) {
                g_auroraFrameActive.store(true, std::memory_order_release);
            }
        }
    }

    if (ctx) {
        ctx->gpr[3] = retraceValue;
        if (preCb) {
            InvokeIndirectCpu(preCb, ctx);
        }
        if (postCb) {
            // Guard: only invoke callback if sSystem is initialized
            // The callback dereferences sSystem which must be non-null
            uint32_t sSystemPtr = Memory::Read32(kEggSSystemAddr);
            if (sSystemPtr != 0) {
                InvokeIndirectCpu(postCb, ctx);
            }
        }
    }

    // VISetBlack(TRUE) keeps frame submission running but shows only the clear color: GX render work is
    // skipped and Aurora's end_frame() clears to black, matching the hardware manual's "signal continues,
    // pixels go black" behavior. When not black, submission waits for hasXfbReady (GXCopyDisp done).
    if (serviceAurora && !s_presentSequenceActive.load(std::memory_order_acquire)) {
        const bool frameActive = g_auroraFrameActive.load(std::memory_order_acquire);
        const bool xfbMatches = (readyXfb != 0 && readyXfb == currentFb);
        const bool shouldPresentXfb = hasXfbReady && !isBlack && xfbMatches;
        const bool shouldPresentBlack = isBlack && frameActive;
        const bool shouldSubmit = frameActive && (shouldPresentXfb || shouldPresentBlack);

        if (shouldSubmit) {
            if (!isBlack || settings_overlay::StartupScreenVisible()) {
                // Normal presentation: draw overlay on top of GX content
                settings_overlay::Draw();
            }
            // Outside startup, VI black remains a pure black presentation.
            // Unpaced: this present already runs in retrace context.
            VI_HLE_PresentFrame(shouldPresentXfb, false);
        } else if (g_auroraFrameHadWork.load(std::memory_order_acquire) && !shouldPresentXfb && !isBlack) {
            // GX work is in progress but frame not complete - just poll window events
            // Don't call aurora_end_frame() as that would present incomplete work
            UpdateAuroraAndProcessEvents();
        }
    }

    // Clear re-entry guard
    s_inAdvanceRetrace.store(false);
}

bool AdvanceDueRetraces(CpuContext* ctx, int maxToProcess, bool serviceAurora)
{
    bool advancedAny = false;

    if (GuestHeld()) {          // (in the background, or ArmPlay's menu open)
        {
            // Hold the clock at "now" so resuming neither replays missed retraces nor jumps the
            // game forward.
            std::lock_guard<std::mutex> lock(g_viMutex);
            if (g_vi.initialized) {
                g_vi.lastRetrace = Clock::now();
            }
        }
        if (serviceAurora) {
            // Suspending retraces also suspends the usual event pump inside AdvanceRetrace, and
            // the resume event only arrives through it.
            UpdateAuroraAndProcessEvents();
        }
        return false;
    }

    for (int catchUpCount = 0; catchUpCount < maxToProcess; ++catchUpCount) {
        Clock::time_point target;
        auto now = Clock::now();
        {
            std::lock_guard<std::mutex> lock(g_viMutex);
            if (!g_vi.initialized) {
                return advancedAny;
            }
            target = g_vi.lastRetrace + g_vi.retraceInterval;
            if (now < target) {
                return advancedAny;
            }
            // Guest time follows these boundaries, so a backlog is replayed at whatever rate the
            // host manages - i.e. the game fast-forwards. Anything beyond what this call could
            // work through is unreachable (the app was suspended, the device slept, or a long
            // stall like a shader-compile burst), so drop it and resynchronise instead of
            // sprinting through minutes or hours of missed retraces. Confirmed on-device: the
            // phone slept with the game open and came back running at ~100fps, fast-forwarded.
            const auto backlog = now - target;
            const auto maxCatchUp = g_vi.retraceInterval * maxToProcess;
            if (backlog > maxCatchUp) {
                static std::atomic<uint32_t> s_resyncLogCount{0};
                if (s_resyncLogCount.fetch_add(1, std::memory_order_relaxed) < 16) {
                    RT_LOGF(RT_TAG_VI,
                            "retrace backlog of %lld ms exceeds the catch-up budget; resynchronising\n",
                            static_cast<long long>(
                                std::chrono::duration_cast<std::chrono::milliseconds>(backlog).count()));
                }
                g_vi.lastRetrace = now - g_vi.retraceInterval;
                target = now;
            }
        }


        AdvanceRetrace(ctx, target, serviceAurora);
        advancedAny = true;
    }

    return advancedAny;
}

} // namespace

// Force one retrace boundary to pass, whether or not its wall-clock deadline
// has arrived, so the guest's retrace callbacks (AsyncDisplay's counters and
// friends) run. VI_HLE_PollRetrace below is the time-driven counterpart.
// ArmPlay Link (linkTimeSync, 2026-12-23): move the retrace schedule later by a little (the phone that is ahead of the other in a
// Link race eases back a fraction of a frame at a time, so the two stay lined up and neither has to stop and wait).
void VI_HLE_DelaySchedule(int64_t micros) {
    if (micros <= 0) return;
    std::lock_guard<std::mutex> lock(g_viMutex);
    if (g_vi.initialized) g_vi.lastRetrace += std::chrono::microseconds(micros);
}

void VI_HLE_ForceRetrace(CpuContext* ctx) {
    Clock::time_point target;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        target = g_vi.lastRetrace + g_vi.retraceInterval;
    }
    AdvanceRetrace(ctx, target, true);
}

bool VI_HLE_IsAdvancingRetrace() {
    return s_inAdvanceRetrace.load(std::memory_order_acquire);
}

// Advance every retrace whose interval has already elapsed. Safe to call from
// busy loops (GX drawing, the scheduler's idle spin) to keep VBlank ticking.
void VI_HLE_PollRetrace(CpuContext* ctx) {
    AdvanceDueRetraces(ctx, 8, true);
}

namespace {
void ProcessRetracesDeferred(int maxToProcess, bool flushReschedule);
}

void VI_HLE_ProcessRetracesDeferred(int maxToProcess) {
    ProcessRetracesDeferred(maxToProcess, true);
}

// The same service for callers that are in the middle of a translated function (the pumps in the
// drawing path, gx_vertex.cpp). The reschedule at the end must not run there: it would switch
// guest threads with the private register copy below as "the CPU", and when this thread comes
// back only that copy is restored. The thread's real register file is left holding an old saved
// snapshot, stack pointer included, and the interrupted function goes on with it. Seen as the
// game's main loop losing r14-r31 right after the Retro WFC login starts (network completions
// wake a thread here). A thread woken in this call stays Ready until the next frame wait, which
// is what happened before these pumps ran during drawing at all.
void VI_HLE_ProcessRetracesDeferredNoSwitch(int maxToProcess) {
    ProcessRetracesDeferred(maxToProcess, false);
}

namespace {
void ProcessRetracesDeferred(int maxToProcess, bool flushReschedule) {
    if (maxToProcess <= 0 || !OS_HLE_InterruptsEnabled()) {
        return;
    }

    // This entry point runs from the middle of an arbitrary translated function
    // (GX__Begin's timing service, the host frame loop). Retrace callbacks are
    // an interrupt from that function's point of view, so they get a private
    // copy of its register file exactly as the hardware interrupt would.
    GuestInterruptCallbackContext interrupt;
    CpuContext* cpu = interrupt.get();

    // Host renderer ownership is not a guest critical section. Deliver due VI
    // callbacks at wall-clock cadence while suppressing thread switches and
    // all recursive Aurora/event work until the native GX call has unwound.
    OS_HLE_BeginDeferredGuestCallbacks();
    try {
        AdvanceDueRetraces(cpu, maxToProcess, false);
    } catch (...) {
        OS_HLE_EndDeferredGuestCallbacks();
        throw;
    }
    OS_HLE_EndDeferredGuestCallbacks();

    // A network/NAND completion pumped from inside an unparkable OSSleepThread refusal during
    // the retrace dispatch above (see PumpHostWorkWhileUnparkable in os_sleep.cpp) can wake a
    // guest thread, but RunDeferredReschedule declines to actually switch to it while
    // VI_HLE_IsAdvancingRetrace() is true - which it was, for that whole dispatch. Flush it now
    // that the dispatch has fully unwound, instead of leaving the woken thread "Ready" until the
    // 100ms stranded-sleeper safety net in ProcessSleepTimers force-resumes it - too slow for
    // WFC's own bounded connect-retry budget.
    if (flushReschedule) {
        OS_HLE_RunDeferredReschedule(cpu);
    }
}
} // namespace

// ArmPlay's in-game menu opening and closing (ArmPlaySettings.nativePause, settings_overlay.cpp)
bool ArmPlaySetMenuPaused(bool held) noexcept {
    return g_armplayMenuPaused.exchange(held, std::memory_order_acq_rel) != held;
}
// a setting changed while ArmPlay's menu holds the game: two frames through, so it's applied and shown
void ArmPlayMenuStepFrames() noexcept {
    if (g_armplayMenuPaused.load(std::memory_order_acquire)) g_armplayMenuStepFrames.store(2, std::memory_order_release);
}

void VI_HLE_WaitForNextRetracePoll() {
    if (GuestHeld()) {          // (in the background, or ArmPlay's menu open)
        // Backgrounded: nothing to pace against, so idle in short slices while still pumping
        // window events, which is what eventually clears this.
        UpdateAuroraAndProcessEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        return;
    }
    Clock::time_point retraceDeadline;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        retraceDeadline = g_vi.lastRetrace + g_vi.retraceInterval;
    }

    const auto now = Clock::now();
    if (now >= retraceDeadline) {
        return;
    }
    // Audio DMA and alarm queues still need regular service even when the VI
    // deadline is farther away. The high-resolution wait removes the 1 ms
    // scheduler overshoot when retrace is the next event.
    const bool retraceIsNext = retraceDeadline <= now + 1ms;
    const bool soundCore = SoundCore::Enabled();
    if (soundCore) {
        SoundCore::MainIdleBegin();
    }
    SleepPreciselyUntil(retraceIsNext ? retraceDeadline : now + 1ms, retraceIsNext,
                        kFinalSpinWindow);
    if (soundCore) {
        SoundCore::MainIdleEnd();
    }
}

namespace {

// Retrace count consumed by the most recent paced present. This is a slot memo
// against the VI timeline, not a second clock: it only answers "did a retrace
// already elapse while this frame was being produced?". Producer-thread only.
uint32_t s_lastPacedRetraceCount = ~0u;

// Last presentation anchor handed to Aurora, in nanoseconds on the VI retrace
// grid. Guarantees consecutive sealed frames never share an anchor (see the
// comment at the stamping site). Producer-thread only, like the memo above.
uint64_t s_lastPresentAnchorNanos = 0;

// Sleeps to the same VI retrace boundary VIWaitForRetrace targets, servicing alarms every 1 ms so audio
// DMA and timers keep running, then delivers that retrace so guest logic starts exactly on the grid.
void PaceToRetraceBoundary(Clock::time_point deadline) {
    // Deliberate vsync-pacing idle, not a stall - kept as its own zone so a Tracy capture doesn't
    // mistake intentional waiting-for-retrace time for genuine work/contention.
    ZoneScopedN("PaceToRetraceBoundary");
    constexpr auto kServiceSlice = 1ms;
    for (;;) {
        const auto now = Clock::now();
        if (now >= deadline) {
            break;
        }
        if (deadline - now > kServiceSlice + kFinalSpinWindow) {
            SleepPreciselyUntil(now + kServiceSlice);
            OS_HLE_ProcessAlarmsDeferred(8);
            // Audio DMA is a 3 ms cadence and this wait is up to a full display
            // period long. Without a pump here the blocks that came due during
            // the wait are all delivered at once when the guest next reaches
            // idle, which the guest observes as AI slack jitter.
            Audio_HLE_PollDeferred();
            continue;
        }
        SleepPreciselyUntil(deadline, true, kFinalSpinWindow);
        break;
    }
    VI_HLE_ProcessRetracesDeferred(1);
}

} // namespace

// Single owner of the Aurora frame presentation sequence: seals the active frame, optionally paces the
// producer to the VI retrace boundary, and pre-warms the next frame. Paced from GXCopyDisp; unpaced for
// the retrace-context black/boot present path in AdvanceRetrace.
extern "C" void ArmPlayStuckWatch_Frame() noexcept;  // armplay_stuck.cpp (armplayStuckTrace)
// (armplayPerfLog / armplayBigRacesPhonePerf) armplay_perf.cpp and kart_loops.cpp, declared at file scope (C++ linkage)
bool ArmPlayPerfOn();
extern std::atomic<uint64_t> g_armplayPerfCalcNs, g_armplayPerfDrawNs, g_armplayPerfKartNs;
int ArmPlayKartThreads();
int ArmPlayLowDetailRacers();  // kart_lod.cpp
extern "C" void AuroraTakeRepackCacheStats(uint64_t* hits, uint64_t* misses, uint64_t* hitBytes, uint64_t* missBytes, uint64_t* clears, uint64_t* missDirect);  // aurora vertex_repack.cpp
extern "C" void AuroraTakePersistStats(uint64_t* hits, uint64_t* hitBytes, uint64_t* misses, uint64_t* missBytes, uint64_t* resets,
                                       uint32_t* storageBytes);  // aurora gfx/common.cpp (armplayBigRacesPersistentArrays)
void VI_HLE_PresentFrame(bool presentedXfb, bool paceToRetrace) {
    ZoneScopedN("VI_HLE_PresentFrame");
    ArmPlayStuckWatch_Frame();
    // armplayPerfLog (ARMPLAY_PERF_LOG=1, any platform): every 5 s the frames shown, the slowest gap between two and how many racers,
    // to the log, for comparing speed (100 racers, skins on or off) on the PC before the phones
    {
        if (ArmPlayPerfOn()) {
            using Clock = std::chrono::steady_clock;
            static Clock::time_point start = Clock::now(), last = Clock::now();
            static int frames = 0;
            static double slowest = 0.0;
            const auto now = Clock::now();
            slowest = std::max(slowest, std::chrono::duration<double, std::milli>(now - last).count());
            last = now;
            ++frames;
            const double span = std::chrono::duration<double>(now - start).count();
            if (span >= 5.0) {
                const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728));
                const double calcMs = g_armplayPerfCalcNs.exchange(0) / 1e6 / frames, drawMs = g_armplayPerfDrawNs.exchange(0) / 1e6 / frames;
                const double kartMs = g_armplayPerfKartNs.exchange(0) / 1e6 / frames;
                char line[400];
                std::snprintf(line, sizeof(line), "[perf] %.1f fps over %.1f s, slowest frame %.1f ms; a frame: game logic %.1f ms (the karts %.1f ms on %d threads), building the picture %.1f ms, the rest %.1f ms (racers %u)",
                             frames / span, span, slowest, calcMs, kartMs, ArmPlayKartThreads(), drawMs, 1000.0 * span / frames - calcMs - drawMs,
                             rd ? uint32_t(Memory::Read8(rd + 0x24 + 3)) : 0u);
                std::fprintf(stderr, "%s\n", line);
#if defined(__ANDROID__)
                {   // (armplayBigRacesPhonePerf) the phone's file, with the game thread's core and its speed (a hot phone slows its cores)
                    static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_perf.txt").string();
                    static bool begun = false;
                    if (FILE* f = std::fopen(path.c_str(), begun ? "a" : "w")) {
                        begun = true;
                        const int core = sched_getcpu();
                        long khz = 0, maxKhz = 0;
                        char fp[96];
                        std::snprintf(fp, sizeof(fp), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", core);
                        if (FILE* q = std::fopen(fp, "r")) { if (std::fscanf(q, "%ld", &khz) != 1) khz = 0; std::fclose(q); }
                        std::snprintf(fp, sizeof(fp), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", core);
                        if (FILE* q = std::fopen(fp, "r")) { if (std::fscanf(q, "%ld", &maxKhz) != 1) maxKhz = 0; std::fclose(q); }
                        const std::time_t t = std::time(nullptr);
                        char when[16];
                        std::strftime(when, sizeof(when), "%H:%M:%S", std::localtime(&t));
                        uint64_t rh = 0, rm = 0, rhb = 0, rmb = 0, rc = 0, rmd = 0;
                        AuroraTakeRepackCacheStats(&rh, &rm, &rhb, &rmb, &rc, &rmd);
                        const AuroraStats* st = aurora_get_stats();
                        std::fprintf(f, "%s %s; core %d at %ld of %ld MHz; repack kept %.0f/frame (%.1f MB/s), done %.0f/frame (%.1f MB/s, %.0f direct), cleared %llu; "
                                        "GPU draws %u (+%u merged), vertices %u KB, uniforms %u KB, interpolated frames %u of %u; low-detail racers %d\n",
                                     when, line, core, khz / 1000, maxKhz / 1000, double(rh) / frames, rhb / span / 1e6, double(rm) / frames, rmb / span / 1e6,
                                     double(rmd) / frames, (unsigned long long)rc, st ? st->drawCallCount : 0u, st ? st->mergedDrawCallCount : 0u,
                                     st ? st->lastVertSize / 1024 : 0u, st ? st->lastUniformSize / 1024 : 0u, st ? st->interpolatedFrameCount : 0u,
                                     st ? st->presentedFrameCount : 0u, ArmPlayLowDetailRacers());
                        {   // (armplayBigRacesPersistentArrays) model data kept on the GPU instead of copied every frame
                            uint64_t ph = 0, phb = 0, pm = 0, pmb = 0, pr = 0;
                            uint32_t storage = 0;
                            AuroraTakePersistStats(&ph, &phb, &pm, &pmb, &pr, &storage);
                            std::fprintf(f, "  kept on the GPU %.0f/frame (%.1f MB/frame not copied), new %.0f/frame (%.2f MB/frame), restarts %llu; "
                                            "storage %u KB\n",
                                         double(ph) / frames, phb / double(frames) / 1e6, double(pm) / frames, pmb / double(frames) / 1e6,
                                         (unsigned long long)pr, storage / 1024u);
                        }
                        std::fclose(f);
                    }
                }
#endif
                start = now; frames = 0; slowest = 0.0;
            }
        }
    }
    // ArmPlay (armplayMidnightFirstPicture): a real game picture is being shown (the game's own frames come through here from
    // GXCopyDisp, gx_copy.cpp; the retrace path above only for black and start-up frames)
    // (armplayMidnightAfterStrap: not while the warning screen's scene is the current one. Midnight skips its button check, but the
    // warning still draws as it fades out, and it flashed up for a moment when the cover went with its first picture.
    // EGG::TSystem::sInstance (PAL 0x80385FC8) +0x54 the scene manager, +0x0C its current scene, whose vtable's calc (+0x0C) is StrapScene::calc, PAL 0x800079D0)
    if (presentedXfb) {
        uint32_t system = 0, manager = 0, scene = 0, vtable = 0, calc = 0;
        const bool strap = Memory::TryRead32(MKW_GADDR(80385FC8), system) && system != 0 && Memory::TryRead32(system + 0x54u, manager) &&
                           manager != 0 && Memory::TryRead32(manager + 0x0Cu, scene) && scene != 0 && Memory::TryRead32(scene, vtable) &&
                           vtable != 0 && Memory::TryRead32(vtable + 0x0Cu, calc) && calc == MKW_GADDR(800079D0);
        if (!strap) settings_overlay::NotifyGamePicturePresented();
    }
    if (s_presentSequenceActive.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    struct SequenceGuard {
        ~SequenceGuard() { s_presentSequenceActive.store(false, std::memory_order_release); }
    } sequenceGuard;
    Clock::time_point paceDeadline{};
    bool paceThisFrame = false;
    if (paceToRetrace) {
        uint64_t baseNanos = 0;
        uint64_t intervalNanos = 0;
        uint32_t retraceCount = 0;
        {
            std::lock_guard<std::mutex> lock(g_viMutex);
            EnsureInitializedLocked();
            paceDeadline = g_vi.lastRetrace + g_vi.retraceInterval;
            retraceCount = g_vi.retraceCount;
            baseNanos = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    g_vi.lastRetrace.time_since_epoch())
                    .count());
            intervalNanos = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(g_vi.retraceInterval)
                    .count());
        }
#if defined(__ANDROID__)
        ReportGameThreadFrameWork(intervalNanos);
#endif
        // Hold the frame to its boundary only when no retrace elapsed during
        // its production. A frame that missed its boundary presents
        // immediately: hardware would quantize down to the next vblank here,
        // but free-running late frames matches the previous pacer and keeps a
        // heavy scene at e.g. 50 fps instead of hard 30.
        const uint32_t retracesElapsed = retraceCount - s_lastPacedRetraceCount;
        paceThisFrame = retracesElapsed == 0;
        s_lastPacedRetraceCount = retraceCount;
        // aurora_report_producer_paced needs a different signal than the pace-wait above: the guest
        // self-paces via VIWaitForRetrace, so one retrace per produced frame is the healthy locked-60
        // cadence, and zero only happens when production outruns VI. "Kept up" means <=1 retrace
        // elapsed; 2+ means a boundary was missed, so Aurora seals that frame without its interpolated
        // slots (a windowed backstop lowers the slot target only under sustained overload).
        aurora_report_producer_paced(retracesElapsed <= 1);
        // Stamp the sealed frame's presentation schedule so Aurora paces interpolated slots against
        // this same VI timeline. Anchor to the NEXT retrace boundary, not the period just produced,
        // since slots anchored to the current period would already be expired by seal time. Encoding
        // overruns are corrected by sliding the whole slot group forward onto a later boundary of this
        // same grid, so this stays the single cadence authority. Anchors must also be strictly
        // monotonic: two frames sealed before lastRetrace advances would collide on one boundary and
        // burst-present, so a colliding anchor steps onto the next grid point instead of repeating it.
        uint64_t anchorNanos = baseNanos + intervalNanos;
        if (s_lastPresentAnchorNanos != 0 && anchorNanos <= s_lastPresentAnchorNanos) {
            anchorNanos = s_lastPresentAnchorNanos + intervalNanos;
        }
        s_lastPresentAnchorNanos = anchorNanos;
        aurora_set_present_schedule(anchorNanos, intervalNanos);
    } else {
        // Retrace-context presents (VI black, boot) have no display period of
        // their own to subdivide; present as soon as the frame is ready. The
        // schedule grid is gone, so the anchor cursor must not constrain the
        // next paced frame.
        s_lastPresentAnchorNanos = 0;
        aurora_set_present_schedule(0, 0);
    }

#if defined(__ANDROID__)
    // ArmPlay (TEMP-FPS): where each frame's time goes, for the frame log below
    const auto apT0 = std::chrono::steady_clock::now();
    timespec apC0{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &apC0);
    const int apCore = sched_getcpu();
#endif
    aurora_end_frame();
#if defined(__ANDROID__)
    const auto apT1 = std::chrono::steady_clock::now();
#endif
    if (paceThisFrame) {
        PaceToRetraceBoundary(paceDeadline);
        std::lock_guard<std::mutex> lock(g_viMutex);
        s_lastPacedRetraceCount = g_vi.retraceCount;
    }
#if defined(__ANDROID__)
    const auto apT2 = std::chrono::steady_clock::now();
#endif
    settings_overlay::AdvancePresentedFrame();
    if (g_armplayMenuStepFrames.load(std::memory_order_relaxed) > 0) g_armplayMenuStepFrames.fetch_sub(1, std::memory_order_acq_rel);
    // (ArmPlay 2026-12-14: the fastest-cores experiments that ran here are out again: holding the cores every frame and turning
    // the frame hint session off made it worse, down to 30 FPS in the pause menu)
#if defined(__ANDROID__)
    {
        // ArmPlay: the game's threads back on the fastest cores every 2 s or so (main.cpp, ArmPlayKeepFastCores): the start-up pin
        // doesn't hold when ArmPlay starts the game (measured 2026-12-14: allowed on every core, the game thread 85% busy against
        // about 60% on the fastest ones), as ArmPlay's own emulators also move theirs a little after they start
        // ArmPlay's party online: text ArmPlay puts into the game's memory once it's running (ARMPLAY_GUEST_STRINGS,
        // "ADDRESS=text|ADDRESS=text", hex addresses): Mario Kart Wii's sign-in addresses become the party host's own server
        // (http://<host>:28080/ac and /pr), as ArmPlay's Dolphin patch does, so the recompiled game and Dolphin meet in the same rooms.
        // The server names it looks up go to the host through WIICOMPILED_PRIVATE_WFC_HOST (network_deferred.cpp)
        static bool stringsDone = false;
        static uint32_t stringsLooks = 0;
        if (!stringsDone && ++stringsLooks <= 600) {          // (looked for over the first 10 s: ArmPlay sets it as the game's screen opens)
            if (const char* spec = std::getenv("ARMPLAY_GUEST_STRINGS"); spec != nullptr && *spec != 0) {
                stringsDone = true;
                std::string all(spec);
                size_t start = 0;
                while (start < all.size()) {
                    size_t end = all.find('|', start);
                    if (end == std::string::npos) end = all.size();
                    const std::string item = all.substr(start, end - start);
                    const size_t eq = item.find('=');
                    if (eq != std::string::npos) {
                        const uint32_t addr = static_cast<uint32_t>(std::strtoul(item.substr(0, eq).c_str(), nullptr, 16));
                        const std::string text = item.substr(eq + 1);
                        if (addr >= 0x80000000u && addr < 0x81800000u && text.size() < 120) {
                            for (size_t i = 0; i < text.size(); ++i) Memory::Write8(addr + static_cast<uint32_t>(i), static_cast<uint8_t>(text[i]));
                            Memory::Write8(addr + static_cast<uint32_t>(text.size()), 0);
                            __android_log_print(ANDROID_LOG_INFO, "WiiCompiled", "party online: %08X = %s", addr, text.c_str());
                        }
                    }
                    start = end + 1;
                }
            }
        }
        static uint32_t pinFrames = 0;
        // (armplayNoPinSwitch, 2026-12-24: a test switch: while WiiCompiled/armplay_nopin exists the threads are never moved, left to
        // Android's own scheduling and the speed hint, as normal Android games are; on the Xiaomi something moved them back 18 times a second)
        static int noPin = -1;
        if (noPin < 0) {
            FILE* f = std::fopen((RuntimeConfigFile::ApplicationDataDirectory() / "armplay_nopin").string().c_str(), "r");
            noPin = f != nullptr ? 1 : 0;
            if (f) { std::fclose(f); __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "threads not moved to the fastest cores (armplay_nopin)"); }
        }
        // (armplayPinEverySwitch, 2026-12-24: while WiiCompiled/armplay_pinevery exists the threads found at the look are put back on
        // the fast cores every frame too (ArmPlayKeepFastCoresQuick): the Xiaomi still resets them with Game Turbo gone, and leaving
        // them to Android was worse (21 of 60 seconds on time against 35); never measured before)
        static int pinEvery = -1;
        if (pinEvery < 0) {
            FILE* f = std::fopen((RuntimeConfigFile::ApplicationDataDirectory() / "armplay_pinevery").string().c_str(), "r");
            pinEvery = f != nullptr ? 1 : 0;
            if (f) { std::fclose(f); __android_log_print(ANDROID_LOG_INFO, "DriftDroidPerfHint", "threads put back on the fastest cores every frame (armplay_pinevery)"); }
        }
        ArmPlayPinAutoLoad();
        static uint32_t heatFrames = 0;
        if ((heatFrames++ % 120) == 5) ArmPlayThermalLook();          // (armplayThermalGuard: every 2 s or so)
        const bool autoOff = g_armplayPinAuto == 1 || g_armplayThermalHold;          // (armplayPinAuto: this phone undoes the moves; or too hot)
        if (!noPin && !autoOff && (pinFrames++ % 30) == 10) {
            const int moved = ArmPlayKeepFastCores();
            g_armplayRepinned += moved;  // (TEMP-FPS: how often they were off them, in the frame log)
            ArmPlayPinAutoLook(moved);
        } else if (!noPin && !autoOff && pinEvery) {
            g_armplayRepinned += ArmPlayKeepFastCoresQuick();
        }
        // (armplayFastCoresEveryFrame, off again the same night: on the Xiaomi the threads were back on all 8 cores at every look, a solo
        // race too: Xiaomi's Game Turbo had ArmPlay on its games list (gamebooster_perf_level_cross_process_com.armplay) and keeps
        // resetting them, so moving them every frame would only fight it. ArmPlayKeepFastCoresQuick stays in main.cpp, unused)
    }
    {
        // ArmPlay (TEMP-FPS 2026-12-14): every second with a dropped frame goes to WiiCompiled/armplay_fps.txt (time, frames in that
        // second, the longest gap between two frames), and a line a minute says how many seconds had all 60, for checking whether
        // the game really holds 60 (the counter on screen wobbles by a frame either way)
        using Clock = std::chrono::steady_clock;
        static Clock::time_point secondStart = Clock::now(), last = Clock::now();
        static int frames = 0, seconds = 0, fullSeconds = 0;
        static double longest = 0.0;
        const auto now = Clock::now();
        // the frame's breakdown: the game's own work since the last frame (wall time, and how much of it the thread really ran),
        // handing the frame to the GPU/screen, waiting for the next retrace, and the core it was on
        static Clock::time_point prevEnd = Clock::now();
        static timespec prevCpu{};
        static char worst[220] = "";
        const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
        const double workMs = ms(apT0 - prevEnd);
        const double cpuMs = (apC0.tv_sec - prevCpu.tv_sec) * 1000.0 + (apC0.tv_nsec - prevCpu.tv_nsec) / 1e6;
        prevEnd = apT2;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &prevCpu);
        // (armplayWaitLog, 2026-12-25: the last late frames had the game running ~13 ms of a 27 ms frame: where the rest went. The pacing
        // sleep (waiting for the Wii's next retrace) and the time the thread was ready but had no core (schedstat's run-queue wait);
        // what is left is waiting on something else, a lock or another thread)
        static int64_t prevPace = 0;
        static unsigned long long prevQueue = 0;
        const double paceMs = (t_armplayPaceTotalNs - prevPace) / 1e6;
        prevPace = t_armplayPaceTotalNs;
        unsigned long long runNs = 0, queueNs = 0, slices = 0;
        if (FILE* ss = std::fopen("/proc/thread-self/schedstat", "r")) { if (std::fscanf(ss, "%llu %llu %llu", &runNs, &queueNs, &slices) != 3) queueNs = prevQueue; std::fclose(ss); }
        const double queueMs = prevQueue != 0 && queueNs >= prevQueue ? (queueNs - prevQueue) / 1e6 : 0.0;
        prevQueue = queueNs;
        const double gap = ms(now - last);
        if (gap > longest) {
            std::snprintf(worst, sizeof(worst), " (game %.1f ms, of it running %.1f ms, pacing sleep %.1f ms, waiting for a core %.1f ms, on core %d; present %.1f ms; wait %.1f ms)",
                          workMs, cpuMs, paceMs, queueMs, apCore, ms(apT1 - apT0), ms(apT2 - apT1));
        }
        longest = std::max(longest, gap);
        last = now;
        ++frames;
        if (now - secondStart >= std::chrono::seconds(1)) {
            ++seconds;
            const bool full = frames >= 59 && longest < 25.0;
            if (full) {
                ++fullSeconds;
            }
            if (!full || seconds % 60 == 0) {
                static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_fps.txt").string();
                static bool started = false;          // (a new file each time the game starts)
                if (FILE* f = std::fopen(path.c_str(), started ? "a" : "w")) {
                    started = true;
                    const std::time_t t = std::time(nullptr);
                    char when[16];
                    std::strftime(when, sizeof(when), "%H:%M:%S", std::localtime(&t));
                    if (!full) {
                        // (linkFrameBlame, 2026-12-24: slow frames in a Link race only, with the game running about half of the
                        // frame: how much of this second went to waiting for the GPU thread (GX syncs) and to waiting for the other phone)
                        static u64 prevSyncNanos = 0;
                        u64 syncWaits = 0, syncNanos = 0;
                        AuroraGxSyncSite sites[1];
                        AuroraGetGxSyncStats(&syncWaits, &syncNanos, sites, 0);
                        const double syncMs = (syncNanos - prevSyncNanos) / 1e6;
                        prevSyncNanos = syncNanos;
                        std::fprintf(f, "%s   GX syncs %.0f ms, the other phone %.0f ms this second\n", when, syncMs, ArmPlayLinkTakeWaitMs());
                        cpu_set_t allowed;
                        CPU_ZERO(&allowed);
                        sched_getaffinity(0, sizeof(allowed), &allowed);
                        // (armplayClockLog, 2026-12-25: the Xiaomi ran the first lap and a half at 40-50 ms frames, the game needing 35 ms of
                        // CPU, then 17 ms on the same cores: the clock of the core the game is on now, against its top, to tell a slow
                        // clock from more work)
                        long curKhz = 0, maxKhz = 0;
                        const int core = sched_getcpu();
                        auto readKhz = [](int c, const char* what) { long v = 0; char pth[96]; std::snprintf(pth, sizeof(pth), "/sys/devices/system/cpu/cpu%d/cpufreq/%s", c, what);
                            if (FILE* q = std::fopen(pth, "r")) { if (std::fscanf(q, "%ld", &v) != 1) v = 0; std::fclose(q); } return v; };
                        if (core >= 0) { curKhz = readKhz(core, "scaling_cur_freq"); maxKhz = readKhz(core, "cpuinfo_max_freq"); }
                        std::fprintf(f, "%s %d frames, longest gap %.0f ms%s, allowed on %d cores, put back on the fast ones %d times, floor %d, now core %d at %ld of %ld MHz\n", when,
                                     frames, longest, worst, CPU_COUNT(&allowed), g_armplayRepinned, g_armplayUclamp, core, curKhz / 1000, maxKhz / 1000);
                    }
                    if (seconds % 60 == 0) {
                        std::fprintf(f, "%s -- %d of %d seconds with every frame on time\n", when, fullSeconds, seconds);
                    }
                    std::fclose(f);
                }
            }
            frames = 0;
            longest = 0.0;
            secondStart = now;
            g_armplayRepinned = 0;
        }
    }
#endif
    g_auroraFrameActive.store(false, std::memory_order_release);
    g_auroraFrameHadWork.store(false, std::memory_order_release);
    if (presentedXfb) {
        std::lock_guard<std::mutex> lock(g_viMutex);
        g_vi.hasValidXfb = false;
        g_vi.readyXfb = 0;
    }
    // Pre-warm the next frame so subsequent GX work has a valid frame context.
    {
        UpdateAuroraAndProcessEvents();
        if (BeginAuroraFrame()) {
            g_auroraFrameActive.store(true, std::memory_order_release);
        }
    }
}

// The startup cover (the game disc's banner on the Switch, settings_overlay.cpp) is presented by the
// retrace path once VIInit has run. Before that the game is still in host-side setup - on Switch the
// DVD disc scan, which for Retro Rewind walks thousands of overlay files while the shader prewarm
// reads its cache from the same SD card - and nothing presented at all: the launcher's last splash
// frame sat still for close to a minute (54.6 s measured with Retro Rewind). Those loops call this
// to present the cover through the same unpaced path as the retrace-context black frames, at most
// once per display period, and only while the frame the launcher handed over is still empty.
void VI_HLE_PresentBootFrame() {
#if defined(__SWITCH__)
    static Clock::time_point s_lastBootPresent{};
    const Clock::time_point now = Clock::now();
    if (now - s_lastBootPresent < std::chrono::milliseconds(16) || !settings_overlay::StartupScreenVisible()) {
        return;
    }
    if (!g_auroraFrameActive.load(std::memory_order_acquire) || g_auroraFrameHadWork.load(std::memory_order_acquire) ||
        s_inAdvanceRetrace.load(std::memory_order_acquire) || s_presentSequenceActive.load(std::memory_order_acquire)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        if (g_vi.initialized) {
            return;
        }
    }
    s_lastBootPresent = now;
    settings_overlay::Draw();
    VI_HLE_PresentFrame(false, false);
#endif
}

// -----------------------------------------------------------------------------
// VI_HLE_SetXfbReady - Called by GXCopyDisp to signal EFB->XFB copy completed.
// This marks that we now have valid framebuffer data to present.
// -----------------------------------------------------------------------------
void VI_HLE_SetXfbReady(uint32_t xfbAddr) {
    std::lock_guard<std::mutex> lock(g_viMutex);
    g_vi.hasValidXfb = true;
    g_vi.readyXfb = xfbAddr;
    if (g_vi.currentFrameBuffer == 0 && g_vi.nextFrameBuffer == 0) {
        g_vi.currentFrameBuffer = xfbAddr;
        g_vi.nextFrameBuffer = xfbAddr;
        g_vi.pendingNextFrameBuffer = xfbAddr;
        WriteGuestStateLocked();
    } else if (g_vi.nextFrameBuffer != xfbAddr) {
        g_vi.nextFrameBuffer = xfbAddr;
        g_vi.pendingNextFrameBuffer = xfbAddr;
    }
}

// VIInit (0x801B94A4) and its lower-level helper __VIInit (0x801B9294) both
// program MMIO at 0xCC0020xx on hardware. We skip all hardware access and seed
// the same defaults instead, so the two entry points share one body.
static void SeedViStateForInit(CpuContext* ctx, const char* who)
{
    RT_LOG(RT_TAG_VI) << who << " called: seeding VI state (HLE)" << std::endl;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
    }
    ViSetR3(ctx, 0);
}

extern "C" void VIInit_HLE_801b94a4(CpuContext* ctx)
{
    SeedViStateForInit(ctx, "VIInit_801b94a4");
}
PPC_NATIVE_OVERRIDE_VOID(801B94A4, VIInit_HLE_801b94a4, (CpuContext* ctx), (ctx));

extern "C" void __VIInit_HLE_801b9294(CpuContext* ctx)
{
    SeedViStateForInit(ctx, "__VIInit_801b9294");
}
PPC_NATIVE_OVERRIDE_VOID(801B9294, __VIInit_HLE_801b9294, (CpuContext* ctx), (ctx));

// -----------------------------------------------------------------------------
// Helper stubs referenced by VIInit switch cases (case D variants).
// These are hardware-specific; treat as no-ops to keep control flow intact.
// -----------------------------------------------------------------------------
extern "C" void VIInit_caseD_0_HLE_801b9934(CpuContext* ctx)
{
    (void)ctx;
    RT_LOG(RT_TAG_VI) << "VIInit_caseD_0_801b9934 stubbed" << std::endl;
}
PPC_NATIVE_OVERRIDE_VOID(801B9934, VIInit_caseD_0_HLE_801b9934, (CpuContext* ctx), (ctx));

extern "C" void VIInit_caseD_1_HLE_801b993c(CpuContext* ctx)
{
    (void)ctx;
    RT_LOG(RT_TAG_VI) << "VIInit_caseD_1_801b993c stubbed" << std::endl;
}
PPC_NATIVE_OVERRIDE_VOID(801B993C, VIInit_caseD_1_HLE_801b993c, (CpuContext* ctx), (ctx));

extern "C" void VIInit_caseD_2_HLE_801b9944(CpuContext* ctx)
{
    (void)ctx;
    RT_LOG(RT_TAG_VI) << "VIInit_caseD_2_801b9944 stubbed" << std::endl;
}
PPC_NATIVE_OVERRIDE_VOID(801B9944, VIInit_caseD_2_HLE_801b9944, (CpuContext* ctx), (ctx));

// -----------------------------------------------------------------------------
// VISetPreRetraceCallback (0x801B90F4)
// -----------------------------------------------------------------------------
extern "C" void VISetPreRetraceCallback_HLE_801b90f4(CpuContext* ctx)
{
    const uint32_t newCb = ctx ? ctx->gpr[3] : 0;
    uint32_t prev = 0;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        prev = g_vi.preRetraceCallback;
        g_vi.preRetraceCallback = newCb;
        WriteGuestStateLocked();
    }
    ViSetR3(ctx, prev);
}
PPC_NATIVE_OVERRIDE_VOID(801B90F4, VISetPreRetraceCallback_HLE_801b90f4, (CpuContext* ctx), (ctx));

// -----------------------------------------------------------------------------
// VISetPostRetraceCallback (0x801B9138)
// -----------------------------------------------------------------------------
extern "C" void VISetPostRetraceCallback_HLE_801b9138(CpuContext* ctx)
{
    const uint32_t newCb = ctx ? ctx->gpr[3] : 0;
    uint32_t prev = 0;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        prev = g_vi.postRetraceCallback;
        g_vi.postRetraceCallback = newCb;
        WriteGuestStateLocked();
    }
    ViSetR3(ctx, prev);
}
PPC_NATIVE_OVERRIDE_VOID(801B9138, VISetPostRetraceCallback_HLE_801b9138, (CpuContext* ctx), (ctx));

// -----------------------------------------------------------------------------
// VIGetDTVStatus (0x801BAD38)
// Reads DTV status from VI hardware (MMIO 0xCC00206E). Stub to "not ready".
// -----------------------------------------------------------------------------
extern "C" void VIGetDTVStatus_HLE_801bad38(CpuContext* ctx)
{
    ViSetR3(ctx, 0); // return 0 -> not ready / disabled
}
PPC_NATIVE_OVERRIDE_VOID(801BAD38, VIGetDTVStatus_HLE_801bad38, (CpuContext* ctx), (ctx));

// -----------------------------------------------------------------------------
// VIConfigure & related helpers: translate GXRenderModeObj into guest globals.
// -----------------------------------------------------------------------------
extern "C" void VIConfigure_HLE_801b9f6c(CpuContext* ctx)
{
    // One read of the guest GXRenderModeObj serves both the VI pending state and
    // aurora, rather than unpacking the same 0x39 bytes twice.
    const uint32_t renderModePtr = ctx ? ctx->gpr[3] : 0;
    GXRenderModeObj renderMode{};
    if (!ReadGuestRenderModeObj(renderModePtr, renderMode)) {
        RT_LOG(RT_TAG_VI) << "VIConfigure: invalid GXRenderModeObj pointer 0x"
                  << std::hex << renderModePtr << std::dec << std::endl;
        ViSetR3(ctx, 0);
        return;
    }

    const uint32_t decodedTvFormat =
        ExtractTvFormat(static_cast<uint32_t>(renderMode.viTVmode));
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();

        // Write to PENDING state - will be committed on next retrace after VIFlush
        g_vi.pendingTvFormat = decodedTvFormat;
        g_vi.pendingRetraceInterval = IntervalForFormat(g_vi.pendingTvFormat);
        g_vi.pendingRenderWidth =
            renderMode.viWidth != 0 ? renderMode.viWidth : renderMode.fbWidth;
        g_vi.pendingRenderHeight =
            renderMode.viHeight != 0 ? renderMode.viHeight : renderMode.xfbHeight;
        g_vi.pendingViXOrigin = renderMode.viXOrigin;
        g_vi.pendingViYOrigin = renderMode.viYOrigin;
        g_vi.pendingXfbWidth = renderMode.fbWidth;
        g_vi.pendingXfbHeight =
            renderMode.xfbHeight != 0 ? renderMode.xfbHeight : renderMode.efbHeight;
    }

    ::VIConfigure(&renderMode);

    ViSetR3(ctx, 0);
}
PPC_NATIVE_OVERRIDE_VOID(801B9F6C, VIConfigure_HLE_801b9f6c, (CpuContext* ctx), (ctx));

extern "C" void VIFlush_HLE_801ba9a4(CpuContext* ctx)
{
    uint32_t guestNextFb = 0;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();

        if (g_vi.pendingNextFrameBuffer == 0) {
            try {
                guestNextFb = Memory::Read32(kViNextFrameBufferAddr);
            } catch (const Memory::AccessViolation&) {
                guestNextFb = 0;
            }
            if (guestNextFb == 0) {
                try {
                    guestNextFb = Memory::Read32(kViNextFrameBufferHwAddr);
                } catch (const Memory::AccessViolation&) {
                    guestNextFb = 0;
                }
            }
            if (guestNextFb != 0) {
                g_vi.pendingNextFrameBuffer = guestNextFb;
            }
        }
        
        // Arm only; the commit happens at the next retrace (see ViState).
        g_vi.flushArmed = true;
    }

    // NOTE: We do NOT set hasValidXfb here. Frame readiness is signaled ONLY by
    // GXCopyDisp (which sets hasValidXfb = true), as that's when the EFB->XFB
    // copy is complete and we have a valid frame to present.

    ViSetR3(ctx, 0);
}
PPC_NATIVE_OVERRIDE_VOID(801BA9A4, VIFlush_HLE_801ba9a4, (CpuContext* ctx), (ctx));

extern "C" void VISetNextFrameBuffer_HLE_801baab8(CpuContext* ctx)
{
    const uint32_t fbPtr = ctx ? ctx->gpr[3] : 0;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        // Write to PENDING state - will be committed on next retrace after VIFlush
        g_vi.pendingNextFrameBuffer = fbPtr;
        // Also update guest memory for SDK code that reads this directly
        WriteGuestStateLocked();
    }
    ViSetR3(ctx, 0);
}
PPC_NATIVE_OVERRIDE_VOID(801BAAB8, VISetNextFrameBuffer_HLE_801baab8, (CpuContext* ctx), (ctx));

extern "C" void VIGetNextFrameBuffer_HLE_801bab24(CpuContext* ctx)
{
    uint32_t fb = 0;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        // Return PENDING value - what was set by VISetNextFrameBuffer
        fb = g_vi.pendingNextFrameBuffer;
    }
    ViSetR3(ctx, fb);
    VI_HLE_PollRetrace(ctx);
}
PPC_NATIVE_OVERRIDE_VOID(801BAB24, VIGetNextFrameBuffer_HLE_801bab24, (CpuContext* ctx), (ctx));

extern "C" void VISetBlack_HLE_801bab2c(CpuContext* ctx)
{
    const bool makeBlack = ctx ? (ctx->gpr[3] != 0) : false;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        // Write to PENDING state - will be committed on next retrace after VIFlush
        g_vi.pendingBlack = makeBlack;
    }
    ViSetR3(ctx, 0);
}
PPC_NATIVE_OVERRIDE_VOID(801BAB2C, VISetBlack_HLE_801bab2c, (CpuContext* ctx), (ctx));

extern "C" void VIGetRetraceCount_HLE_801baba4(CpuContext* ctx)
{
    uint32_t count = 0;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        count = g_vi.retraceCount;
    }
    ViSetR3(ctx, count);
    VI_HLE_PollRetrace(ctx);
}
PPC_NATIVE_OVERRIDE_VOID(801BABA4, VIGetRetraceCount_HLE_801baba4, (CpuContext* ctx), (ctx));

extern "C" void VIGetNextField_HLE_801babac(CpuContext* ctx)
{
    bool fieldOdd = false;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        fieldOdd = g_vi.fieldOdd;
    }
    ViSetR3(ctx, fieldOdd ? 1 : 0);
    VI_HLE_PollRetrace(ctx);
}
PPC_NATIVE_OVERRIDE_VOID(801BABAC, VIGetNextField_HLE_801babac, (CpuContext* ctx), (ctx));

extern "C" void VIGetCurrentLine_HLE_801bac48(CpuContext* ctx)
{
    uint32_t height = 480;
    std::chrono::microseconds interval{16666us};
    Clock::time_point last;
    {
        std::lock_guard<std::mutex> lock(g_viMutex);
        EnsureInitializedLocked();
        height = g_vi.xfbHeight;
        interval = g_vi.retraceInterval;
        last = g_vi.lastRetrace;
    }
    const auto now = Clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - last);
    uint32_t line = 0;
    if (interval.count() > 0 && height > 0) {
        const uint64_t scaled = static_cast<uint64_t>(elapsed.count()) * height;
        line = static_cast<uint32_t>(std::min<uint64_t>(height - 1, scaled / interval.count()));
    }
    ViSetR3(ctx, line);
}
PPC_NATIVE_OVERRIDE_VOID(801BAC48, VIGetCurrentLine_HLE_801bac48, (CpuContext* ctx), (ctx));

extern "C" void VIWaitForRetrace_HLE_801b99ec(CpuContext* ctx)
{
    CpuContext* cpu = ctx ? ctx : &GetPersistentCpuContext();
    
    if (Fiber::GuestFiberManager::IsInitialized()) {
        const int32_t irqState = OS__DisableInterrupts_801a65ac();
        uint32_t retraceCount = 0;
        {
            std::lock_guard<std::mutex> lock(g_viMutex);
            EnsureInitializedLocked();
            retraceCount = g_vi.retraceCount;
        }

        do {
            cpu->gpr[3] = kViRetraceQueueAddr;
            OSSleepThread_HLE_801aa9b8(cpu);

            {
                std::lock_guard<std::mutex> lock(g_viMutex);
                EnsureInitializedLocked();
                if (g_vi.retraceCount != retraceCount) {
                    break;
                }
            }
        } while (true);

        OS__RestoreInterrupts_801a65d4(irqState);
    } else {
        std::chrono::microseconds interval{16666us};
        Clock::time_point target;
        {
            std::lock_guard<std::mutex> lock(g_viMutex);
            EnsureInitializedLocked();
            interval = g_vi.retraceInterval;
            target = g_vi.lastRetrace + interval;
        }

        const auto now = Clock::now();
        if (now < target) {
            SleepPreciselyUntil(target, true);
        }
        AdvanceRetrace(cpu, target, true);
    }
    ViSetR3(cpu, 0);
}
PPC_NATIVE_OVERRIDE_VOID(801B99EC, VIWaitForRetrace_HLE_801b99ec, (CpuContext* ctx), (ctx));
