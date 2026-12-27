#pragma once

// ArmPlay big races (armplayBigRacesSites; from MKW100, github.com/vinichenzo279-wq/mkw100, GPL-3.0, a fork of WiiCompiled).
// The calls translated code makes at the sites of projects/mkwii-ntsc-u/mkw100/ (player-slot-sites.txt, array-sites.txt) when the
// project names those lists. This first version (milestone A) is the 12-racer game: every helper does exactly what the
// instruction it replaced did (MKW100's own helpers do the same for racers 0-11), so a build with every site rewritten must play
// like the normal one; that proves the USA site lists before any racer past 12 exists.

#include <cstdint>

extern "C" {
uint32_t MKW100_PlayerSlotOffset(uint32_t index);
uint32_t MKW100_PlayerSlotAddress(uint32_t slot, uint32_t displacement);
uint32_t MKW100_IndexScaled(uint32_t scaled, uint32_t classId, uint32_t stride);
uint32_t MKW100_ArrayStep(uint32_t pointer, uint32_t classId, uint32_t stride, uint32_t origin);
uint32_t MKW100_IndexedBase(uint32_t base, uint32_t offset, uint32_t table, uint32_t size, uint32_t shadow);
uint32_t MKW100_IndexedRestore(uint32_t base, uint32_t table, uint32_t size, uint32_t shadow);
uint32_t MKW100_IndexedAdd(uint32_t a, uint32_t b, uint32_t table, uint32_t size, uint32_t shadow);
uint32_t MKW100_LoadHook(uint32_t base, int32_t disp, uint32_t id);
uint32_t MKW100_ObjectArrayAdd(uint32_t object, uint32_t scaled, uint32_t stride, uint32_t offset, uint32_t shadow);
uint32_t MKW100_RacerByte(uint32_t value);
uint32_t MKW100_TraceSignedByte(uint32_t value, uint32_t address);
uint32_t MKW100_TraceByte(uint32_t value, uint32_t address);
uint32_t MKW100_WideLoad(uint32_t base, int32_t disp);
void MKW100_WideStore(uint32_t value, uint32_t base, int32_t disp);
void MKW100_WideForget(uint32_t base, int32_t disp, uint32_t size);
uint32_t MKW100_WideTrunc(uint32_t value, uint32_t shift);
void MKW100_TraceTrunc(uint32_t value, uint32_t site);
void MKW100_TraceWide(uint32_t base, int32_t disp, uint32_t size, uint32_t site);
}

// (MKW100 runs karts on several threads, each with its own scratch area; one thread here, so the scratch is the game's own)
inline uint32_t MKW100_KartScratch(uint32_t address) { return address; }
inline uint32_t MKW100_KartScratchBack(uint32_t address) { return address; }
