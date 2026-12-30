#if defined(__ANDROID__)
#include <android/log.h>
#endif
#include "hle_stubs.h"
#include "guest_abi/guest_region.h"
#include "memory.h"
#include "hle/controller_status_contract.h"
#include "wii_remote_input.h"
#include "runtime_log.h"
#include "armplay_link.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <dolphin/pad.h>

namespace {

void WritePadStatus(uint32_t base, const PADStatus& status) {
    const auto guestStatus = PadStatusContract::Encode({
        status.button,
        status.stickX,
        status.stickY,
        status.substickX,
        status.substickY,
        status.triggerL,
        status.triggerR,
        status.analogA,
        status.analogB,
        status.err,
    });
    uint8_t* dst = Memory::GetPointer(base, guestStatus.size());
    std::memcpy(dst, guestStatus.data(), guestStatus.size());
}

} // namespace

extern "C" uint32_t PAD__Init_HLE()
{
    return PADInit() ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF2F0, PAD__Init_HLE, uint32_t, (), ());

// RaceManager instance (PAL); non-zero while a race is loaded. Its stage is the word at +0x28
// (Raceinfo::IsAtLeastStage, 0x80536230): 0 intro, 1 countdown, 2 racing, then finished.
const uint32_t kRaceInstancePointer = MKW_GADDR(809BD730);
constexpr uint32_t kRaceStageOffset = 0x28;
constexpr uint32_t kRaceStageRacing = 2;
// RaceScene::isPaused (0x80554E14): the scene's own flag (byte +0x4C of the scene at 0x809BD6F8),
// or the current UI section's (byte +0x38B of *SectionManager, SectionManager at 0x809C1E38), which
// is the one the pause menu sets.
const uint32_t kGameScenePointer = MKW_GADDR(809BD6F8);
constexpr uint32_t kGameScenePausedOffset = 0x4C;
const uint32_t kSectionManagerPointer = MKW_GADDR(809C1E38);
constexpr uint32_t kSectionPausedWord = 0x388; // the flag is this word's last byte (+0x38B)

// The player is driving: a race is under way and not paused. The pause menu, its quit
// confirmation and the menus after the finish need the stick and D-pad as a cursor instead.
#if defined(__SWITCH__)
extern "C" void AuroraSwitchSetDriving(int driving);
#endif
#if defined(__ANDROID__)
extern "C" bool AndroidMotionSteer(float* value);  // android_touch_controls.cpp
#endif

// Last answer of PlayerIsDriving(), for the Android app's tilt steering (android_touch_controls.cpp).
static std::atomic<bool> g_playerDriving{false};
extern "C" bool RuntimePlayerIsDriving() { return g_playerDriving.load(std::memory_order_relaxed); }

static bool PlayerIsDriving()
{
    uint32_t race = 0;
    uint32_t stage = 0;
    if (!Memory::TryRead32(kRaceInstancePointer, race) || race == 0 ||
        !Memory::TryRead32(race + kRaceStageOffset, stage) || stage != kRaceStageRacing) {
        return false;
    }
    uint32_t scene = 0;
    uint32_t word = 0;
    if (Memory::TryRead32(kGameScenePointer, scene) && scene != 0 &&
        Memory::TryRead32(scene + kGameScenePausedOffset, word) && (word >> 24) != 0) {
        return false;
    }
    uint32_t sections = 0;
    uint32_t section = 0;
    if (Memory::TryRead32(kSectionManagerPointer, sections) && sections != 0 &&
        Memory::TryRead32(sections, section) && section != 0 &&
        Memory::TryRead32(section + kSectionPausedWord, word) && (word & 0xFF) != 0) {
        return false;
    }
    return true;
}

