#pragma once

#include <cstdint>
#include <string_view>

// mkw100: a race can be watched from behind somebody else: the leader, the middle of the biggest crowd, or like on TV with a new
// view every few seconds. For races the computer drives (F9, --race-camera, scripts/mkw100/start-race.ps1). Only the picture
// changes: the race, the place shown and the items are still those of the player's racer. Offline, one player.
namespace TvCamera {

enum View : int { kYou, kLeader, kCrowd, kTv, kViews };
const char* Name(int view);
int ByWord(std::string_view word);  // you, leader, crowd or tv; -1 for anything else

bool ParseArgument(std::string_view arg);  // --race-camera=you|leader|crowd|tv (boot_race.cpp)

// Any thread.
void Set(int view);
int Current();

// Game thread.
void RaceFrame(uint32_t raceinfo);  // once a race step: who is shown (race_oracle.cpp)
// The race camera's view is about to be worked out from its position and target: puts them behind the kart to show, and says
// whether it did (chaos.cpp's wrapper of EGG::LookAtCamera::DoUpdateMatrix).
bool Place(uint32_t camera);

} // namespace TvCamera
