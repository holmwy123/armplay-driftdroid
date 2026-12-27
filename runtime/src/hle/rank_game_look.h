#pragma once

#include <cstdint>
#include <vector>

// (armplayBigRacesRankLook) rank_game_look.cpp: the position pictures for 13th and up put together from the game's own 1st-12th.
namespace RankGameLook {
// The game's pictures were read and cut (the first call reads the disc); false: use rank_compose.cpp's drawing.
bool Ready();
// 180x128 RGBA (straight alpha) for `place` of `racers`; empty when not Ready.
std::vector<uint8_t> Rgba(uint32_t place, uint32_t racers);
// The same at the game's full size, as wide as the place needs (`width` px, 128 high): for a wider picture box
std::vector<uint8_t> RgbaWide(uint32_t place, uint32_t racers, int& width);
}
