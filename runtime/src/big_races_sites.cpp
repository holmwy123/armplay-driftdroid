// ArmPlay big races (armplayBigRacesSites; from MKW100, github.com/vinichenzo279-wq/mkw100, GPL-3.0): the site helpers as the
// 12-racer game (milestone A, see big_races_sites.h): each returns what the replaced instruction gave.

#include "big_races_sites.h"
#include "memory.h"

extern "C" {
uint32_t MKW100_PlayerSlotOffset(uint32_t index) { return index * 0xF0u; }
uint32_t MKW100_PlayerSlotAddress(uint32_t slot, uint32_t displacement) { return slot + displacement; }
uint32_t MKW100_IndexScaled(uint32_t scaled, uint32_t, uint32_t) { return scaled; }
uint32_t MKW100_ArrayStep(uint32_t pointer, uint32_t, uint32_t stride, uint32_t) { return pointer + stride; }
uint32_t MKW100_IndexedBase(uint32_t base, uint32_t, uint32_t, uint32_t, uint32_t) { return base; }
uint32_t MKW100_IndexedRestore(uint32_t base, uint32_t, uint32_t, uint32_t) { return base; }
uint32_t MKW100_IndexedAdd(uint32_t a, uint32_t b, uint32_t, uint32_t, uint32_t) { return a + b; }
// (id 2 replaced an lbz of a racer count; the others an lwz)
uint32_t MKW100_LoadHook(uint32_t base, int32_t disp, uint32_t id) {
    const uint32_t at = base + static_cast<uint32_t>(disp);
    return id == 2 ? Memory::Read8(at) : Memory::Read32(at);
}
uint32_t MKW100_ObjectArrayAdd(uint32_t object, uint32_t scaled, uint32_t, uint32_t, uint32_t) { return object + scaled; }
// (an extsb: 0xFF is -1; with 12 racers the other values are 0..11, positive either way)
uint32_t MKW100_RacerByte(uint32_t value) { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(value & 0xFF))); }
uint32_t MKW100_TraceSignedByte(uint32_t value, uint32_t) { return value; }
uint32_t MKW100_TraceByte(uint32_t value, uint32_t) { return value; }
uint32_t MKW100_WideLoad(uint32_t base, int32_t disp) { return Memory::Read8(base + static_cast<uint32_t>(disp)); }
void MKW100_WideStore(uint32_t value, uint32_t base, int32_t disp) { Memory::Write8(base + static_cast<uint32_t>(disp), static_cast<uint8_t>(value)); }
void MKW100_WideForget(uint32_t, int32_t, uint32_t) {}
uint32_t MKW100_WideTrunc(uint32_t value, uint32_t shift) { return (value & 0xFFu) << shift; }
void MKW100_TraceTrunc(uint32_t, uint32_t) {}
void MKW100_TraceWide(uint32_t, int32_t, uint32_t, uint32_t) {}
}
