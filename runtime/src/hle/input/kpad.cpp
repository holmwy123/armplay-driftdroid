#include "hle_stubs.h"
#include "guest_abi/guest_region.h"
#include "memory.h"
#include "wii_remote_input.h"
#include "runtime_log.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

// KPADStatus (0x84 bytes). Only the fields the game's core-remote path reads are named.
constexpr uint32_t kKpadStatusSize = 0x84;
constexpr uint32_t kKpadHold = 0x00;
constexpr uint32_t kKpadTrig = 0x04;
constexpr uint32_t kKpadRelease = 0x08;
constexpr uint32_t kKpadAcc = 0x0C;
constexpr uint32_t kKpadAccValue = 0x18;
constexpr uint32_t kKpadAccSpeed = 0x1C;
constexpr uint32_t kKpadAccVertical = 0x54;
constexpr uint32_t kKpadDevType = 0x5C;
constexpr uint32_t kKpadWpadErr = 0x5D;
constexpr uint32_t kKpadDataFormat = 0x5F;

// WPADStatus for a core remote: button, acc[3] (100 counts per g), dpd objects, dev, err.
constexpr uint32_t kWpadStatusSize = 0x2A;
constexpr uint32_t kWpadStatusDev = 0x28;
constexpr uint32_t kWpadStatusErr = 0x29;
constexpr float kWpadAccCountsPerG = 100.0f;

// The game reads the remote from more than one buffer per frame; each reader gets its own
// trigger/release edges and its own acceleration delta.
struct ReaderHistory {
    uint32_t statusPtr = 0;
    uint32_t chan = 0;
    uint32_t hold = 0;
    float acc[3] = {0.0f, 0.0f, 0.0f};
};
std::array<ReaderHistory, 4> g_readers{};
uint32_t g_nextReader = 0;

ReaderHistory& ReaderFor(uint32_t statusPtr)
{
    for (auto& reader : g_readers) {
        if (reader.statusPtr == statusPtr) {
            return reader;
        }
    }
    ReaderHistory& reader = g_readers[g_nextReader];
    g_nextReader = (g_nextReader + 1) % g_readers.size();
    reader = ReaderHistory{};
    reader.statusPtr = statusPtr;
    return reader;
}

// KPADEXStatus.cl, in the union after the core fields.
constexpr uint32_t kKpadClHold = 0x60;
constexpr uint32_t kKpadClTrig = 0x64;
constexpr uint32_t kKpadClRelease = 0x68;
constexpr uint32_t kKpadClLeftStick = 0x6C;
constexpr uint32_t kKpadClRightStick = 0x74;
constexpr uint32_t kKpadClTriggerL = 0x7C;
constexpr uint32_t kKpadClTriggerR = 0x80;
constexpr uint8_t kDevClassic = 2;     // WPAD_DEV_CLASSIC
constexpr uint8_t kFormatClassic = 6;  // WPAD_FMT_CLASSIC

// ArmPlay: a remote held still with a Classic Controller on it (WiiRemoteInput::Classic()).
std::array<ReaderHistory, 16> g_classicReaders{};
uint32_t g_nextClassicReader = 0;

// TEMP-CLASSIC: what the game asks for in Classic Controller mode, into the game's console log (a line
// when a channel's buttons change, at most 200 lines a session).
void ClassicTrace(const char* what, uint32_t chan, uint32_t buttons)
{
    static uint32_t last[2][4] = {{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}, {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}};
    static int lines = 0;
    const int k = what[0] == 'u' ? 1 : 0;
    if (chan >= 4 || last[k][chan] == buttons || lines >= 200) {
        return;
    }
    last[k][chan] = buttons;
    ++lines;
    RT_LOGF(RT_TAG_HLE, "classic %s chan %u buttons %04X\n", what, chan, buttons);
}

