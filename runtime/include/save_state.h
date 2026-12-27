#pragma once

// mkw100: save states (hle/save_state.cpp). F5 keeps the race as it is, F8 goes back to there: offline, in the race that runs, and only
// while the game does.
//
// Most of a race is in the guest's memory, which is kept whole. What this runtime remembers of a race in variables of its own has to be
// named, next to the variables:
//
//   MKW_SAVE_STATE(g_knockout, g_knockoutOrder);
//
// Anything that can be copied will do, atomics and containers too. Settings, caches that check themselves, logs and counters for the log
// stay out. A test run lists what changed and was not named (MKW100_TEST_SAVE_STATE_CHECK).

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace SaveState {

namespace Detail {

template <class T> struct Copier {
    using Kept = T;
    static void Take(const T& variable, Kept& kept) { kept = variable; }
    static void Put(T& variable, const Kept& kept) { variable = kept; }
};
template <class T> struct Copier<std::atomic<T>> {
    using Kept = T;
    static void Take(const std::atomic<T>& variable, Kept& kept) { kept = variable.load(); }
    static void Put(std::atomic<T>& variable, const Kept& kept) { variable.store(kept); }
};
template <class Array, class T, std::size_t N> struct ArrayCopier {
    using Kept = std::array<typename Copier<T>::Kept, N>;
    static void Take(const Array& variable, Kept& kept) { for (std::size_t i = 0; i < N; ++i) Copier<T>::Take(variable[i], kept[i]); }
    static void Put(Array& variable, const Kept& kept) { for (std::size_t i = 0; i < N; ++i) Copier<T>::Put(variable[i], kept[i]); }
};
template <class T, std::size_t N> struct Copier<T[N]> : ArrayCopier<T[N], T, N> {};
template <class T, std::size_t N> struct Copier<std::array<T, N>> : ArrayCopier<std::array<T, N>, T, N> {};

template <class T> std::shared_ptr<void> Take(const void* variable) {
    auto kept = std::make_shared<typename Copier<T>::Kept>();
    Copier<T>::Take(*static_cast<const T*>(variable), *kept);
    return kept;
}
template <class T> void Put(void* variable, const void* kept) {
    Copier<T>::Put(*static_cast<T*>(variable), *static_cast<const typename Copier<T>::Kept*>(kept));
}

struct Variable {
    const char* file;
    const char* names;  // all of its line
    void* address;
    std::size_t size;
    std::shared_ptr<void> (*take)(const void*);
    void (*put)(void*, const void*);
    std::shared_ptr<void> first;  // of a function's own variable: as it began, for a state from before that
};
void Add(Variable variable);

struct Keep {
    template <class... T> Keep(const char* file, const char* names, T&... variables) {
        (Add({file, names, &variables, sizeof(T), &Take<T>, &Put<T>, nullptr}), ...);
    }
};
struct KeepOwn {
    template <class... T> KeepOwn(const char* file, const char* names, T&... variables) {
        (Add({file, names, &variables, sizeof(T), &Take<T>, &Put<T>, Take<T>(&variables)}), ...);
    }
};

} // namespace Detail

// What copying alone does not do. All on the game's thread, with the threads that draw, mix the sound and run karts at rest.
struct Part {
    const char* name;
    const char* (*busy)();  // why no state can be kept or put back at this moment, or null; may be left out
    void (*save)();
    void (*load)();         // after all variables are back
};
struct KeepPart {
    explicit KeepPart(const Part& part);
};

// A race step is done, and the game leaves the race (race_oracle.cpp).
void RaceFrame(std::uint32_t raceinfo);
void RaceLeft();
// Tests: the race step just done and the hash of all steps so far (race_oracle.cpp).
void TestFrame(std::uint32_t frame, std::uint64_t trajectory);

// The keys, and the line on the screen that says what came of it (settings_overlay.cpp).
void HandleKey(std::uint32_t scancode, bool down);
void DrawHud();

} // namespace SaveState

#define MKW_SAVE_STATE_JOIN2(a, b) a##b
#define MKW_SAVE_STATE_JOIN(a, b) MKW_SAVE_STATE_JOIN2(a, b)
#define MKW_SAVE_STATE(...) \
    [[maybe_unused]] static const SaveState::Detail::Keep MKW_SAVE_STATE_JOIN(kSaveState, __COUNTER__)(__FILE__, #__VA_ARGS__, __VA_ARGS__)
// The same for a function's own static variables, right after them.
#define MKW_SAVE_STATE_OWN(...) \
    [[maybe_unused]] static const SaveState::Detail::KeepOwn MKW_SAVE_STATE_JOIN(kSaveState, __COUNTER__)(__FILE__, #__VA_ARGS__, __VA_ARGS__)
#define MKW_SAVE_STATE_PART(...) \
    [[maybe_unused]] static const SaveState::KeepPart MKW_SAVE_STATE_JOIN(kSaveState, __COUNTER__)(SaveState::Part{__VA_ARGS__})
