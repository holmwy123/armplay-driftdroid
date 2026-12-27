#pragma once

#include <cstdint>

struct CpuContext;

// mkw100 knockout: every so many seconds the racers at the back go out, until one is left (chaos.h: knockout, knockout_racers,
// knockout_me). Offline Grand Prix and VS races with any number of racers.
namespace Knockout {

void NewRace();  // a race is set up: nobody is out (chaos.cpp)
// Game thread, once a race step after Raceinfo::Update (race_oracle.cpp).
void RaceFrame(CpuContext* ctx, uint32_t raceinfo);

// The rest from any thread while the race steps.
bool Any();                       // somebody is out
bool Out(uint32_t racer);         // this one is
double PlaceKey(uint32_t racer);  // for race_positions.cpp: below everybody still in, the later out the higher
// Out, and its kart has vanished: nothing of it needs calculating any more.
bool Gone(uint32_t racer);
bool GoneKart(uint32_t kart);     // a Kart::Player*

void DrawHud();  // how many are left and when the next ones go (settings_overlay.cpp)

} // namespace Knockout