int32_t ReadClassic(uint32_t chan, uint32_t statusPtr)
{
    const WiiRemoteInput::ClassicSample sample = WiiRemoteInput::ReadClassic(chan);
    ReaderHistory* reader = nullptr;
    for (auto& r : g_classicReaders) {
        if (r.statusPtr == statusPtr && r.chan == chan) {
            reader = &r;
        }
    }
    if (reader == nullptr) {
        reader = &g_classicReaders[g_nextClassicReader];
        g_nextClassicReader = (g_nextClassicReader + 1) % g_classicReaders.size();
        *reader = ReaderHistory{};
        reader->statusPtr = statusPtr;
        reader->chan = chan;
    }
    uint8_t* status = Memory::GetPointer(statusPtr, kKpadStatusSize);
    std::memset(status, 0, kKpadStatusSize);
    // The remote itself lies flat and still (1 g down its Z axis) with no buttons of its own pressed.
    Memory::WriteFloat32(statusPtr + kKpadAcc + 8, -1.0f);
    Memory::WriteFloat32(statusPtr + kKpadAccValue, 1.0f);
    Memory::WriteFloat32(statusPtr + kKpadAccVertical, 1.0f);
    Memory::Write8(statusPtr + kKpadDevType, kDevClassic);
    Memory::Write8(statusPtr + kKpadWpadErr, 0);
    Memory::Write8(statusPtr + kKpadDataFormat, kFormatClassic);
    Memory::Write32(statusPtr + kKpadClHold, sample.buttons);
    ClassicTrace("kpad", chan, sample.buttons);
    Memory::Write32(statusPtr + kKpadClTrig, sample.buttons & ~reader->hold);
    Memory::Write32(statusPtr + kKpadClRelease, reader->hold & ~sample.buttons);
    Memory::WriteFloat32(statusPtr + kKpadClLeftStick, sample.leftStick[0]);
    Memory::WriteFloat32(statusPtr + kKpadClLeftStick + 4, sample.leftStick[1]);
    Memory::WriteFloat32(statusPtr + kKpadClRightStick, sample.rightStick[0]);
    Memory::WriteFloat32(statusPtr + kKpadClRightStick + 4, sample.rightStick[1]);
    Memory::WriteFloat32(statusPtr + kKpadClTriggerL, sample.triggerL);
    Memory::WriteFloat32(statusPtr + kKpadClTriggerR, sample.triggerR);
    reader->hold = sample.buttons;
    return 1;
}

} // namespace

extern "C" int32_t KPAD__Read_HLE(uint32_t chan, uint32_t statusPtr, uint32_t count)
{
    if (statusPtr == 0 || count == 0 || !WiiRemoteInput::RemoteConnected(chan)) {
        return 0;
    }

    if (WiiRemoteInput::Classic()) {
        return ReadClassic(chan, statusPtr);
    }
    const WiiRemoteInput::Sample sample = WiiRemoteInput::Read();
    ReaderHistory& reader = ReaderFor(statusPtr);

    uint8_t* status = Memory::GetPointer(statusPtr, kKpadStatusSize);
    std::memset(status, 0, kKpadStatusSize);
    Memory::Write32(statusPtr + kKpadHold, sample.buttons);
    Memory::Write32(statusPtr + kKpadTrig, sample.buttons & ~reader.hold);
    Memory::Write32(statusPtr + kKpadRelease, reader.hold & ~sample.buttons);

    float speedSquared = 0.0f;
    float valueSquared = 0.0f;
    for (uint32_t i = 0; i < 3; ++i) {
        Memory::WriteFloat32(statusPtr + kKpadAcc + i * 4, sample.acc[i]);
        const float delta = sample.acc[i] - reader.acc[i];
        speedSquared += delta * delta;
        valueSquared += sample.acc[i] * sample.acc[i];
    }
    Memory::WriteFloat32(statusPtr + kKpadAccValue, std::sqrt(valueSquared));
    Memory::WriteFloat32(statusPtr + kKpadAccSpeed, std::sqrt(speedSquared));
    Memory::WriteFloat32(statusPtr + kKpadAccVertical, 1.0f);
    Memory::Write8(statusPtr + kKpadDevType, 0);
    Memory::Write8(statusPtr + kKpadWpadErr, 0);
    Memory::Write8(statusPtr + kKpadDataFormat, 0);

#if !defined(__SWITCH__) && !defined(__ANDROID__)
    // TEMP-WHEEL: print player 1's trick flick whenever it changes.
    if (std::getenv("MKW_TEST_WHEEL_AXES") != nullptr || std::getenv("MKW_TEST_WHEEL_PHONE") != nullptr ||
        std::getenv("MKW_TEST_WHEEL_PROBE") != nullptr) {
        static uint32_t lastFlick = 0xFFFFFFFFu;
        uint32_t manager = 0;
        uint32_t holder = 0;
        if (Memory::TryRead32(MKW_GADDR(809BD70C), manager) && manager != 0 && (holder = manager + 4) != 0) {
            uint32_t word = 0;
            if (Memory::TryRead32(holder + 0x28 + 0x10, word) && word != lastFlick) {
                lastFlick = word;
                std::fprintf(stderr, "[wheel-probe] state+0x10 = %08X (flick byte %u)\n", word, (word >> 8) & 0xFF);
            }
            static uint32_t lastButtons = 0xFFFFFFFFu;
            uint32_t buttons = 0;
            if (Memory::TryRead32(holder + 0x28 + 0x04, buttons) && buttons != lastButtons) {
                lastButtons = buttons;
                std::fprintf(stderr, "[wheel-probe] race buttons %08X remote %04X\n", buttons, sample.buttons);
            }
        }
    }
#endif
    reader.hold = sample.buttons;
    for (uint32_t i = 0; i < 3; ++i) {
        reader.acc[i] = sample.acc[i];
    }

    return 1;
}
PPC_NATIVE_OVERRIDE(80197380, KPAD__Read_HLE, int32_t, (uint32_t chan, uint32_t statusPtr, uint32_t count),
         (chan, statusPtr, count));