#if defined(__ANDROID__)
// ArmPlay's Mario Kart setup on a real controller (as its Dolphin does it): R (drift and hop) also
// does a trick, tapping the D-pad a moment after R the way the left stick points (left / right a
// side trick, pulled back the backward one, centred or forward the flip), and a flick of the right
// stick taps the D-pad that way (up on a bike on the ground is a wheelie). Only when ArmPlay starts
// the game (DRIFTDROID_ARMPLAY_TRICKS=1); ArmPlay's touch controls get the R trick too.
namespace {
struct TrickState {
    bool rWasDown = false;
    bool flicked = false;
    long long tapAt = -1;     // ms: when the next tap starts (-1: none waiting)
    long long tapUntil = -1;  // ms: the tap in progress ends
    uint16_t tapButtons = 0;
    long long armUntil = -1;  // ms: R was pressed, a trick is waiting for the kart to leave the ground (-1: none)
    bool tapFromR = false;    // the tap in progress is R's trick (cut when the kart lands)
};
TrickState g_tricks[PAD_CHANMAX];

// Whether this controller's kart is in the air, from the game's own kart state (Kart::KartObjectManager::s_instance PAL 0x809C18F8:
// +0x20 the karts, +0x24 how many; a kart's KartState at +0x20; its flags from +4, bit n of word n/32: 18 touching the ground,
// 0x81 a player on this console). Controller n is the n-th kart played on this console. -1: not known (not racing)
int KartAirborne(uint32_t chan) {
    uint32_t mgr = 0, objs = 0, w = 0;
    if (!Memory::TryRead32(MKW_GADDR(809c18f8), mgr) || mgr == 0 || !Memory::TryRead32(mgr + 0x20, objs) || objs == 0) return -1;
    if (!Memory::TryRead32(mgr + 0x24, w)) return -1;
    const uint32_t count = std::min<uint32_t>(w >> 24, 12);
    uint32_t local = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t obj = 0, state = 0, flags4 = 0, ground = 0;
        if (!Memory::TryRead32(objs + i * 4, obj) || obj == 0 || !Memory::TryRead32(obj + 0x20, state) || state == 0) return -1;
        if (!Memory::TryRead32(state + 0x14, flags4)) return -1;
        if ((flags4 & 0x2) == 0) continue;
        if (local++ != chan) continue;
        if (!Memory::TryRead32(state + 0x4, ground)) return -1;
        return (ground & 0x40000u) != 0 ? 0 : 1;
    }
    return -1;
}

long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The trick R taps, the way the left stick points: left / right a side trick, pulled back the backward one, centred or forward
// the forward one (the direction changes how the kart lands, so each is kept). Up on the ground is a bike's wheelie: the tap is
// short and early (see tapAt), over while the hop is still in the air, so a drift held forward doesn't wheelie
uint16_t StickDirection(int x, int y) {
    if (x * x + y * y < 38 * 38) {
        return PAD_BUTTON_UP;
    }
    if (std::abs(x) >= std::abs(y)) {
        return x > 0 ? PAD_BUTTON_RIGHT : PAD_BUTTON_LEFT;
    }
    return y < 0 ? PAD_BUTTON_DOWN : PAD_BUTTON_UP;
}

