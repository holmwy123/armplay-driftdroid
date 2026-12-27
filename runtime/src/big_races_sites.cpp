// ArmPlay big races (armplayBigRacesSites; from MKW100, GPL-3.0): the one site helper whose MKW100 home (cc200.cpp, 200cc) isn't
// ported: loadhook sites read through it. (The other helpers are MKW100's own: hle/player_slots.cpp, hle/array_overflow.cpp,
// hle/wide_bytes.cpp.)

#include "big_races_sites.h"
#include "memory.h"

#include <algorithm>

// (id 2: an lbz of a racer count, at most 256; the others the word itself: MKW100's id 1 is 200cc's brake-drift sound)
extern "C" uint32_t MKW100_LoadHook(uint32_t base, int32_t disp, uint32_t id) {
    const uint32_t at = base + static_cast<uint32_t>(disp);
    if (id == 2) return std::min<uint32_t>(WideBytes::Read(at), 0x100);
    return Memory::Read32(at);
}