extern "C" int32_t KPAD__GetUnifiedWpadStatus_HLE(uint32_t chan, uint32_t statusPtr, uint32_t count)
{
    if (statusPtr == 0 || count == 0 || !WiiRemoteInput::RemoteConnected(chan)) {
        return 0;
    }

    if (WiiRemoteInput::Classic()) {
        // WPADCLStatus: the core status, then the Classic Controller's buttons, sticks (6 bits left,
        // 5 bits right, centred) and triggers (5 bits). The unified buffer has room for the largest kind.
        const WiiRemoteInput::ClassicSample cl = WiiRemoteInput::ReadClassic(chan);
        uint8_t* status = Memory::GetPointer(statusPtr, 0x38);
        std::memset(status, 0, 0x38);
        // The data format after the Classic Controller's fields: the game takes the buttons and sticks only
        // when it is a Classic Controller format (WPAD_FMT_CLASSIC..CLASSIC_ACC_DPD), else it keeps the last ones.
        Memory::Write8(statusPtr + 0x36, kFormatClassic);
        Memory::Write16(statusPtr + 6, static_cast<uint16_t>(static_cast<int16_t>(-kWpadAccCountsPerG)));
        Memory::Write8(statusPtr + kWpadStatusDev, kDevClassic);
        Memory::Write8(statusPtr + kWpadStatusErr, 0);
        Memory::Write16(statusPtr + 0x2A, static_cast<uint16_t>(cl.buttons));
        // Sticks centred and signed: the game (Input::WiiController::UpdateStatesClassic) clamps them to
        // +-254 and scales that to its 0..14; triggers 0..255 (it counts 150 and up as pressed).
        const auto s = [](float v) { return static_cast<uint16_t>(static_cast<int16_t>(std::lround(v * 254.0f))); };
        Memory::Write16(statusPtr + 0x2C, s(cl.leftStick[0]));
        Memory::Write16(statusPtr + 0x2E, s(cl.leftStick[1]));
        Memory::Write16(statusPtr + 0x30, s(cl.rightStick[0]));
        Memory::Write16(statusPtr + 0x32, s(cl.rightStick[1]));
        Memory::Write8(statusPtr + 0x34, static_cast<uint8_t>(std::lround(cl.triggerL * 255.0f)));
        Memory::Write8(statusPtr + 0x35, static_cast<uint8_t>(std::lround(cl.triggerR * 255.0f)));
        ClassicTrace("unified", chan, cl.buttons);
        return 1;
    }
    const WiiRemoteInput::Sample sample = WiiRemoteInput::Read();
    uint8_t* status = Memory::GetPointer(statusPtr, kWpadStatusSize);
    std::memset(status, 0, kWpadStatusSize);
    Memory::Write16(statusPtr, static_cast<uint16_t>(sample.buttons));
    for (uint32_t i = 0; i < 3; ++i) {
        const auto counts = static_cast<int16_t>(std::lround(sample.acc[i] * kWpadAccCountsPerG));
        Memory::Write16(statusPtr + 2 + i * 2, static_cast<uint16_t>(counts));
    }
    Memory::Write8(statusPtr + kWpadStatusDev, 0);
    Memory::Write8(statusPtr + kWpadStatusErr, 0);
    return 1;
}
PPC_NATIVE_OVERRIDE(8019812C, KPAD__GetUnifiedWpadStatus_HLE, int32_t,
         (uint32_t chan, uint32_t statusPtr, uint32_t count), (chan, statusPtr, count));
