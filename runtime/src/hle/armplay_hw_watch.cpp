// (armplayBigRacesHwWatch) debugging, PC test version only: a hardware write watch on one guest word, armed from the
// engine's own code (ArmPlayHwWatch::Arm). Every write to the word logs the new value, the translated function that
// was running and the guest link register ([hw-watch] in the log; the first 40). Windows x64 only: the CPU's debug
// registers on every thread of the game. Elsewhere Arm does nothing.

#include "armplay_hw_watch.h"

#include "abi_bridge.h"
#include "guest_flat_memory.h"
#include "memory.h"
#include "recomp_mod_loader.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace ArmPlayHwWatch {

#ifdef _WIN32
namespace {
std::atomic<uint32_t> g_guest{0};
std::atomic<uint32_t> g_hits{0};
void* g_handler = nullptr;

LONG CALLBACK Handler(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = info->ContextRecord;
    if ((c->Dr6 & 1) == 0) return EXCEPTION_CONTINUE_SEARCH;
    c->Dr6 = 0;
    const uint32_t guest = g_guest.load();
    if (g_hits.fetch_add(1) < 40 && guest != 0) {
        const uint8_t* p = MKW_FLAT_GUEST_BASE + guest;
        const uint32_t value = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
        const CpuContext* cpu = TryGetCpuContext();
        std::fprintf(stderr, "[hw-watch] 0x%08X <- 0x%08X in guest 0x%08X lr=0x%08X r3=0x%08X r31=0x%08X host rip=0x%llX\n", guest,
                     value, RecompMod::CurrentTranslatedExecutionAddress(), cpu ? cpu->lr : 0, cpu ? cpu->gpr[3] : 0,
                     cpu ? cpu->gpr[31] : 0, (unsigned long long)c->Rip);
        std::fflush(stderr);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void SetAll(uint64_t host) {
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    int armed = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE h = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (h == nullptr) continue;
        if (SuspendThread(h) != DWORD(-1)) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(h, &ctx)) {
                ctx.Dr0 = host;
                ctx.Dr7 = (ctx.Dr7 & ~0xF0003ull) | 1ull | (1ull << 16) | (3ull << 18);  // L0, write, 4 bytes
                armed += SetThreadContext(h, &ctx) ? 1 : 0;
            }
            ResumeThread(h);
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    std::fprintf(stderr, "[hw-watch] watching 0x%08X on %d threads\n", g_guest.load(), armed);
}
} // namespace

void Arm(uint32_t guest) {
    guest &= ~3u;
    if (guest == 0 || g_guest.load() == guest) return;
    g_guest = guest;
    if (g_handler == nullptr) g_handler = AddVectoredExceptionHandler(1, Handler);
    const uint64_t host = reinterpret_cast<uint64_t>(MKW_FLAT_GUEST_BASE) + guest;
    std::thread([host] { SetAll(host); }).join();  // (another thread, so the calling one gets the registers too)
}
#else
void Arm(uint32_t) {}
#endif

} // namespace ArmPlayHwWatch
