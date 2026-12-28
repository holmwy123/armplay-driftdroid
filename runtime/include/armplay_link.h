#pragma once

// ArmPlay "Link race": 2 to 4 phones run the same Mario Kart Wii race in step (lockstep on the race's frames).
// Inert unless ArmPlay starts the game with ARMPLAY_LINK_ROLE set (see armplay_link.cpp for the variables).
// Design notes: the project doc claude/armplay-mkwii-link-race.md.

#include <cstdint>

struct PADStatus;
struct CpuContext;

namespace ArmLink {

bool Active();   // ArmPlay asked for a link (this phone is the host or the guest)
bool IsHost();
int Me();        // this phone's player in the race (its channel): 0 the host, 1.. the guests (linkMultiPhone)
bool Synced();   // a race is running in step right now
int Humans();    // (linkFinishTogether) the human players in the linked race (players 1..n), 0 when no link race

// The local phone's own controllers, read the normal way (pad.cpp registers it): chan 0 is this phone's player.
using LocalReader = void (*)(PADStatus* statuses);
void SetLocalReader(LocalReader reader);

// Once per game frame, from the start of System::InputManager::calc (before the game reads its pads).
// Runs the link (race start, waiting for the other phone, the frame's inputs). May block.
void OnInputFrame(CpuContext* ctx);

// PAD read (pad.cpp): during a synced race fills chan 0..3 with the frame's inputs and returns true;
// otherwise returns false and the normal read happens (MenuPads may then adjust it).
bool FramePads(PADStatus* statuses);
// Outside a synced race, on the host: player 2 copies player 1, so the host can choose for both in the menus.
void MenuPads(PADStatus* statuses);

// The pads as the game gets them (pad.cpp, after FramePads / MenuPads): logs when a channel's controller comes or goes (TEMP: the
// guest's "communication with the controller has been interrupted", 2026-12-18)
void NotePads(const PADStatus* statuses);

// The PC test version's autopilot (armplayTestAutopilotRoute, pad.cpp): where this phone's kart is, and the course's route for
// the computer racers (the KMP's ENPT points, x y z each, in order). False / 0 when there is no race or they can't be found.
bool OwnKartPos(float out[3]);
int CourseRoute(float* xyz, int maxPoints);

// OSGetTime during a synced race: the same value on both phones (from the race's frame number).
bool LinkTime(uint64_t& timeBase);

// RaceConfig::initRace (wrapped in armplay_link_hooks.cpp): before / after the game's own.
void BeforeInitRace(uint32_t raceConfig);
void AfterInitRace(uint32_t raceConfig);
// RaceConfig::Scenario::initRng: in a Link race the guest's race takes the host's two race seeds (seed1/seed2 are changed then)
void HostRaceSeeds(uint32_t scenario, uint32_t& seed1, uint32_t& seed2);
// RaceConfig::Scenario::initRng, first: a Link race with each phone full screen sets the game's player set-up to one screen
void OwnScreenSetup(struct CpuContext* ctx, uint32_t scenario);
// a Link race where each phone runs a 1-player race (one screen, the other person a second human with no screen)
bool OwnScreenOn();
// a line in this phone's log and the other phone's
void Note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

} // namespace ArmLink
