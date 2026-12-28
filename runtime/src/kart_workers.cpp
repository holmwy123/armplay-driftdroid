// mkw100: see kart_workers.h.

#include "kart_workers.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iterator>
#include <memory>
#include <thread>
#if defined(__ANDROID__)
#include <sched.h>
#endif

#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace KartWorkers {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kSpinsBeforeYield = 4000;    // a neighbour is usually done within microseconds
constexpr auto kSpinBetweenLoops = std::chrono::microseconds(200);  // the second loop follows the first at once

void Pause() {
#if defined(__x86_64__)
    _mm_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}

struct alignas(64) PerThread {
    double work = 0, wait = 0;
    uint64_t waits = 0, laterWaits = 0;
    Stats::Later later[48] = {};  // by caller; the last one takes all that do not fit
};

struct Loop {
    const Plan* plan = nullptr;
    uint32_t count = 0, end = 0;  // end: karts handed out (count - 1 with lastOnCaller)
    Work work = nullptr;
    Around around = nullptr;
    void* user = nullptr;
    alignas(64) std::atomic<uint32_t> next{0};
    alignas(64) std::atomic<uint32_t> low{0};     // every kart below this one is done
    alignas(64) std::atomic<int> inside{0};       // helpers still in the loop
};

Loop g_loop;
std::unique_ptr<std::atomic<uint8_t>[]> g_done;
std::vector<uint32_t> g_fenceBelow;               // per kart: 1 + the nearest fence below it, 0 without one
uint32_t g_capacity = 0;
PerThread g_perThread[kMaxThreads];
Stats g_stats;

int g_threads = 1;                                // asked for
int g_started = 0;                                // helper threads that exist
// The loop's number << 8 | how many helpers take part in it. One word, so a helper that sat out a loop and wakes late cannot
// take the next loop's helper count for the old loop's number.
alignas(64) std::atomic<uint32_t> g_generation{0};

thread_local int t_thread = -1;
thread_local uint32_t t_kart = 0;
void (*g_ordered)() = nullptr;                    // RunAlone

template <typename Ready>
void WaitUntil(PerThread& me, Ready ready) {
    if (ready()) return;
    const auto from = Clock::now();
    for (int spins = 0; !ready(); ++spins) {
        if (spins < kSpinsBeforeYield) Pause();
        else std::this_thread::yield();
    }
    ++me.waits;
    me.wait += std::chrono::duration<double>(Clock::now() - from).count();
}

// seq_cst on purpose: of two threads finishing neighbours at least one has to see the other's kart, or `low` stays behind.
void Done(uint32_t kart) {
    g_done[kart].store(1);
    uint32_t low = g_loop.low.load();
    while (low < g_loop.count && g_done[low].load() != 0) {
        if (g_loop.low.compare_exchange_weak(low, low + 1)) ++low;
    }
}

void RunKart(uint32_t kart, int thread, PerThread& me) {
    const Plan& plan = *g_loop.plan;
    if (const uint32_t fence = g_fenceBelow[kart]; fence != 0) {
        WaitUntil(me, [&] { return g_done[fence - 1].load(std::memory_order_acquire) != 0; });
    }
    if (g_fenceBelow[kart + 1] == kart + 1) {  // a fence itself
        WaitUntil(me, [&] { return g_loop.low.load(std::memory_order_acquire) >= kart; });
    }
    for (uint32_t w = plan.first[kart]; w < plan.first[kart + 1]; ++w) {
        const uint32_t other = plan.waits[w];
        WaitUntil(me, [&] { return g_done[other].load(std::memory_order_acquire) != 0; });
    }
    t_kart = kart;
    g_loop.work(g_loop.user, thread, kart);
    Done(kart);
}

void TakeKarts(int thread) {
    PerThread& me = g_perThread[thread];
    const auto from = Clock::now();
    const double waited = me.wait;
    t_thread = thread;
    bool begun = false;  // a helper that comes too late for a kart does not set anything up
    for (;;) {
        const uint32_t kart = g_loop.next.fetch_add(1, std::memory_order_relaxed);
        if (kart >= g_loop.end) break;
        if (!begun && g_loop.around != nullptr) g_loop.around(g_loop.user, thread, true);
        begun = true;
        RunKart(kart, thread, me);
    }
    if (begun && g_loop.around != nullptr) g_loop.around(g_loop.user, thread, false);
    t_thread = -1;
    me.work += std::chrono::duration<double>(Clock::now() - from).count() - (me.wait - waited);
}

void Helper(int thread) {
#if defined(__ANDROID__)
    // (armplayBigRacesPhoneKartThreads) a new thread keeps its maker's cores: the game thread is held to the phone's fastest one or two
    // (main.cpp), and the helpers there too would take turns with it. They may run on any core
    cpu_set_t all;
    CPU_ZERO(&all);
    for (int c = 0; c < CPU_SETSIZE && c < 64; ++c) CPU_SET(c, &all);
    sched_setaffinity(0, sizeof(all), &all);
#endif
    uint32_t seen = 0;
    for (;;) {
        const auto from = Clock::now();
        for (int spins = 1; g_generation.load(std::memory_order_acquire) == seen; ++spins) {
            Pause();
            if (spins % 256 == 0 && Clock::now() - from > kSpinBetweenLoops) g_generation.wait(seen, std::memory_order_acquire);
        }
        // A loop does not end before all its helpers left it, so only loops without this helper can be missed here.
        seen = g_generation.load(std::memory_order_acquire);
        if (thread > int(seen & 0xFF)) continue;
        TakeKarts(thread);
        g_loop.inside.fetch_sub(1, std::memory_order_release);
    }
}

}  // namespace

