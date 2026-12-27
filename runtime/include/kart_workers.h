#pragma once

// mkw100: karts of one update loop on several threads, with the result of the game's order.
//
// Karts are handed out in the game's order. A kart starts once every lower-numbered kart it can touch is done (the plan's `waits`),
// so it finds exactly what it finds when they run one after another: karts it can touch below it updated, the ones above it not yet,
// because those wait for it in turn. Karts out of each other's reach run at the same time.
//  - A "fence" kart runs alone: all below it are done, all above it start after it (it looks at every kart).
//  - WaitForEarlier: the running kart goes on once all below it are done, for the few things all karts share whose order matters
//    (random numbers, sounds, effects). Two karts are never past it at the same time as long as both call it first.
// No deadlock is possible: a kart only ever waits for lower numbers, and the lowest one running waits for nobody.

#include <cstdint>
#include <vector>

namespace KartWorkers {

struct Plan {
    // Kart i waits for waits[first[i]] .. waits[first[i + 1] - 1], all below i. first has one more entry than there are karts.
    std::vector<uint32_t> first;
    std::vector<uint32_t> waits;
    std::vector<uint32_t> fences;  // ascending
};

struct Stats {
    uint64_t loops = 0, karts = 0, waits = 0, laterWaits = 0;
    double wallSeconds = 0, workSeconds = 0, waitSeconds = 0;  // work and wait: over all threads
    struct Later { const char* who; uint64_t count; double seconds; };
    std::vector<Later> later;  // WaitForEarlier by caller, the longest waits first
};

inline constexpr int kMaxThreads = 32;
// How many threads run karts, the caller's included; 1: Run is a plain loop. Set between loops only.
void SetThreads(int threads);
int Threads();

using Work = void (*)(void* user, int thread, uint32_t kart);
// Per thread and loop, around the thread's karts (its CPU context). Null: nothing.
using Around = void (*)(void* user, int thread, bool begin);

// Runs work for karts 0 .. count - 1 and returns when all are done. The caller is thread 0. `lastOnCaller`: the last kart runs on
// the caller after all others, so what karts leave behind in shared scratch memory is the last kart's, as in the game.
void Run(const Plan& plan, uint32_t count, Work work, Around around, void* user, bool lastOnCaller);

// Tests: the same on the caller alone, in order and without waiting: all but the last kart as thread 1, the last as thread 0.
// WaitForEarlier calls `ordered` instead.
void RunAlone(uint32_t count, Work work, Around around, void* user, void (*ordered)());

// From inside work: returns once every kart below the running one is done. Outside a parallel loop it returns at once.
void WaitForEarlier(const char* who = __builtin_FUNCTION());  // who: for the statistics
// One step of a short busy wait.
void Relax();
// The thread running a kart of a parallel loop (0: the caller), -1 outside one.
int CurrentThread();
// The kart that thread is running.
uint32_t CurrentKart();

Stats TakeStats();

// The setting ([local_vs] several_cores, F10): on unless switched off. How many threads that gives is up to the PC (kart_loops.cpp).
bool Allowed();
void SetAllowed(bool on);

}  // namespace KartWorkers

// kart_loops.cpp. Keeps what the game's collision code remembers between two calls and puts it back at the end of its life: for
// questions the game does not ask, so that the karts after them find what they would have found. One at a time, on the game's thread,
// outside the karts' loops.
namespace KartScratch {
struct Kept {
    Kept();
    ~Kept();
    Kept(const Kept&) = delete;
    Kept& operator=(const Kept&) = delete;
};
}
