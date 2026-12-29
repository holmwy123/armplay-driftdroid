#pragma once
#include <cstdint>
#include <vector>
struct CpuContext;
namespace LocalVs {
void Initialize();
void DrawSettings();
void DrawHud();
void TestItems(CpuContext* ctx, uint32_t raceinfo);
// F10 "Finish race / battle now" and MKW100_TEST_FINISH, polled every race frame.
void PollFinishNow(CpuContext* ctx);
// Everybody still racing finishes now, in the order they are in, from this race time on (knockout.cpp).
void FinishRace(CpuContext* ctx, uint32_t ms);
// Adaptive frame skip past 12 racers: 30 FPS rendering while the race cannot keep 60, every race frame.
void AdaptiveFramerate(CpuContext* ctx);
// The running race at half rendering rate (on) or as AdaptiveFramerate has it (off), for a netplay
// watcher catching up (netplay.cpp). ctx null: only lets AdaptiveFramerate decide again.
void ForceHalfRate(CpuContext* ctx, bool on);
void PrepareRace(uint32_t racedata);
// After RaceConfig::InitRace: past 12 racers in GP, every racer's start position from the cup standings.
void AfterInitRace(uint32_t racedata);
bool UnlocksEnabled();
// The menu series whose CPU roster is dealt (1, 2, ...; 0 before the first). Direct-boot races keep 0.
uint32_t SeriesId();
// "Impossible CPUs": Hard CPUs get the faster speed and always-on action tables of ai_impossible.cpp.
bool ImpossibleCpus();  // CpuTier() > 0
// Above Hard (ai_impossible.cpp): 0 none, 1 Very Hard, 2 Impossible. The CPU row's top options.
int CpuTier();
void SetCpuTier(int tier);
// The CPU speed added above Hard (ai_impossible.cpp) for tier 1 (Very Hard) and 2 (Impossible), F10.
int CpuSpeedBoost(int tier);
// Retro Rewind Lap KO past 12 racers: knockouts per lap, 1-25, or 0 for Retro Rewind's own setting (F10).
int LapKoPerLap();  // --race-very-hard / --race-impossible, for this run only
// Racers for the next single-player VS series, 1..PlayerSlots::kMaxPlayers (F10 and the VS rules page).
int DesiredCount();
// The most racers this start of this product runs.
int MaxRacers();
// The same online, where nobody has tried more than 255.
int MaxOnlineRacers();
// What this start of the game is made for: up to 255 racers, or the racers setting (or --race-players)
// rounded up to a multiple of 2048. The renderer's frame buffers and the second extra RAM (guest_abi/memory.h) are
// made once, so MaxRacers stays there until the next start. Called once, before the guest memory and
// the renderer are made; without it MaxRacers stays at 2048.
uint32_t PlanStart(uint32_t bootPlayers);
// The renderer's frame buffers for that, in bytes (0: its own sizes), and how many staging buffers
// hold all of them together. [local_vs] graphics_memory: "save" makes 2 of those instead of 5, "full"
// never does, "auto" does past 2048 racers on a PC with less than 24 GB.
struct FrameBuffers { uint64_t vertex, uniform, index, storage; uint32_t staging; };
FrameBuffers StartFrameBuffers();
// Local players in the menu scenario (slots 0-3 of type 0), for split screen.
uint32_t LocalPlayers();
// Local players the menus were entered with (1P-4P): the section's own count, 0 without a section.
uint32_t SectionLocalPlayers();
// [local_vs] speedometer (F10): the race HUD speedometer (hud_speedometer.cpp; ImGui in mod products).
bool SpeedometerEnabled();
void SetDesiredCount(int count);
// (armplayBigRacesRacerSteps, 2026-12-28) the counts the in-game Racers rows step through: 12, 16, 20, 24, 30, 36, 50, 75, 100, 150, 200, 250, 500, 1000
// up to the limit (and the setting's own count where it is none of them); one at a time from 100 down to 20 was a nightmare (user)
int RacerStepCount();
int RacerLimit();   // (armplayBigRacesRacerLimit) the most the setting takes: 1000 on a phone
int RacerStepValue(int option);
int RacerStepIndex(int count);
// (armplayBigRacesRacersFromFile) [local_vs] players read again from Config.toml when it changed since (the app's picker writes it
// while the game runs): at the start of each Grand Prix or VS set, so Grand Prix gets a changed count too
void RefreshDesiredCountFromFile();
// Retro Rewind KO past 12 (rr_ko_modes.cpp): the series goes on with these racers of the last race,
// in this order (the menu scenario was compacted the same way).
void KoKeep(const std::vector<uint32_t>& kept);
// [local_vs] laps (F10): laps for offline GP and VS races, 1..9; 0 keeps the game's 3 (race_laps.cpp).
int Laps();
bool CrowdThrough();  // past 255 racers: karts in a jam near the camera pass through each other (far_pairs.cpp)
bool PlaceSound();  // the sound when a player's place changes, in any race (rank_sound_pitch.cpp)
void SetBootLaps(int laps);  // --race-laps, for this run only
// The results after the race roll by themselves from your place up to the winner ([local_vs] results_scroll, F10; --race-results=scroll for
// one run). A recorded video goes on until they are there (race_recorder.cpp).
void ScrollResultsThisRun();
void NewRaceResults();
bool ResultsStillScroll();
// The run's --race-laps (0: none) and --race-very-hard / --race-impossible tier (0: none), and back to
// none (netplay applies the host's instead).
int BootLaps();
int BootCpuTier();
void ResetBootOptions();
// Expanded (13+) offline VS balancing, F10 and Config.toml [local_vs] scoring / item_distribution.
enum class Scoring : uint32_t { ClassicSpread, ClassicTop12, Linear };
enum class ItemDistribution : uint32_t { Even, Generous, Tight, ClassicTop11 };
ItemDistribution CurrentItemDistribution();
// Debug item cycler (runtime/src/hle/item_cycler.cpp), any offline race.
enum class ItemCycler : uint32_t { Off, Debug, Infinite };
ItemCycler CurrentItemCycler();
// Points for finishing `place` (1-based) of `count` racers under the current scoring.
uint32_t PointsFor(uint32_t place, uint32_t count);
// A racer's series points. The game's fields (menu and race scenario player +0xDA, before the last race +0xD8) are u16, and a
// win among 10,240 racers is 12,800 points: they stop at 65,535 and the whole number is kept here. `field` is what the game has.
uint32_t SeriesTotal(uint32_t racer, uint32_t field);
// The next race: the totals become the points before it, as +0xDA -> +0xD8.
void AdvanceSeriesTotals();
// The awards: the whole points of the racers in slots 0 to 11, which the page shows.
void SetAwardTotals(std::vector<uint32_t> totals);
// The 0-based ItemSlot.bin row (of `rows`) that race position `position` (0-based) of `count` draws from.
uint32_t ItemRowFor(uint32_t position, uint32_t count, uint32_t rows);
uint32_t ItemRowFor(uint32_t position, uint32_t count, uint32_t rows, ItemDistribution distribution);
}