void ApplyArmPlayTricks(PADStatus* statuses) {
    static const bool enabled = [] {
        const char* v = std::getenv("DRIFTDROID_ARMPLAY_TRICKS");
        return v != nullptr && v[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    const long long now = NowMs();
    constexpr uint16_t kDpad = PAD_BUTTON_UP | PAD_BUTTON_DOWN | PAD_BUTTON_LEFT | PAD_BUTTON_RIGHT;
    for (uint32_t chan = 0; chan < PAD_CHANMAX; ++chan) {
        PADStatus& pad = statuses[chan];
        TrickState& t = g_tricks[chan];
        // (ArmPlay's own touch controls too: they have no trick button of their own)
        // (armplayTricksOnlyDriving, 2026-12-28) only while the player drives: in the menus R tapped up on the D-pad 2 frames later
        // (the trick's fallback for "not known whether in the air"), so on the character screen R (Retro Rewind's skin button) also
        // moved the cursor up, and the right stick's flick moved it too
        if (pad.err != PAD_ERR_NONE || !g_playerDriving.load(std::memory_order_relaxed)) {
            t = TrickState{};
            continue;
        }
        const bool rDown = (pad.button & PAD_TRIGGER_R) != 0;
        if (rDown && !t.rWasDown) {
            // the trick waits until the kart is really in the air (off a ramp, or the hop): up pressed on the ground is a bike's
            // wheelie, which R pressed again and again on the ground used to do. Not in a race / not known: 2 frames after R as before
            t.tapAt = now + 34;
            t.armUntil = now + 300;
        }
        const int air = (t.armUntil >= now || now < t.tapUntil) ? KartAirborne(chan) : -1;
        if (air == 0 && now < t.tapUntil && t.tapFromR) {
            t.tapUntil = -1;  // (it landed: up let go at once)
        }
        if (t.armUntil >= now && air >= 0) {
            t.tapAt = -1;
            if (air == 1) {
                t.tapButtons = StickDirection(pad.stickX, pad.stickY);
                t.tapUntil = now + 34;
                t.tapFromR = true;
                t.armUntil = -1;
            }
        } else if (t.armUntil >= 0 && t.armUntil < now) {
            t.armUntil = -1;  // (never left the ground: no trick, no wheelie)
        }
        t.rWasDown = rDown;
        const int rx = pad.substickX;
        const int ry = pad.substickY;
        const int farAxis = std::max(std::abs(rx), std::abs(ry));
        if (farAxis > 76 && !t.flicked) {
            t.flicked = true;
            t.tapButtons = std::abs(rx) > std::abs(ry) ? (rx > 0 ? PAD_BUTTON_RIGHT : PAD_BUTTON_LEFT)
                                                       : (ry > 0 ? PAD_BUTTON_UP : PAD_BUTTON_DOWN);
            t.tapUntil = now + 110;
            t.tapFromR = false;
        } else if (farAxis < 38) {
            t.flicked = false;
        }
        if (t.tapAt >= 0 && now >= t.tapAt) {
            t.tapButtons = StickDirection(pad.stickX, pad.stickY);
            t.tapFromR = true;
            t.tapUntil = now + 34;  // (2 frames: over 4 frames after R, before a hop lands; it was 110 ms, and its end on the ground wheelied)
            t.tapAt = -1;
        }
        if (now < t.tapUntil) {
            pad.button = static_cast<u16>((pad.button & ~kDpad) | t.tapButtons);
        }
    }
}
} // namespace
#endif

// This phone's own controllers, read and prepared the ArmPlay way (tilt, triggers as clicks, the R trick). linkKart: in a
// Link race, the kart this phone's player 1 drives (for the trick's in-the-air check).
// ArmPlay (armplayTestAutopilot, 2026-12-26: the PC test version, three copies racing each other on one laptop with nobody playing)
// ARMPLAY_TEST_AUTOPILOT=<number> replaces player 1's controller: in the menus A is tapped every half second (the first choice of
// every menu: a license, Single Player, Grand Prix, a cup, the next race), in a race A is held and the stick weaves (its pattern
// from the number, so each copy drives differently), with an item now and then
extern "C" uint32_t ArmPlayClassRowFrames();  // vs_racers_option.cpp (test)
static void ArmPlayTestAutopilot(PADStatus* statuses)
{
    static const int seed = [] { const char* v = std::getenv("ARMPLAY_TEST_AUTOPILOT"); return v ? std::atoi(v) : -1; }();
    if (seed < 0) return;
    static uint32_t tick = 0;
    ++tick;
    PADStatus& p = statuses[0];
    p = PADStatus{};
    p.err = PAD_ERR_NONE;
    // (a guest's karts never moved in the 2026-12-26 tests: the game's own "driving" check said no there, so in a race run in step
    // the autopilot drives anyway, and says once what that check found)
    const bool drivingNow = g_playerDriving.load(std::memory_order_relaxed);
    if (ArmLink::Synced() && !drivingNow) {
        static bool said = false;
        if (!said) { said = true; ArmLink::Note("autopilot: in a race in step but the driving check says no (driving anyway)"); }
    }
    if (drivingNow || ArmLink::Synced()) {
        p.button = PAD_BUTTON_A;
        // (armplayTestAutopilotRoute, 2026-12-26: the weave alone never finished a lap in 10 minutes, so no race ended and Next Race
        // went untested. Now it steers along the computer racers' route: the next route point, heading from where the kart was 10
        // frames ago; a point counts as passed within 1500 units, and after a respawn (the point is far) the nearest point is taken
        // again. The weave stays as a small wobble so the copies don't drive identically, and if the steering turns out mirrored
        // (|angle| stays big for 5 s) it flips itself and says so in the log.)
        static float route[3 * 256];
        static int routeCount = 0, target = -1, nearest = -1, sign = 1, badFrames = 0;
        static uint32_t routeAt = 0;
        static float hist[16][3];
        static uint32_t histCount = 0;
        float pos[3];
        double steer = 0.0;
        bool steered = false;
        if (ArmLink::OwnKartPos(pos)) {
            if (routeCount == 0 || tick - routeAt > 600u) {
                const int n = ArmLink::CourseRoute(route, 256);
                if (n != routeCount) {
                    std::fprintf(stderr, "[armplay] autopilot: route %d points%s\n", n, n > 0 ? "" : " (not found: weaving)");
                    if (n > 0) std::fprintf(stderr, "[armplay] autopilot: first point %.0f %.0f %.0f, kart at %.0f %.0f %.0f\n", route[0], route[1], route[2], pos[0], pos[1], pos[2]);
                    target = -1;
                    nearest = -1;
                }
                routeCount = n;
                routeAt = tick;
            }
            std::memcpy(hist[histCount % 16], pos, sizeof(pos));
            ++histCount;
            auto dist2 = [&](int i) { const float dx = route[3 * i] - pos[0], dz = route[3 * i + 2] - pos[2]; return dx * dx + dz * dz; };
            if (routeCount > 1) {
                // (2nd round, 2026-12-26: "passed" points skipped 20 ahead in one go.) Now: the route point nearest the kart, looked
                // for only a little behind and ahead of the last one (so a part of the course that passes close by isn't taken for it),
                // the whole route after a respawn; the kart steers at the point 2 after it
                if (nearest < 0 || dist2(nearest) > 6000.0f * 6000.0f) {
                    nearest = 0;
                    for (int i = 1; i < routeCount; ++i) if (dist2(i) < dist2(nearest)) nearest = i;
                } else {
                    int best = nearest;
                    for (int d = -3; d <= 6; ++d) {
                        const int i = ((nearest + d) % routeCount + routeCount) % routeCount;
                        if (dist2(i) < dist2(best)) best = i;
                    }
                    nearest = best;
                }
                target = (nearest + 2) % routeCount;
                if (histCount > 10) {
                    const float* was = hist[(histCount - 11) % 16];
                    const double hx = pos[0] - was[0], hz = pos[2] - was[2];
                    const double dx = route[3 * target] - pos[0], dz = route[3 * target + 2] - pos[2];
                    if (hx * hx + hz * hz > 25.0) {
                        const double angle = std::atan2(hz * dx - hx * dz, hx * dx + hz * dz);
                        steer = -sign * angle * 1.6;
                        if (tick % 300u == 0u) {
                            char line[200];
                            std::snprintf(line, sizeof(line), "autopilot: point %d of %d, %.0f away, angle %.2f, steer %.2f, kart %.0f %.0f %.0f", target,
                                          routeCount, std::sqrt(dist2(target)), angle, steer, pos[0], pos[1], pos[2]);
                            ArmLink::Note("%s", line);
                        }
                        steered = true;
                        badFrames = std::fabs(angle) > 2.0 ? badFrames + 1 : std::max(0, badFrames - 2);
                        if (badFrames > 300) {
                            sign = -sign;
                            badFrames = 0;
                            std::fprintf(stderr, "[armplay] autopilot: steering looked mirrored: flipped\n");
                        }
                    }
                }
            }
        }
        const double t = tick / 60.0 + seed * 1.7;
        const double wobble = 0.15 * std::sin(t * (0.6 + 0.13 * seed));
        if (!(steer > -10.0 && steer < 10.0)) steered = false;          // (a NaN fails both)
        const double x = steered ? steer + wobble : 0.55 * std::sin(t * (0.6 + 0.13 * seed)) + 0.35 * std::sin(t * 2.3 + seed);
        p.stickX = static_cast<s8>(std::clamp(x * 110.0, -110.0, 110.0));
        if ((tick + static_cast<uint32_t>(seed) * 97u) % 400u < 8u) p.button |= PAD_TRIGGER_L;          // (an item)
        if (tick % 600u == 7u) ArmLink::Note("autopilot gives: buttons %04x stick %d (steering %s, me %d)", p.button, p.stickX, steered ? "on the route" : "weaving", ArmLink::Me());
    } else {
        // (test, armplayBigRacesClassRacers: ARMPLAY_TEST_AUTOPILOT_CLASS=1) on the class page's Racers row: 4 s still, down 3 times,
        // right 3 times, up once (2 s apart), then on with A as before
        static const bool classTest = [] { const char* v = std::getenv("ARMPLAY_TEST_AUTOPILOT_CLASS"); return v && v[0] == '1'; }();
        static uint32_t classSeen = 0, classAt = 0;
        const uint32_t frames = ArmPlayClassRowFrames();
        if (classTest && frames != classSeen) {
            if (classAt == 0) { classAt = tick; std::fprintf(stderr, "[armplay] autopilot: class page with the Racers row\n"); }
            classSeen = frames;
            const uint32_t t = tick - classAt;
            if (t < 1500u) {
                const bool press = t >= 240u && (t - 240u) % 120u < 6u;
                const uint32_t step = t >= 240u ? (t - 240u) / 120u : 99u;
                if (press && step < 3u) p.button = PAD_BUTTON_DOWN;
                else if (press && step < 5u) p.button = PAD_BUTTON_RIGHT;
                else if (press && step == 5u) p.button = PAD_BUTTON_LEFT;          // (and one left: both slide directions, 2026-12-30)
                else if (press && step == 6u) p.button = PAD_BUTTON_UP;          // (back to a class button: A on the row does nothing)
                if (press && (t - 240u) % 120u == 0u && step < 7u) std::fprintf(stderr, "[armplay] autopilot: class page %s\n", step < 3u ? "down" : step < 5u ? "right" : step == 5u ? "left" : "up");
                return;
            }
        }
        if (tick % 30u < 4u) p.button = PAD_BUTTON_A;
    }
}

static uint32_t ReadLocalPads(PADStatus* statuses, int linkKart = 0)
{
    uint32_t rumbleMask = PADRead(statuses);
    ArmPlayTestAutopilot(statuses);
#if defined(__ANDROID__)
    // Tilt steering also steers a real controller that is player 1 (a Pro Controller with the phone
    // in a clip): MotionSteering.kt's value otherwise only reaches the touch gamepad. As on Switch,
    // the stick pushed sideways wins.
    {
        float tilt = 0.0f;
        if (AndroidMotionSteer(&tilt) && statuses[0].err == PAD_ERR_NONE && std::abs(statuses[0].stickX) < 40) {
            statuses[0].stickX = static_cast<s8>(std::clamp(tilt * 127.0f, -127.0f, 127.0f));
        }
    }
#endif
#if defined(__ANDROID__)
    // ArmPlay: an analog trigger is a click: any press past a small dead zone is the whole button (the digital L / R and the full
    // analog value), so L2 / R2 do exactly what L1 / R1 do (R2 drifted on the analog value but never reached the R trick below,
    // which reads the digital R)
    for (uint32_t chan = 0; chan < PAD_CHANMAX; ++chan) {
        PADStatus& pad = statuses[chan];
        if (pad.err != PAD_ERR_NONE) continue;
        constexpr uint8_t kTriggerClick = 24;
        if (pad.triggerL > kTriggerClick || (pad.button & PAD_TRIGGER_L) != 0) { pad.button |= PAD_TRIGGER_L; pad.triggerL = 255; }
        if (pad.triggerR > kTriggerClick || (pad.button & PAD_TRIGGER_R) != 0) { pad.button |= PAD_TRIGGER_R; pad.triggerR = 255; }
    }
    {   // ArmPlay (TEMP-LHOLD): player 1's L as the game gets it, on every change, with what made it (the L button, the analog value)
        static bool was = false;
        static uint32_t lines = 0;
        const PADStatus& p0 = statuses[0];
        const bool now = p0.err == PAD_ERR_NONE && (p0.button & PAD_TRIGGER_L) != 0;
        if (now != was && lines < 400) {
            ++lines;
            __android_log_print(ANDROID_LOG_INFO, "WiiCompiled", "L hold: %s (err %d, buttons %04x, analog L %u)", now ? "on" : "off",
                                static_cast<int>(p0.err), static_cast<unsigned>(p0.button), static_cast<unsigned>(p0.triggerL));
        }
        was = now;
    }
    // ArmPlay: L reaches the game the moment it changes (no hold-steadying: it delayed throwing a held item).
    // (Tricks look at the kart's own state: in a Link race this phone's controller drives kart linkKart, so it is
    // checked as that kart's controller.)
    if (linkKart > 0 && linkKart < static_cast<int>(PAD_CHANMAX)) std::swap(statuses[0], statuses[linkKart]);
    ApplyArmPlayTricks(statuses);
    if (linkKart > 0 && linkKart < static_cast<int>(PAD_CHANMAX)) std::swap(statuses[0], statuses[linkKart]);
#endif
    return rumbleMask;
}

// ArmPlay Link race: the frame's own input from this phone (chan 0 = this phone's player)
static void ReadLocalPadsForLink(PADStatus* statuses) { ReadLocalPads(statuses, ArmLink::Me()); }

extern "C" uint32_t PAD__Read_HLE(uint32_t statusPtr)
{
    if (statusPtr == 0) {
        return 0;
    }

    PADStatus statuses[PAD_CHANMAX]{};
    // ArmPlay Link race: during a race run in step on two phones, the frame's inputs from both phones (each phone's own
    // controller was read at the frame's start, armplay_link.cpp); otherwise this phone's controllers as always
    static const bool linkReader = [] { ArmLink::SetLocalReader(ReadLocalPadsForLink); return true; }();
    (void)linkReader;
    // the link's frame (race setup, meeting the other phone, waiting for its inputs): once per pad read, the same count on both phones.
    // (Not a wrapper round one of the game's functions: the build leaves out the game's own code for a function the engine replaces,
    // so a wrapper can't call it; that stopped the game at start-up, 2026-12-16)
    if (ArmLink::Active()) ArmLink::OnInputFrame(CurrentCpuContext());
    const bool linkFrame = ArmLink::FramePads(statuses);
    uint32_t rumbleMask = linkFrame ? 0u : ReadLocalPads(statuses);
    if (!linkFrame) ArmLink::MenuPads(statuses);
    ArmLink::NotePads(statuses);
    const bool driving = PlayerIsDriving();
    g_playerDriving.store(driving, std::memory_order_relaxed);
#if !defined(__SWITCH__) && !defined(__ANDROID__)
    // TEMP-WHEEL: MKW_TEST_PAD_PROBE=1 prints player 1's race buttons whenever they change
    // (the same word kpad.cpp's probe prints in Wii Remote mode).
    if (std::getenv("MKW_TEST_PAD_PROBE") != nullptr) {
        static uint32_t lastButtons = 0xFFFFFFFFu;
        uint32_t manager = 0;
        uint32_t buttons = 0;
        if (Memory::TryRead32(MKW_GADDR(809BD70C), manager) && manager != 0 &&
            Memory::TryRead32(manager + 4 + 0x28 + 0x04, buttons) && buttons != lastButtons) {
            lastButtons = buttons;
            std::fprintf(stderr, "[pad-probe] race buttons %08X pad %04X\n", buttons, statuses[0].button);
        }
    }
#endif
#if defined(__SWITCH__)
    AuroraSwitchSetDriving(driving ? 1 : 0); // tilt steering only while driving
#endif
    if (WiiRemoteInput::Active()) {
        // Wii Wheel mode: player 1's buttons drive the remote, and player 1's pad is reported
        // unplugged so the game hands that player to the remote. Players 2-4 stay normal pads
        // (unplugging all four left local multiplayer with one player, 2026-10-26).
        if (WiiRemoteInput::Classic()) {
            // Classic Controllers: every player with a controller (player 1 always) is a remote with one plugged
            // in, and their pads are reported unplugged so the game hands them to the remotes.
            for (uint32_t chan = 0; chan < PAD_CHANMAX; ++chan) {
                const PADStatus& p = statuses[chan];
                const bool connected = p.err == PAD_ERR_NONE;
                {
                    // TEMP-CLASSIC: which controllers are there, and their buttons, into the game's console log
                    static int lastErr[PAD_CHANMAX] = {99, 99, 99, 99};
                    static uint16_t lastButtons[PAD_CHANMAX] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
                    static int lines = 0;
                    if ((lastErr[chan] != p.err || (connected && lastButtons[chan] != p.button)) && lines < 200) {
                        ++lines;
                        RT_LOGF(RT_TAG_HLE, "classic pad chan %u err %d buttons %04X name %s\n", chan, p.err, p.button,
                                     PADGetName(chan) != nullptr ? PADGetName(chan) : "-");
                    }
                    lastErr[chan] = p.err;
                    lastButtons[chan] = p.button;
                }
#ifdef TARGET_PC
                const uint32_t ext = connected ? p.extButton : 0;
#else
                const uint32_t ext = 0;
#endif
                WiiRemoteInput::PublishClassic(chan, connected, connected ? p.button : 0, p.triggerL, p.triggerR, p.stickX,
                                               p.stickY, p.substickX, p.substickY, ext);
                statuses[chan] = PADStatus{};
                statuses[chan].err = PAD_ERR_NO_CONTROLLER;
            }
            rumbleMask = 0;
            goto write;
        }
        const PADStatus& player = statuses[0];
#if !defined(__SWITCH__) && !defined(__ANDROID__)
        // TEMP-WHEEL: MKW_TEST_RACE_STATE=1 prints when "driving" changes.
        if (std::getenv("MKW_TEST_RACE_STATE") != nullptr) {
            static int last = -1;
            if (static_cast<int>(driving) != last) {
                last = driving;
                uint32_t race = 0, stage = 0xFFFFFFFF;
                if (Memory::TryRead32(kRaceInstancePointer, race) && race != 0) {
                    Memory::TryRead32(race + kRaceStageOffset, stage);
                }
                static const auto t0 = std::chrono::steady_clock::now();
                const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - t0).count();
                std::printf("[TEMP-WHEEL] %lld ms driving=%d race=%08x stage=%u buttons=%04x\n", ms, driving ? 1 : 0,
                            race, stage, player.button);
                std::fflush(stdout);
            }
        }
#endif
        WiiRemoteInput::PublishGameCubeButtons(player.button, player.triggerL, player.triggerR, player.stickX,
                                               player.stickY, driving);
        statuses[0] = PADStatus{};
        statuses[0].err = PAD_ERR_NO_CONTROLLER;
        rumbleMask &= ~PAD_CHAN0_BIT;
    }

write:
    try {
        for (uint32_t i = 0; i < PAD_CHANMAX; ++i) {
            WritePadStatus(statusPtr + static_cast<uint32_t>(i * PadStatusContract::kGuestStatusSize),
                           statuses[i]);
        }
    } catch (const Memory::AccessViolation&) {
        return 0;
    }

    return rumbleMask;
}
PPC_NATIVE_OVERRIDE(801AF44C, PAD__Read_HLE, uint32_t, (uint32_t statusPtr), (statusPtr));

extern "C" uint32_t PAD__Reset_HLE(uint32_t mask)
{
    return PADReset(mask) ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF0DC, PAD__Reset_HLE, uint32_t, (uint32_t mask), (mask));

extern "C" uint32_t PAD__Recalibrate_HLE(uint32_t mask)
{
    return PADRecalibrate(mask) ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF1E4, PAD__Recalibrate_HLE, uint32_t, (uint32_t mask), (mask));

extern "C" void PAD__ControlMotor_HLE(int32_t chan, uint32_t command)
{
    PADControlMotor(chan, command);
}
PPC_NATIVE_OVERRIDE_VOID(801AF908, PAD__ControlMotor_HLE, (int32_t chan, uint32_t command), (chan, command));
