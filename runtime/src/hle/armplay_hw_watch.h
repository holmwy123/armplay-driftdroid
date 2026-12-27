#pragma once

#include <cstdint>

// (armplayBigRacesHwWatch) armplay_hw_watch.cpp: a hardware write watch on one guest word (PC test version, Windows).
namespace ArmPlayHwWatch {
// Watches writes to the aligned word at `guest` on every thread from now on (replaces the last one). No-op off Windows.
void Arm(uint32_t guest);
}
