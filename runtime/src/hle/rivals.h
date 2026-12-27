#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

// mkw100: who the computer racers are. A mix of kinds, each a character (or any), a vehicle (or any that fits) and a share of the
// field: all Funky Kongs on the Flame Runner, all on the Quacker, half Bowsers and half Daisies, 100 Bowsers against 100 Marios.
// Offline Grand Prix, VS and battle: F10 VS ([local_vs] rivals in Config.toml) for races from the menus, --race-rivals= for a race
// started straight away (boot_race.cpp, scripts/mkw100/start-race.ps1). Off by default.
//
// Written as <character>:<vehicle>:<share>,... with the game's ids or the word any, and "together" as one more entry: each kind then
// starts in one block, the first in front, instead of mixed. "3:any:100,0:any:100" is half Bowsers, half Marios.
namespace Rivals {

struct Pick { uint32_t character, vehicle; };

bool ParseArgument(std::string_view arg);  // --race-rivals=

// One for each of `racers` computer racers in the order of their slots, which start back to front. Empty: no mix is set.
std::vector<Pick> DealForMenuRace(uint32_t racers, uint32_t seed);  // seed: another order of "any" for each series
std::vector<Pick> DealForStartedRace(uint32_t racers);              // the same each time

void DrawSetting();  // F10, VS (local_vs.cpp)

} // namespace Rivals
