#pragma once

// mkw100: memory the karts' update code keeps at a fixed address between two calls (what the ground under a wheel was, the map
// collision's list of near triangles). Karts that run at the same time (MKW100's kart_loops.cpp) need one each, so the
// instructions that use it are sites (kind scratch, array-sites.txt) and add the thread's offset.
// (ArmPlay big races: karts run on the game's own thread only, so the offset is always 0)

#include <cstdint>

inline uint32_t MKW100_KartScratch(uint32_t address) { return address; }
inline uint32_t MKW100_KartScratchBack(uint32_t address) { return address; }