void SetThreads(int threads) { g_threads = std::clamp(threads, 1, kMaxThreads); }
int Threads() { return g_threads; }
int CurrentThread() { return t_thread; }
uint32_t CurrentKart() { return t_kart; }
void Relax() { Pause(); }

void WaitForEarlier(const char* who) {
    if (t_thread < 0) return;
    if (g_ordered != nullptr) return g_ordered();
    PerThread& me = g_perThread[t_thread];
    const uint32_t kart = t_kart;
    if (g_loop.low.load(std::memory_order_acquire) >= kart) return;
    ++me.laterWaits;
    const double before = me.wait;
    WaitUntil(me, [&] { return g_loop.low.load(std::memory_order_acquire) >= kart; });
    Stats::Later* l = me.later;
    while (l != std::end(me.later) - 1 && l->who != nullptr && l->who != who) ++l;
    if (l->who == nullptr) l->who = who;
    ++l->count;
    l->seconds += me.wait - before;
}

void Run(const Plan& plan, uint32_t count, Work work, Around around, void* user, bool lastOnCaller) {
    if (count == 0) return;
    const auto from = Clock::now();
    if (count > g_capacity) {
        g_capacity = count;
        g_done = std::make_unique<std::atomic<uint8_t>[]>(count);
        g_fenceBelow.resize(count + 1);
    }
    for (uint32_t i = 0; i < count; ++i) g_done[i].store(0, std::memory_order_relaxed);
    for (uint32_t i = 0, f = 0, below = 0; i <= count; ++i) {
        g_fenceBelow[i] = below;  // fences below i
        if (f < plan.fences.size() && plan.fences[f] == i) {
            below = i + 1;
            ++f;
        }
    }
    const int helpers = std::min<int>(g_threads - 1, int(count) - 1);
    for (; g_started < helpers; ++g_started) std::thread(Helper, g_started + 1).detach();

    g_loop.plan = &plan;
    g_loop.count = count;
    g_loop.end = lastOnCaller ? count - 1 : count;
    g_loop.work = work;
    g_loop.around = around;
    g_loop.user = user;
    g_loop.next.store(0, std::memory_order_relaxed);
    g_loop.low.store(0, std::memory_order_relaxed);
    g_loop.inside.store(helpers, std::memory_order_relaxed);
    if (helpers > 0) {
        const uint32_t number = (g_generation.load(std::memory_order_relaxed) >> 8) + 1;
        g_generation.store(number << 8 | uint32_t(helpers), std::memory_order_release);
        g_generation.notify_all();
    }

    TakeKarts(0);
    PerThread& me = g_perThread[0];
    if (lastOnCaller) {
        WaitUntil(me, [&] { return g_loop.low.load(std::memory_order_acquire) >= count - 1; });
        t_thread = 0;
        if (around != nullptr) around(user, 0, true);
        RunKart(count - 1, 0, me);
        if (around != nullptr) around(user, 0, false);
        t_thread = -1;
    }
    WaitUntil(me, [&] { return g_loop.inside.load(std::memory_order_acquire) == 0; });

    ++g_stats.loops;
    g_stats.karts += count;
    g_stats.wallSeconds += std::chrono::duration<double>(Clock::now() - from).count();
}

void RunAlone(uint32_t count, Work work, Around around, void* user, void (*ordered)()) {
    if (count == 0) return;
    g_ordered = ordered;
    for (const int thread : {1, 0}) {
        t_thread = thread;
        around(user, thread, true);
        for (t_kart = thread == 1 ? 0 : count - 1; t_kart < (thread == 1 ? count - 1 : count); ++t_kart) work(user, thread, t_kart);
        around(user, thread, false);
    }
    t_thread = -1;
    g_ordered = nullptr;
}

Stats TakeStats() {
    Stats s = g_stats;
    g_stats = {};
    for (PerThread& t : g_perThread) {
        s.workSeconds += t.work;
        s.waitSeconds += t.wait;
        s.waits += t.waits;
        s.laterWaits += t.laterWaits;
        for (const Stats::Later& l : t.later) {
            if (l.who == nullptr) continue;
            const auto same = std::find_if(s.later.begin(), s.later.end(), [&](const Stats::Later& o) { return o.who == l.who; });
            if (same == s.later.end()) s.later.push_back(l);
            else { same->count += l.count; same->seconds += l.seconds; }
        }
        t = {};
    }
    std::sort(s.later.begin(), s.later.end(), [](const Stats::Later& a, const Stats::Later& b) { return a.seconds > b.seconds; });
    return s;
}

}  // namespace KartWorkers
