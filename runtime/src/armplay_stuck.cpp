// ArmPlay (armplayStuckTrace, 2026-12-24): when the game stops drawing for 4 seconds while its thread keeps running (a hang, not a
// crash: the phone showed the game frozen with its thread at 100% of a core, 2026-12-24 12:52), the game thread's native call stack
// goes to the console log and logcat ("stuck trace"), again every 15 seconds while it stays stuck. Read the offsets with
// llvm-addr2line against libWiiCompiled.so (its symbol table is kept). Android only; nothing happens while frames come.

#if defined(__ANDROID__)
#include "runtime_log.h"

#include <android/log.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <thread>
#include <unistd.h>
#include <sys/syscall.h>
#include <unwind.h>

namespace {
std::atomic<int> g_gameTid{0};
std::atomic<int64_t> g_lastFrameMs{0};
std::atomic<bool> g_started{false};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void TraceHandler(int) {
    // (diagnostics only: not signal-safe, as the abort trace isn't either)
    struct Trace { uintptr_t pcs[40]; int n = 0; } trace;
    _Unwind_Backtrace([](_Unwind_Context* uc, void* arg) -> _Unwind_Reason_Code {
        auto* t = static_cast<Trace*>(arg);
        if (t->n >= 40) return _URC_END_OF_STACK;
        t->pcs[t->n++] = static_cast<uintptr_t>(_Unwind_GetIP(uc));
        return _URC_NO_REASON;
    }, &trace);
    for (int i = 0; i < trace.n; ++i) {
        Dl_info info{};
        const bool found = dladdr(reinterpret_cast<void*>(trace.pcs[i]), &info) != 0;
        const uintptr_t base = found ? reinterpret_cast<uintptr_t>(info.dli_fbase) : 0;
        const char* lib = found && info.dli_fname ? std::strrchr(info.dli_fname, '/') : nullptr;
        char line[320];
        std::snprintf(line, sizeof(line), "stuck trace #%02d %s+0x%zx %s", i, lib ? lib + 1 : (found && info.dli_fname ? info.dli_fname : "?"),
                      static_cast<size_t>(trace.pcs[i] - base), found && info.dli_sname ? info.dli_sname : "");
        RT_LOG(RT_TAG_RUNTIME) << line << std::endl;
        __android_log_print(ANDROID_LOG_WARN, "WiiCompiled", "%s", line);
    }
    std::fflush(stderr);
}

void Watch() {
    struct sigaction sa{};
    sa.sa_handler = TraceHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGURG, &sa, nullptr);
    int64_t lastReport = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const int64_t now = NowMs();
        const int64_t last = g_lastFrameMs.load(std::memory_order_relaxed);
        const int tid = g_gameTid.load(std::memory_order_relaxed);
        if (tid == 0 || now - last < 4000 || now - lastReport < 15000) continue;
        // only a thread that is running (state R) is stuck: one asleep is the game held (ArmPlay's menu, the phone's home screen)
        char path[64], stat[256] = {};
        std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
        if (FILE* f = std::fopen(path, "r")) { const size_t n = std::fread(stat, 1, sizeof(stat) - 1, f); stat[n] = 0; std::fclose(f); }
        const char* close = std::strrchr(stat, ')');
        if (close == nullptr || close[1] == 0 || close[2] != 'R') continue;
        lastReport = now;
        RT_LOG(RT_TAG_RUNTIME) << "stuck: no frame for " << (now - last) << " ms, the game thread " << tid << " is running: its stack follows" << std::endl;
        __android_log_print(ANDROID_LOG_WARN, "WiiCompiled", "stuck: no frame for %lld ms (thread %d)", static_cast<long long>(now - last), tid);
        syscall(SYS_tgkill, getpid(), tid, SIGURG);
    }
}
}  // namespace

extern "C" void ArmPlayStuckWatch_Frame() noexcept {
    g_lastFrameMs.store(NowMs(), std::memory_order_relaxed);
    if (!g_started.exchange(true)) {
        g_gameTid.store(static_cast<int>(gettid()), std::memory_order_relaxed);
        try { std::thread(Watch).detach(); } catch (...) { }
    }
}
#else
extern "C" void ArmPlayStuckWatch_Frame() noexcept {}
#endif
