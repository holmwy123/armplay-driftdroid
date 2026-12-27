#pragma once

// ArmPlay big races (armplayBigRacesSites; from MKW100, github.com/vinichenzo279-wq/mkw100, GPL-3.0, a fork of WiiCompiled):
// the calls translated code makes at the sites of projects/mkwii-ntsc-u/mkw100/ (player-slot-sites.txt, array-sites.txt), as
// MKW100 declares them (its guest_abi.h includes the same headers). Racers 0-11 get exactly what the replaced instruction gave.

#include "guest_abi/array_overflow.h"
#include "guest_abi/wide_bytes.h"
#include "guest_abi/kart_scratch.h"
#include "guest_abi/player_slots.h"
