// ArmPlay "Link race": phones run the same Mario Kart Wii race in step (see include/armplay_link.h and the project
// doc claude/armplay-mkwii-link-race.md). 2 to 4 phones in a race (linkMultiPhone, 2026-12-26); the network side (seats, the
// relay, the meeting point, the in-step check) is sized for 12 phones (kMaxPhones), the race for 4 humans (kMaxRacePhones: each
// other phone's player is driven through one of this phone's 4 controller channels; more needs another way to drive them).
//
// Seats: each guest says hello with a token of its own; the host gives it a seat (1..11) in the order guests turn up, kept for the
// session. Each race the host picks who's in (the guests heard from in the last 3 s, same build, at most 3) and sends the mask with
// the race's settings; the players in the race are the seats in the mask in order (no gaps): the host player 1, then the guests.
// The host relays each guest's inputs to the other guests in the race (guests only know the host's address).
//
// Only the race is in step, not the whole game: menus and loading run freely on each phone (the engine runs on the
// phone's own clock, so loading never takes the same number of frames twice). The host's game is played as a 2-player
// VS race; when it sets the race up (RaceConfig::initRace) the race's settings go to the guest, whose game is sent to
// the same race. When both have the race loaded they meet (READY / GO), the guest takes the host's random number
// generators, and from then on every frame waits for both phones' inputs (sent a few frames ahead) before it runs.
//
// Environment (set by ArmPlay; nothing here runs without ARMPLAY_LINK_ROLE):
//   ARMPLAY_LINK_ROLE   host | guest
//   ARMPLAY_LINK_PEER   the host's IPv4 address (guest; the host learns each guest's from its packets)
//   ARMPLAY_LINK_PORT   UDP port (default 47994)
//   ARMPLAY_LINK_DELAY  input delay in frames (default 4; 3 before 2026-12-23)
//   ARMPLAY_LINK_BUILD  the game build's id: both phones must run the same build, or the race can't stay in step
//   ARMPLAY_LINK_PICK   the guest's character and vehicle ids, "c,v" (optional)

#include "armplay_link.h"

#include "guest_abi/guest_region.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "hle_stubs.h"
#include "runtime_config.h"

#include <dolphin/pad.h>

#if defined(_WIN32)
// (armplayLinkWindows, 2026-12-26: the PC test version, three copies racing on one laptop) Winsock in place of the POSIX sockets
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
static inline int ArmLinkCloseSocket(int s) { return ::closesocket(static_cast<SOCKET>(s)); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
static inline int ArmLinkCloseSocket(int s) { return ::close(s); }
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <random>
#include <thread>
#include <vector>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace ArmLink {
namespace {

using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------- the game's own data (PAL identities, mkw-sp symbols)
const uint32_t kRaceManagerPtr = MKW_GADDR(809BD730);     // System::RaceManager::s_instance
const uint32_t kRaceConfigPtr = MKW_GADDR(809BD728);      // System::RaceConfig::s_instance
const uint32_t kInputManagerPtr = MKW_GADDR(809BD70C);    // Input::Manager::s_instance (USA 809B8F4C, read from SectionPad::SetDriftType)
const uint32_t kSectionManagerPtr = MKW_GADDR(809C1E38);  // UI::SectionManager::s_instance
constexpr uint32_t kRaceScenario = 0x20;                  // RaceConfig: race scenario, then the menu scenario
constexpr uint32_t kMenuScenario = 0x20 + 0xBF0;
constexpr uint32_t kScenarioSize = 0xBF0;
constexpr uint32_t kScenarioGhostBuffer = 0xBEC;          // a pointer: each phone keeps its own
constexpr uint32_t kScenarioPlayers = 0x08;               // Player[12], 0xF0 each
constexpr uint32_t kPlayerSize = 0xF0;
constexpr uint32_t kPlayerScreen = 5;                       // a player's screen (-1 / 0xFF: none)
constexpr uint32_t kPlayerLocal = 6;                        // a player's local player index (-1: not on this console)
constexpr uint32_t kPlayerVehicle = 0x08, kPlayerCharacter = 0x0C, kPlayerType = 0x10;
constexpr uint32_t kSectionCurrent = 0x00;                // Section*, whose first word is its id
constexpr uint32_t kSectionNext = 0x0C;
constexpr uint32_t kRegisteredPads = 0x34;                // UI::RegisteredPadManager, 0x5C bytes
constexpr uint32_t kRegisteredPadsSize = 0x5C;
constexpr uint32_t kRaceDynamicRandom = 0x04, kRaceStaticRandom = 0x08;  // Util::Random*, 0x18 bytes each
constexpr uint32_t kRandomSize = 0x18;
constexpr uint32_t kRacePlayers = 0x0C;                   // RaceManager::Player**, 0x54 each
constexpr uint32_t kRacePlayerSize = 0x54;
constexpr uint64_t kTicksPerFrame = 60750000ull / 60ull;  // the Wii's time base runs at 60.75 MHz

// ---------------------------------------------------------------- log (WiiCompiled/armplay_link.txt and logcat)
void Log(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_INFO, "ArmPlayLink", "%s", line);
#endif
    static std::mutex m;
    std::lock_guard<std::mutex> lock(m);
    static int lines = 0;
    if (++lines > 4000) return;
    static const std::string path = (RuntimeConfigFile::ApplicationDataDirectory() / "armplay_link.txt").string();
    if (FILE* f = std::fopen(path.c_str(), lines == 1 ? "w" : "a")) {
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
        std::fprintf(f, "%lld %s\n", ms % 100000000, line);
        std::fclose(f);
    }
}

// TEMP (2026-12-20): guest memory as words into the log, 24 a line (the controller registration on the guest)
void DumpWords(const char* what, uint32_t addr, uint32_t bytes) {
    if (addr == 0 || !Memory::Contains(addr, bytes)) { Log("%s at %08x: not readable", what, addr); return; }
    for (uint32_t off = 0; off < bytes; off += 96) {
        std::string line;
        char w[12];
        for (uint32_t i = off; i < off + 96 && i + 4 <= bytes; i += 4) { std::snprintf(w, sizeof(w), "%08x ", Memory::Read32(addr + i)); line += w; }
        Log("%s %08x+%03x: %s", what, addr, off, line.c_str());
    }
}
[[maybe_unused]] void DumpControllers(const char* when) {
    uint32_t sm = 0;
    if (!Memory::TryRead32(MKW_GADDR(809C1E38), sm) || sm == 0) return;
    Log("controller dump (%s)", when);
    DumpWords("list", sm + 0x34, 0x5C);
    for (uint32_t p = 0; p < 3; ++p) {
        const uint32_t obj = Memory::Read32(sm + 0x34 + 0x10 + p * 0x10);
        char name[16]; std::snprintf(name, sizeof(name), "obj%u", p);
        DumpWords(name, obj, 0xEC);
    }
}
[[maybe_unused]] void DumpCode() {
    static bool done = false;
    if (done) return;
    done = true;
    DumpWords("code TrySetController", MKW_GADDR(80523EBC), 0x3A8);
    DumpWords("code ConvertType", MKW_GADDR(80523A58), 0x454);
    DumpWords("code RCH::SetController", MKW_GADDR(80521554), 0x80);
    DumpWords("code RegisteredPads::Register", MKW_GADDR(80603350), 0x300);
    DumpWords("code PadControl::RegisterPad", MKW_GADDR(8060156C), 0x200);
}

// ---------------------------------------------------------------- packets
constexpr uint32_t kMagic = 0x314B4C41;  // "ALK1"
enum Type : uint8_t { HELLO = 1, INPUT = 2, SCEN = 3, SCEN_ACK = 4, READY = 5, GO = 6, GO_ACK = 7, HASH = 8, BYE = 9, PARTS = 10, INTRO_SKIP = 11,
                     SEAT = 12,
                     DROP = 13,
                     INTRO_READY = 14,          // (linkIntroTogether: a guest's course intro is loaded and held at its first frame)
                     INTRO_GO = 15 };          // (linkIntroTogether: the host: every phone's intro starts now)          // (linkDropOut: the host tells the guests a phone is out of the race from a frame: seat, frame + 1)          // (linkMultiPhone: the host gives a guest its seat: token, seat)
constexpr int kMaxPhones = 12;             // seats 0 (the host) .. 11
constexpr int kMaxRacePhones = 4;          // humans in one race (this phone's 4 controller channels)
constexpr uint8_t kNoSeat = 0xFF;          // a guest not given a seat yet
#pragma pack(push, 1)
struct Header { uint32_t magic; uint8_t type; uint8_t from; uint16_t spare; uint32_t epoch; };
struct Pad12 { uint16_t button; int8_t sx, sy, cx, cy; uint8_t tl, tr, aa, ab; int8_t err; uint8_t spare; };
#pragma pack(pop)
static_assert(sizeof(Pad12) == 12);

Pad12 Pack(const PADStatus& s) {
    return Pad12{s.button, s.stickX, s.stickY, s.substickX, s.substickY, s.triggerL, s.triggerR, s.analogA, s.analogB, s.err, 0};
}
void Unpack(const Pad12& p, PADStatus& s) {
    s = PADStatus{};
    s.button = p.button; s.stickX = p.sx; s.stickY = p.sy; s.substickX = p.cx; s.substickY = p.cy;
    s.triggerL = p.tl; s.triggerR = p.tr; s.analogA = p.aa; s.analogB = p.ab; s.err = p.err;
}
Pad12 Neutral() { Pad12 p{}; p.err = PAD_ERR_NONE; return p; }

constexpr uint32_t kRing = 512;  // frames kept for inputs and hashes

// ---------------------------------------------------------------- state
enum class Phase { Idle, RaceComing, Synced };

std::atomic<double> g_linkWaitMsSecond{0.0};          // (linkFrameBlame: waits for the other phone, taken by vi.cpp's frame file)

struct State {
    bool configured = false;
    bool active = false;
    bool host = false;
    int me = 0;                      // this phone's player in the race (0 the host)
    uint8_t seat = 0;                // this phone's seat (0 the host; a guest's comes from the host: kNoSeat until then)
    int port = 47994;
    // (linkDelay4, 23:45: 3 -> 4, more room for a Wi-Fi hiccup before a phone has to wait; user: "It needs to be at a constant 60")
    uint32_t delay = 4;
    // time sync (linkTimeSync): the newest frame of the other phone's inputs (+1, 0 = none yet), how far ahead each phone thinks it is
    // (in 1/16 frames; its own count includes the network's delay, which the two counts cancel), and the smoothed difference
    uint32_t peerNewest[kMaxPhones]{};
    int peerAdvQ[kMaxPhones]{};
    int myAdvQ = 0;
    int myAdvQSeat[kMaxPhones]{};          // (linkMultiPhone, the host: how far ahead of each guest, sent to that guest in its INPUT)
    double advAvg = 0;
    uint32_t easeCount = 0;
    // (linkFrameWork) this phone's own slow frames: frame to frame time minus the time it waited for the other phone
    Clock::time_point lastFrameAt{};
    double lastWaitMs = 0, workMax = 0;
    uint32_t slowFrames = 0;
    // waiting for the other phone, since the last "frame N" line (RunSyncedFrame)
    Clock::time_point statAt{};
    double waitMs = 0, waitMax = 0;
    uint32_t waitCount = 0, waitLong = 0;
    uint32_t build = 0;
    uint32_t pick = 0xFFFFFFFFu;
    int sock = -1;
    // each phone draws only its own player, full screen (user, 2026-12-23; the 2-player split screen ran the host at 30-42 fps): both
    // phones race in the 1-player section of the race (VS1P 0x20 for VS2P 0x21) with one screen, still two local players, and each
    // phone's one screen follows its own player. ARMPLAY_LINK_SCREENS=split keeps the split screen
    bool ownScreen = false;
    // each phone full screen by DRAWING only: the race stays the 2-player split screen (gx_transform.cpp, ArmPlayLinkViewHalf)
    bool ownView = false;
    sockaddr_in peer{};                     // guest: the host's address
    std::atomic<bool> havePeer{false};
    uint32_t token = 0;                     // guest: its own, sent in HELLO until the host gives it a seat
    std::mutex mutex;  // everything below that the receive thread touches
    // (linkMultiPhone) the host: each seat's address, token and when it was last heard from
    sockaddr_in addr[kMaxPhones]{};
    bool haveAddr[kMaxPhones]{};
    uint32_t seatToken[kMaxPhones]{};
    Clock::time_point heard[kMaxPhones]{};
    // the race's phones (bit per seat), and this phone's player in it (g.me, below): the seats in the mask in order
    uint32_t mask = 0b11;
    int players = 2;

    // shared with the receive thread
    uint32_t epoch = 0;              // the race being set up / run (the host's count)
    uint32_t peerBuild[kMaxPhones]{};
    uint32_t peerPick[kMaxPhones]{};
    bool peerReady[kMaxPhones]{};    // that phone has the race loaded (this epoch)
    bool goReceived = false;         // guest: the host's GO arrived
    bool goAcked[kMaxPhones]{};      // host: that guest has the GO
    bool seatBye[kMaxPhones]{};      // (linkNextRaceMeet) that phone said BYE since the phones met: it left the race, or went on to the next
    // (linkDropOut, 2026-12-26, user: a phone that crashes or closes mustn't affect anyone else; its racer just does nothing) the frame
    // (+1, 0 none) from which a seat's player has no inputs (neutral) in this race: the host decides it (that phone silent 2.5 s, or its
    // BYE) and tells the guests (DROP); everyone else races on in step
    uint32_t dropAt[kMaxPhones]{};
    bool scenAcked[kMaxPhones]{};    // host: that guest has the race's settings
    std::vector<uint8_t> scen;       // guest: the race's settings, put together from the parts
    std::vector<uint8_t> scenParts;  // which parts arrived
    uint32_t scenCount = 0;
    bool scenComplete = false;
    uint8_t goRandom[kRandomSize * 2]{};
    uint64_t goTime = 0;
    Pad12 remote[kMaxPhones][kRing]{};
    uint32_t remoteFrame[kMaxPhones][kRing]{};   // which frame each remote slot holds (+1, 0 = empty), per seat
    uint32_t peerHash[kMaxPhones][kRing]{};
    uint32_t peerHashFrame[kMaxPhones][kRing]{}; // +1

    // the game thread's own
    Phase phase = Phase::Idle;
    uint32_t doneRace = 0;  // the RaceManager this phone already handled (raced, or gave up waiting on): not waited on again
    // (linkNextRaceInStep, 2026-12-26) a next race built while the phones are still in step (the results' "Next Race" restarts the race
    // scene without the RaceManager going): its seeds are made from what all the phones share, and its new Randoms get the same seeds
    uint32_t syncDyn = 0;            // the race's dynamic Random when the phones met (a new one: the race was built again)
    bool restartSeeds = false;       // seeds for a next race were given while in step: reseed once its new race is there
    uint32_t restarts = 0;           // next races built while in step (each one's seeds come from its number, not from the frame:
    uint32_t restartAskFrame = 0;    // the phones may ask on different frames); the frame of the last ask (+1, 0 none)
    uint32_t waitDyn = 0;
    uint32_t otherRandoms[16]{};     // (linkRandomsEveryFrame) the race's other Randoms found at the meeting point
    uint32_t otherRandomCount = 0;            // guest: the finished race's dynamic Random, while it goes on to the host's next race (linkNextRaceMeet)
    uint32_t syncEpoch = 0;          // the race the phones met for (linkNextRaceMeet: a guest whose host has sent another one stops)
    uint32_t frame = 0;              // the synced race's frame
    Pad12 local[kRing]{};
    uint32_t localFrame[kRing]{};    // +1
    PADStatus framePads[PAD_CHANMAX]{};
    uint32_t myHash[kRing]{};
    uint32_t myHashFrame[kRing]{};
    bool desyncSaid = false;
    bool scenApplied = false;        // guest: sent to the race for this epoch
    uint32_t appliedEpoch = 0xFFFFFFFFu;
    // (linkSharedIntro, 23:50, user: the course preview before the race should play on the connecting phone too, and skip on both as
    // soon as anyone presses to skip it) the host sends the race's settings with the intro's section when its menus go to the intro;
    // the guest plays the same intro; a press on the guest goes to the host, which presses A in its own intro; the host's race then
    // brings the guest along as before
    bool introPending = false;          // host: an intro's settings sent, not yet acked
    bool nextIntroToSend = false;       // host: the next race's course intro is on: its settings go to the guests (linkNextRaceIntro)
    bool inHostIntro = false;           // guest: playing the host's intro
    uint32_t introEpoch = 0;            // guest: the epoch that brought it
    uint32_t introReady[kMaxPhones] = {};  // (linkIntroTogether) host: the intro (epoch + 1) each guest is held in, ready
    uint32_t introGo = 0;               // (linkIntroTogether) guest: the intro (epoch + 1) the host started
    Clock::time_point skipUntil{};      // host: press A in the intro until then
    // (linkIntroSeeds, 00:31: the guest's race, started straight from the intro, was built before the host's race settings came, with
    // its own race seeds (+0xB74): the computer racers drove differently from the start. The host now picks the race's seeds when it
    // sends the intro; both phones' races take them)
    bool introSeeds = false;
    uint32_t introSeed1 = 0, introSeed2 = 0;
    bool raceChosen = false;          // (linkMultiPhone) the host: this race's phones chosen (ChooseRacePhones)
    Clock::time_point raceChosenAt{};
    std::vector<uint8_t> hostScen;   // host: this race's settings, kept to resend
    uint64_t baseTime = 0;
    LocalReader reader = nullptr;
    Clock::time_point lastHello{};
};
State g;

// ---------------------------------------------------------------- the race's phones (linkMultiPhone)
// the player a seat races as: the seats in the race's mask in order (the host's seat 0 is player 0); -1 not in the race
int PlayerOfSeat(uint32_t mask, int seat) {
    if (seat < 0 || seat >= kMaxPhones || !(mask & (1u << seat))) return -1;
    int n = 0;
    for (int s = 0; s < seat; ++s) if (mask & (1u << s)) ++n;
    return n;
}
int SeatOfPlayer(uint32_t mask, int player) {
    for (int s = 0, n = 0; s < kMaxPhones; ++s) if (mask & (1u << s)) { if (n == player) return s; ++n; }
    return -1;
}
int CountOf(uint32_t mask) { int n = 0; for (int s = 0; s < kMaxPhones; ++s) if (mask & (1u << s)) ++n; return n; }
// a new race's mask: this phone's player and the count follow it (called with g.mutex held or from the game thread before sends)
void SetMask(uint32_t mask) {
    g.mask = mask | 1u;
    g.players = CountOf(g.mask);
    const int p = PlayerOfSeat(g.mask, g.seat);
    if (p >= 0) g.me = p;
}

// ---------------------------------------------------------------- socket
// to = -1: the guest's host / every guest in the race (the host); -2 every guest with a seat (the host); else that seat (the host)
void SendRaw(const void* data, size_t len, int to = -1, int except = -1) {
    if (g.sock < 0) return;
    if (!g.host) {
        if (!g.havePeer.load()) return;
        sockaddr_in a; { std::lock_guard<std::mutex> lock(g.mutex); a = g.peer; }
        ::sendto(g.sock, static_cast<const char*>(data), static_cast<int>(len), 0, reinterpret_cast<const sockaddr*>(&a), sizeof(a));
        return;
    }
    sockaddr_in list[kMaxPhones]; int n = 0;
    {   std::lock_guard<std::mutex> lock(g.mutex);
        for (int s = 1; s < kMaxPhones; ++s) {
            if (!g.haveAddr[s] || s == except) continue;
            if (to >= 0 ? s != to : to == -1 && !(g.mask & (1u << s))) continue;          // (-2: every guest with a seat)
            list[n++] = g.addr[s];
        }
    }
    for (int i = 0; i < n; ++i) ::sendto(g.sock, static_cast<const char*>(data), static_cast<int>(len), 0, reinterpret_cast<const sockaddr*>(&list[i]), sizeof(list[i]));
}

void Send(Type type, uint32_t epoch, const void* body = nullptr, size_t len = 0, int to = -1) {
    uint8_t buf[1400];
    if (sizeof(Header) + len > sizeof(buf)) return;
    Header h{kMagic, type, g.seat, 0, epoch};
    std::memcpy(buf, &h, sizeof(h));
    if (len) std::memcpy(buf + sizeof(h), body, len);
    SendRaw(buf, sizeof(h) + len, to);
}

// log a line here and on the other phone (its log shows it as THE OTHER PHONE: ...)
void LogShared(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void LogShared(const char* fmt, ...) {
    char text[1100];
    va_list ap; va_start(ap, fmt); std::vsnprintf(text, sizeof(text), fmt, ap); va_end(ap);
    Log("%s", text);
    if (g.sock >= 0) Send(PARTS, g.epoch, text, std::strlen(text));
}

template <typename T> T Get(const uint8_t*& p) { T v; std::memcpy(&v, p, sizeof(T)); p += sizeof(T); return v; }

void Receive(const uint8_t* data, size_t len, const sockaddr_in& from) {
    if (len < sizeof(Header)) return;
    Header h;
    std::memcpy(&h, data, sizeof(h));
    if (h.magic != kMagic) return;
    const uint8_t* p = data + sizeof(h);
    const size_t body = len - sizeof(h);
    // (linkMultiPhone) the host: a guest's HELLO carries its token, and a guest with no seat yet gets one; every other packet comes
    // from a seat (h.from), whose address is kept up to date (it can change, e.g. a new port after a restart)
    int relayTo = -3;          // (the host: a guest's packet passed on to the race's other guests: -1, none: -3)
    {
    std::lock_guard<std::mutex> lock(g.mutex);
    int from_ = h.from;
    if (g.host) {
        if (h.type == HELLO && body >= 12) {
            uint32_t token; std::memcpy(&token, p + 8, 4);
            int seat = -1;
            for (int s = 1; s < kMaxPhones; ++s) if (g.seatToken[s] == token && token != 0) { seat = s; break; }
            if (seat < 0) for (int s = 1; s < kMaxPhones; ++s) if (g.seatToken[s] == 0) { seat = s; g.seatToken[s] = token; Log("a phone joined: seat %d", s + 1); break; }
            if (seat < 0) { Log("a phone said hello, but all %d seats are taken", kMaxPhones - 1); return; }
            g.addr[seat] = from; g.haveAddr[seat] = true; g.havePeer = true;
            from_ = seat;
            uint8_t reply[sizeof(Header) + 5];
            Header r{kMagic, SEAT, 0, 0, g.epoch};
            std::memcpy(reply, &r, sizeof(r)); std::memcpy(reply + sizeof(r), &token, 4); reply[sizeof(r) + 4] = static_cast<uint8_t>(seat);
            ::sendto(g.sock, reinterpret_cast<const char*>(reply), static_cast<int>(sizeof(reply)), 0, reinterpret_cast<const sockaddr*>(&from), sizeof(from));
        } else if (from_ >= 1 && from_ < kMaxPhones && g.seatToken[from_] != 0) {
            g.addr[from_] = from; g.haveAddr[from_] = true;
        } else return;          // (not a guest with a seat)
        g.heard[from_] = Clock::now();
    } else {
        if (from_ == g.seat && g.seat != kNoSeat) return;          // (its own packet, relayed back)
        if (h.type == SEAT) {
            if (body >= 5) { uint32_t token; std::memcpy(&token, p, 4);
                if (token == g.token && p[4] < kMaxPhones && g.seat != p[4]) { g.seat = p[4]; Log("the host gave this phone seat %u", g.seat + 1); } }
            return;
        }
        if (from_ < 0 || from_ >= kMaxPhones) return;
    }
    const int sf = from_;
    switch (h.type) {
    case HELLO:
        if (body >= 8) { g.peerBuild[sf] = Get<uint32_t>(p); g.peerPick[sf] = Get<uint32_t>(p); }
        break;
    case INPUT: {
        if (body < 5 || h.epoch != g.epoch) break;
        const uint32_t first = Get<uint32_t>(p);
        const uint8_t n = Get<uint8_t>(p);
        if (body < 5 + n * sizeof(Pad12)) break;
        for (uint32_t i = 0; i < n; ++i) {
            Pad12 pad;
            std::memcpy(&pad, p, sizeof(pad));
            p += sizeof(pad);
            const uint32_t f = first + i;
            g.remote[sf][f % kRing] = pad;
            g.remoteFrame[sf][f % kRing] = f + 1;
        }
        if (n > 0 && first + n > g.peerNewest[sf]) g.peerNewest[sf] = first + n;
        if (body >= 5 + n * sizeof(Pad12) + 2) { int16_t a; std::memcpy(&a, p, 2); g.peerAdvQ[sf] = a; }
        if (g.host && g.players > 2) relayTo = -1;          // (the race's other guests need it too)
        break;
    }
    case SCEN: {
        if (g.host || body < 6) break;
        const uint16_t index = Get<uint16_t>(p), count = Get<uint16_t>(p), n = Get<uint16_t>(p);
        if (body < 6u + n || count == 0 || count > 64) break;
        if (h.epoch != g.epoch || g.scenCount != count) {
            // a new race from the host
            g.epoch = h.epoch;
            g.scenCount = count;
            g.scen.assign(static_cast<size_t>(count) * 1024, 0);
            g.scenParts.assign(count, 0);
            g.scenComplete = false;
            for (auto& r : g.peerReady) r = false;
            g.goReceived = false;
            for (auto& d : g.dropAt) d = 0;          // (linkDropOut)
            for (auto& b : g.seatBye) b = false;
            for (auto& rf : g.remoteFrame) for (auto& x : rf) x = 0;
            for (auto& hf : g.peerHashFrame) for (auto& x : hf) x = 0;
            for (auto& x : g.peerNewest) x = 0;
            for (auto& x : g.peerAdvQ) x = 0;
            g.myAdvQ = 0; g.advAvg = 0;
        }
        if (index < count && n <= 1024) {
            std::memcpy(g.scen.data() + static_cast<size_t>(index) * 1024, p, n);
            if (index == count - 1) g.scen.resize(static_cast<size_t>(index) * 1024 + n);
            g.scenParts[index] = 1;
            bool all = true;
            for (uint8_t b : g.scenParts) all = all && b;
            g.scenComplete = all;
        }
        break;
    }
    case SCEN_ACK:
        if (g.host && h.epoch == g.epoch) g.scenAcked[sf] = true;
        break;
    case READY:
        if (h.epoch == g.epoch) g.peerReady[sf] = true;
        break;
    case GO:
        if (!g.host && h.epoch == g.epoch && body >= 8 + sizeof(g.goRandom)) {
            g.goTime = Get<uint64_t>(p);
            std::memcpy(g.goRandom, p, sizeof(g.goRandom));
            p += sizeof(g.goRandom);
            if (body >= 8 + sizeof(g.goRandom) + 4) { uint32_t m; std::memcpy(&m, p, 4); SetMask(m); }
            g.goReceived = true;
        }
        break;
    case GO_ACK:
        if (g.host && h.epoch == g.epoch) g.goAcked[sf] = true;
        break;
    case HASH:
        if (body >= 8 && h.epoch == g.epoch) {
            const uint32_t f = Get<uint32_t>(p), hash = Get<uint32_t>(p);
            g.peerHash[sf][f % kRing] = hash;
            g.peerHashFrame[sf][f % kRing] = f + 1;
        }
        break;
    case PARTS:   // (the other phones' diagnosis lines, logged here too: then one phone on the cable shows them all, 2026-12-23)
        if (body > 0 && body < 1200) {
            if (sf == 0) Log("THE OTHER PHONE: %.*s", static_cast<int>(body), reinterpret_cast<const char*>(p));
            else Log("THE OTHER PHONE (seat %d): %.*s", sf + 1, static_cast<int>(body), reinterpret_cast<const char*>(p));
        }
        break;
    case INTRO_READY:          // (linkIntroTogether) a guest's intro is loaded and waits
        if (g.host) g.introReady[sf] = h.epoch + 1;
        break;
    case INTRO_GO:          // (linkIntroTogether) from the host: start the intro
        if (!g.host && sf == 0) g.introGo = h.epoch + 1;
        break;
    case INTRO_SKIP:          // (another phone's intro was skipped or ended: this one's is skipped too, and the host tells the rest)
        g.skipUntil = Clock::now() + std::chrono::milliseconds(200);
        if (g.host) relayTo = -1;
        break;
    case DROP:          // (linkDropOut: from the host: a seat is out from a frame)
        if (!g.host && sf == 0 && body >= 5 && h.epoch == g.epoch && p[0] < kMaxPhones) {
            uint32_t at; std::memcpy(&at, p + 1, 4);
            if (at != 0 && (g.dropAt[p[0]] == 0 || at < g.dropAt[p[0]])) { g.dropAt[p[0]] = at; Log("the host: seat %d is out of the race from frame %u", p[0] + 1, at - 1); }
        }
        break;
    case BYE:
        Log("seat %d left", sf + 1);
        g.seatBye[sf] = true;          // (linkNextRaceMeet: a phone waiting on it stops waiting)
        break;
    default:
        break;
    }
    }
    if (relayTo != -3) SendRaw(data, len, relayTo, h.from);          // (as it came: the other guests see whose it is)
}

void ReceiveLoop() {
    uint8_t buf[2048];
    while (true) {
        sockaddr_in from{};
        socklen_t fl = sizeof(from);
        const long n = static_cast<long>(::recvfrom(g.sock, reinterpret_cast<char*>(buf), static_cast<int>(sizeof(buf)), 0, reinterpret_cast<sockaddr*>(&from), &fl));
        if (n > 0) Receive(buf, static_cast<size_t>(n), from);
        else if (n < 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void Configure() {
    if (g.configured) return;
    g.configured = true;
    const char* role = std::getenv("ARMPLAY_LINK_ROLE");
    if (!role || (std::strcmp(role, "host") != 0 && std::strcmp(role, "guest") != 0)) return;
    g.host = std::strcmp(role, "host") == 0;
    g.me = g.host ? 0 : 1;          // (a guest's player in a race comes with the race: g.mask)
    g.seat = g.host ? 0 : kNoSeat;
    for (auto& pk : g.peerPick) pk = 0xFFFFFFFFu;          // (no pick yet)
    if (!g.host) { std::random_device rd; do g.token = rd() ^ static_cast<uint32_t>(Clock::now().time_since_epoch().count()); while (g.token == 0); }
    // (2026-12-23 12:56: one screen with two local players crashed both phones while the race was built: the second player's driver
    // model is only loaded for a player with a screen. Off unless asked for by name, so link races are the working split screen
    // again whatever the app's setting says; the next try draws one player full screen without changing the race itself)
    g.ownScreen = false;
    g.ownView = false;
    // (15:00, user: "as long as it feels just like a local multiplayer race, but each player has their own full screen": each phone
    // runs a real 1-player race (the 1P section, one screen, the 1P HUD and camera) with the other person as a second human with no
    // screen, driven by their inputs. "own" (the app's Full screen) is that now; the drawing-only way stays as "own-view")
    if (const char* v = std::getenv("ARMPLAY_LINK_SCREENS")) { g.ownScreen = std::strcmp(v, "own") == 0 || std::strcmp(v, "own-test") == 0; g.ownView = std::strcmp(v, "own-view") == 0; }
    if (const char* v = std::getenv("ARMPLAY_LINK_PORT")) g.port = std::atoi(v) > 0 ? std::atoi(v) : g.port;
    if (const char* v = std::getenv("ARMPLAY_LINK_DELAY")) { const int d = std::atoi(v); if (d >= 1 && d <= 12) g.delay = static_cast<uint32_t>(d); }
    if (const char* v = std::getenv("ARMPLAY_LINK_BUILD")) { uint32_t h = 2166136261u; for (const char* c = v; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 16777619u; g.build = h; }
    if (const char* v = std::getenv("ARMPLAY_LINK_PICK")) { int c = -1, vh = -1; if (std::sscanf(v, "%d,%d", &c, &vh) == 2 && c >= 0 && vh >= 0) g.pick = (static_cast<uint32_t>(c) << 16) | static_cast<uint32_t>(vh); }
#if defined(_WIN32)
    { WSADATA wsa; ::WSAStartup(MAKEWORD(2, 2), &wsa); }
    g.sock = static_cast<int>(::socket(AF_INET, SOCK_DGRAM, 0));
#else
    g.sock = ::socket(AF_INET, SOCK_DGRAM, 0);
#endif
    if (g.sock < 0) { Log("no socket"); return; }
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    me.sin_port = htons(static_cast<uint16_t>(g.host ? g.port : 0));
    if (::bind(g.sock, reinterpret_cast<sockaddr*>(&me), sizeof(me)) != 0) { Log("bind failed on port %d", g.port); ArmLinkCloseSocket(g.sock); g.sock = -1; return; }
    if (!g.host) {
        const char* peer = std::getenv("ARMPLAY_LINK_PEER");
        if (!peer || ::inet_pton(AF_INET, peer, &g.peer.sin_addr) != 1) { Log("guest without the host's address"); ArmLinkCloseSocket(g.sock); g.sock = -1; return; }
        g.peer.sin_family = AF_INET;
        g.peer.sin_port = htons(static_cast<uint16_t>(g.port));
        g.havePeer = true;
    }
    g.active = true;
    std::thread(ReceiveLoop).detach();
    Log("link on: %s, port %d, delay %u, build %08x", g.host ? "host" : "guest", g.port, g.delay, g.build);
}

// ---------------------------------------------------------------- the race's state, for the in-step check
uint32_t Fnv(uint32_t h, const uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u; return h; }
// (linkHashNoPointers, 22:57: a one-screen race was OUT OF STEP from the meeting point for all 12 racers, likely a false alarm: each
// phone makes the full driver for a different racer, so the two heaps differ and so do any pointers among a racer's bytes. Words
// that look like MEM1 / MEM2 addresses are left out of the hash)
uint32_t FnvNoPointers(uint32_t h, uint32_t addr, uint32_t n) {
    const uint8_t* p = Memory::GetPointer(addr, n);
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        const uint32_t w = (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) | (uint32_t(p[i + 2]) << 8) | p[i + 3];
        if ((w >= 0x80000000u && w < 0x81800000u) || (w >= 0x90000000u && w < 0x94000000u)) continue;
        h = Fnv(h, p + i, 4);
    }
    return h;
}

// (linkHashKartPos, 2026-12-24, user: "the karts are slightly off from each other after the lap", then "I have completely disappeared
// from the host's phone": the hash only had the two Randoms and each racer's rank/laps bytes, so a drift in where the karts are went
// unseen. Now each racer's kart position is in it too (Kart::Manager list -> KartPlayer [0] -> +8 -> +0x90 -> +4 -> +0x68, three
// floats, as Kart::Link::GetKartPosition, USA 0x805899E8) and is logged by LogKartPositions
bool KartPos(uint32_t i, uint32_t& at) {
    uint32_t mgr = 0, list = 0, kp = 0, a = 0, b = 0, c = 0, d = 0;
    if (!Memory::TryRead32(MKW_GADDR(809C18F8), mgr) || mgr == 0 || !Memory::TryRead32(mgr + 0x20, list) || list == 0) return false;
    if (!Memory::TryRead32(list + i * 4, kp) || kp == 0 || !Memory::TryRead32(kp, a) || a == 0 || !Memory::TryRead32(a + 8, b) || b == 0) return false;
    if (!Memory::TryRead32(b + 0x90, c) || c == 0 || !Memory::TryRead32(c + 4, d) || d == 0 || !Memory::Contains(d + 0x68, 12)) return false;
    at = d + 0x68;
    return true;
}

void LogKartPositions(const char* when) {
    uint32_t cfg = 0;
    uint8_t count = 0;
    if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) count = Memory::Read8(cfg + kRaceScenario + 4);
    if (count > 12) count = 12;
    std::string line;
    char w[64];
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t at = 0;
        if (!KartPos(i, at)) continue;
        float x, y, z; uint32_t v;
        v = Memory::Read32(at); std::memcpy(&x, &v, 4); v = Memory::Read32(at + 4); std::memcpy(&y, &v, 4); v = Memory::Read32(at + 8); std::memcpy(&z, &v, 4);
        std::snprintf(w, sizeof(w), "p%u:%.1f,%.1f,%.1f ", i + 1, x, y, z);
        line += w;
    }
    LogShared("kart positions (%s, frame %u): %s", when, g.frame, line.c_str());
}

uint32_t RaceHash() {
    uint32_t race = 0;
    if (!Memory::TryRead32(kRaceManagerPtr, race) || race == 0) return 0;
    uint32_t h = 2166136261u;
    for (uint32_t off : {kRaceDynamicRandom, kRaceStaticRandom}) {
        uint32_t rnd = 0;
        if (Memory::TryRead32(race + off, rnd) && rnd != 0 && Memory::Contains(rnd, kRandomSize))
            h = Fnv(h, Memory::GetPointer(rnd + 4, kRandomSize - 4), kRandomSize - 4);  // (not its vtable)
    }
    uint32_t cfg = 0, players = 0;
    uint8_t count = 0;
    if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) count = Memory::Read8(cfg + kRaceScenario + 4);
    if (count > 12) count = 12;
    if (Memory::TryRead32(race + kRacePlayers, players) && players != 0) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t pl = 0;
            if (Memory::TryRead32(players + i * 4, pl) && pl != 0 && Memory::Contains(pl, kRacePlayerSize))
                h = FnvNoPointers(h, pl + 0x08, 0x40);  // rank, laps, progress (not the pointers at 0x48)
            uint32_t at = 0;
            if (KartPos(i, at)) h = Fnv(h, Memory::GetPointer(at, 12), 12);
        }
    }
    return h;
}

// Every Util::Random in the game besides the RaceManager's two (each computer racer's driving, items, course objects...) is made at
// load time with a seed from the phone's own clock, so the two phones' races went different ways from the first frame (user,
// 2026-12-22: "my character on one phone is in a completely different spot than the other"; OUT OF STEP at frame 0 every race).
// At the meeting point both phones find every Random (its vtable is the RaceManager's dynamic Random's first word) in MEM1/MEM2,
// in address order, and give the i-th one the same seed on both (from the host's time base): x and seed (u64 at +8 and +0x10).
uint32_t ReseedRandoms(uint64_t base) {
    g.otherRandomCount = 0;
    uint32_t race = 0, dyn = 0, sta = 0, vt = 0;
    if (!Memory::TryRead32(kRaceManagerPtr, race) || race == 0) return 0;
    Memory::TryRead32(race + kRaceDynamicRandom, dyn);
    Memory::TryRead32(race + kRaceStaticRandom, sta);
    if (dyn == 0 || !Memory::TryRead32(dyn, vt) || vt < 0x80000000u || vt >= 0x81800000u) return 0;
    uint32_t n = 0;
    const struct { uint32_t start, size; } areas[] = {{0x80000000u, 24u << 20}, {0x90000000u, 64u << 20}};
    for (const auto& a : areas) {
        if (!Memory::Contains(a.start, a.size)) continue;
        const uint8_t* mem = Memory::GetPointer(a.start, a.size);
        const uint8_t want[4] = {uint8_t(vt >> 24), uint8_t(vt >> 16), uint8_t(vt >> 8), uint8_t(vt)};
        for (uint32_t off = 0; off + kRandomSize <= a.size; off += 4) {
            if (mem[off] != want[0] || mem[off + 1] != want[1] || mem[off + 2] != want[2] || mem[off + 3] != want[3]) continue;
            const uint32_t addr = a.start + off;
            if (addr == dyn || addr == sta) continue;
            if (g.otherRandomCount < 16) g.otherRandoms[g.otherRandomCount++] = addr;          // (linkRandomsEveryFrame: reseeded every frame)
            uint64_t z = base + 0x9E3779B97F4A7C15ull * (n + 1);          // (splitmix64)
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; z ^= z >> 31;
            Memory::Write32(addr + 8, uint32_t(z >> 32)); Memory::Write32(addr + 12, uint32_t(z));
            Memory::Write32(addr + 16, uint32_t(z >> 32)); Memory::Write32(addr + 20, uint32_t(z));
            ++n;
        }
    }
    return n;
}

// the parts of RaceHash, for the log: the two Randoms and each player (compare both phones' logs line by line)
void LogHashParts(const char* when) {
    uint32_t race = 0, cfg = 0, players = 0;
    if (!Memory::TryRead32(kRaceManagerPtr, race) || race == 0) return;
    std::string line;
    char w[16];
    for (uint32_t off : {kRaceDynamicRandom, kRaceStaticRandom}) {
        uint32_t rnd = 0;
        uint32_t h = 2166136261u;
        if (Memory::TryRead32(race + off, rnd) && rnd != 0 && Memory::Contains(rnd, kRandomSize)) h = Fnv(h, Memory::GetPointer(rnd + 4, kRandomSize - 4), kRandomSize - 4);
        std::snprintf(w, sizeof(w), "r%08x ", h); line += w;
    }
    uint8_t count = 0;
    if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) count = Memory::Read8(cfg + kRaceScenario + 4);
    if (count > 12) count = 12;
    if (Memory::TryRead32(race + kRacePlayers, players) && players != 0)
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t pl = 0, h = 2166136261u;
            if (Memory::TryRead32(players + i * 4, pl) && pl != 0 && Memory::Contains(pl, kRacePlayerSize)) h = FnvNoPointers(h, pl + 0x08, 0x40);
            std::snprintf(w, sizeof(w), "p%u:%08x ", i + 1, h); line += w;
        }
    LogShared("hash parts (%s): %s", when, line.c_str());
}

// TEMP (2026-12-23, "Communication with the controller has been interrupted" on the Fold even with both players tied): the controller
// state of players 1-2 on both phones (each shows in both logs), to compare a working phone's with the guest's: the controller list,
// each player's holder (0xEC bytes) and the controller it points at (0x100 bytes)
std::string Hex(uint32_t addr, uint32_t n) {
    std::string out;
    if (!Memory::Contains(addr, n)) return "(not readable)";
    const uint8_t* m = Memory::GetPointer(addr, n);
    char w[4];
    for (uint32_t i = 0; i < n; ++i) { std::snprintf(w, sizeof(w), "%02x", m[i]); out += w; if (i % 4 == 3) out += ' '; }
    return out;
}
// TEMP (linkKartFlagsLog, 23:12, "each bot is getting its own line and label like they are actual players"): the name tags
// (RaceBalloons::Update, USA 0x807E6D04) go to racers whose kart state (Kart::Manager, PAL *0x809C18F8 = USA *0x809BD110, +0x20 list, player [0] -> [4])
// has +8 bit 0x80000000 or +0xC bits 0x8000 / 0x08000000 / 0x20000000. Each racer's state words +4..+0x10, to both logs
void LogKartFlags(const char* when) {
    uint32_t mgr = 0, list = 0, cfg = 0;
    if (!Memory::TryRead32(MKW_GADDR(809C18F8), mgr) || mgr == 0 || !Memory::TryRead32(mgr + 0x20, list) || list == 0) return;
    uint8_t count = 0;
    if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) count = Memory::Read8(cfg + kRaceScenario + 4);
    if (count > 12) count = 12;
    std::string line;
    char w[64];
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t kp = 0, ptrs = 0, st = 0;
        if (!Memory::TryRead32(list + i * 4, kp) || kp == 0 || !Memory::TryRead32(kp, ptrs) || ptrs == 0 || !Memory::TryRead32(ptrs + 4, st) || st == 0 || !Memory::Contains(st, 0x14)) continue;
        std::snprintf(w, sizeof(w), "p%u:%08x/%08x/%08x/%08x ", i + 1, Memory::Read32(st + 4), Memory::Read32(st + 8), Memory::Read32(st + 0xC), Memory::Read32(st + 0x10));
        line += w;
    }
    LogShared("kart flags (%s): %s", when, line.c_str());
}

void DumpInput(const char* when) {
    uint32_t sm = 0;
    if (!Memory::TryRead32(kSectionManagerPtr, sm) || sm == 0) return;
    const uint32_t list = sm + kRegisteredPads;
    LogShared("input (%s) list: %s", when, Hex(list, kRegisteredPadsSize).c_str());
    uint32_t mgr = 0;
    for (uint32_t p = 0; p < 5 && mgr == 0; ++p) {
        const uint32_t h = Memory::Read32(list + 0x10 + p * 0x10);
        if (h >= 0x80000004u + p * 0xEC && h < 0x94000000u) mgr = h - 4 - p * 0xEC;
    }
    if (mgr == 0) return;
    for (uint32_t p = 0; p < 2; ++p) {
        const uint32_t holder = mgr + 4 + p * 0xEC;
        LogShared("input (%s) holder %u at %08x: %s", when, p + 1, holder, Hex(holder, 0xEC).c_str());
        const uint32_t c = Memory::Read32(holder + 4);
        LogShared("input (%s) controller of %u at %08x (offset %x): %s", when, p + 1, c, c - mgr, Hex(c, 0x100).c_str());
    }
}

bool RacePresent() { uint32_t r = 0; return Memory::TryRead32(kRaceManagerPtr, r) && r != 0; }
// the section on screen (0x1E-0x2B: a race); 0 if unknown
uint32_t CurrentSection() {
    uint32_t sm = 0, cur = 0, id = 0;
    if (Memory::TryRead32(kSectionManagerPtr, sm) && sm != 0 && Memory::TryRead32(sm + kSectionCurrent, cur) && cur != 0) Memory::TryRead32(cur, id);
    return id;
}
bool InRaceSectionId(uint32_t s) { return s >= 0x1E && s <= 0x2B; }
bool InRaceSection() { const uint32_t s = CurrentSection(); return s >= 0x1E && s <= 0x2B; }

// ---------------------------------------------------------------- calling the game
struct SavedRegs {
    uint32_t gpr[32], cr, lr, ctr, xer;
    explicit SavedRegs(const CpuContext* c) { std::memcpy(gpr, c->gpr, sizeof(gpr)); cr = c->cr; lr = c->lr; ctr = c->ctr; xer = c->xer; }
    void Restore(CpuContext* c) const { std::memcpy(c->gpr, gpr, sizeof(gpr)); c->cr = cr; c->lr = lr; c->ctr = ctr; c->xer = xer; }
};

// UI::SectionManager::setNextSection(id, anim)
// The guest: each player the host's list gives a Wii controller is tied to that controller on this phone, as the game's own
// Input::Manager::TrySetController does when that player presses A (USA 0x8051fa48, read from the game on the phone 2026-12-20):
// RealControllerHolder::SetController(holder, controller, 0); holder +0x0C = its controller; ControllerParams::Fill(holder + 0xC8,
// controller). Holders: Input::Manager + 4 + player * 0xEC (the list's pointers); Wii controllers: Input::Manager + 0x1720 + chan * 0x920.
// Without it player 2 was on the list but tied to nothing: "Communication with the controller has been interrupted"
void BindGuestControllers(CpuContext* ctx) {
    uint32_t sm = 0;
    if (!ctx || !Memory::TryRead32(kSectionManagerPtr, sm) || sm == 0) return;
    const uint32_t list = sm + kRegisteredPads;
    // Input::Manager from any player's holder (holder = Manager + 4 + player * 0xEC). 2026-12-23: the Fold's own list had NO player 1
    // (id 0, holder 0: nobody had pressed a button on it yet), so nothing was tied and player 1 pointed at nothing: "Communication with
    // the controller has been interrupted" again. A player the host's list has but this phone's lacks now gets this phone's holder.
    uint32_t mgr = 0;
    for (uint32_t p = 0; p < 5 && mgr == 0; ++p) {
        const uint32_t h = Memory::Read32(list + 0x10 + p * 0x10);
        if (h >= 0x80000004u + p * 0xEC && h < 0x94000000u) mgr = h - 4 - p * 0xEC;
    }
    if (mgr == 0) { LogShared("controllers: no holder on this phone's list at all"); return; }
    for (uint32_t p = 0; p < 4; ++p) {
        const uint32_t id = Memory::Read32(list + 0x04 + p * 0x10);
        if (id != 0 && Memory::Read32(list + 0x10 + p * 0x10) == 0) {
            Memory::Write32(list + 0x10 + p * 0x10, mgr + 4 + p * 0xEC);
            LogShared("controllers: player %u (id %03x) had no holder on this phone: given %08x", p + 1, id, mgr + 4 + p * 0xEC);
        }
    }
    for (uint32_t p = 0; p < 4; ++p) {
        const uint32_t id = Memory::Read32(list + 0x04 + p * 0x10);
        const uint32_t holder = Memory::Read32(list + 0x10 + p * 0x10);
        if (id == 0 || holder != mgr + 4 + p * 0xEC) continue;
        const uint32_t chan = ((id >> 8) & 0xF) - 1;
        if ((id & 0xFF) != 0x13 || chan > 3) { LogShared("controllers: player %u has id %08x: left as it is", p + 1, id); continue; }
        const uint32_t controller = mgr + 0x1720 + chan * 0x920;
        const uint32_t had = Memory::Read32(holder + 4);
        if (had == controller) continue;
        const SavedRegs saved(ctx);
        ctx->gpr[3] = holder; ctx->gpr[4] = controller; ctx->gpr[5] = 0;
        MKW_GUEST_FUNC(80521554)(ctx);          // Input::RealControllerHolder::SetController
        saved.Restore(ctx);
        Memory::Write32(holder + 0x0C, Memory::Read32(holder + 4));
        ctx->gpr[3] = holder + 0xC8; ctx->gpr[4] = Memory::Read32(holder + 4);
        MKW_GUEST_FUNC(80522364)(ctx);          // Input::ControllerParams::Fill
        saved.Restore(ctx);
        LogShared("controllers: player %u (id %03x) tied to Wii controller %u (%08x, was %08x, now %08x)", p + 1, id, chan + 1, controller, had, Memory::Read32(holder + 4));
    }
}

// own screen on a scenario: one screen (+5, the screen count) showing this phone's player (the settings' screen players, +0xB64), both
// players still local (+6). (2026-12-23: done only from initRng, the host kept 2 screens: the game's player set-up calls initRng and
// writes the counts right after it; so it is also done on the menu scenario as the race is chosen, before the race is built from it)
bool OwnScreenScenario(uint32_t scenario, const char* when) {
    // (linkHostOnePlayer: a host that chose in the 1-player menus sends 1 screen and 2 local players; the guest's one screen then
    // still has to show its own player, and its player the screen)
    if (g.ownScreen && !g.host && Memory::Read8(scenario + 5) == 1 && Memory::Read8(scenario + kScenarioPlayers + static_cast<uint32_t>(g.me) * kPlayerSize + kPlayerLocal) == static_cast<uint8_t>(g.me)
        && Memory::Read8(scenario + kScenarioPlayers + static_cast<uint32_t>(g.me) * kPlayerSize + kPlayerScreen) != 0) {
        Memory::Write8(scenario + 0xB64, static_cast<uint8_t>(g.me));
        for (uint32_t i = 0; i < 12; ++i) {
            const uint32_t pl = scenario + kScenarioPlayers + i * kPlayerSize;
            const uint8_t local = Memory::Read8(pl + kPlayerLocal);
            if (local < kMaxRacePhones) Memory::Write8(pl + kPlayerScreen, i == static_cast<uint32_t>(g.me) ? 0 : 0xFF);          // (every human: linkMultiPhone)
        }
        LogShared("own screen (%s, from 1-player menus): showing player %u", when, g.me + 1);
        return true;
    }
    const uint8_t sc5 = Memory::Read8(scenario + 5), sc6 = Memory::Read8(scenario + 6);
    const bool multi = g.players >= 3 && sc5 >= 2 && sc5 <= 4 && sc6 >= 2 && sc6 <= 4;          // (linkMultiOwnScreen: 3-4 humans)
    if (!g.ownScreen || (!(sc5 == 2 && sc6 == 2) && !multi)) return false;
    Memory::Write8(scenario + 5, 1);
    Memory::Write8(scenario + 0xB64, static_cast<uint8_t>(g.me));
    if (multi) {
        for (uint32_t k = 1; k < 4; ++k) Memory::Write8(scenario + 0xB64 + k, 0xFF);
        for (uint32_t i = 0; i < 12; ++i) {
            const uint32_t pl = scenario + kScenarioPlayers + i * kPlayerSize;
            if (Memory::Read8(pl + kPlayerScreen) <= 3) Memory::Write8(pl + kPlayerScreen, i == static_cast<uint32_t>(g.me) ? 0 : 0xFF);
        }
    }
    LogShared("own screen (%s): 1 screen, showing player %u", when, g.me + 1);
    return true;
}

// RaceConfig::Scenario::initRng (hle/race_seeds.cpp) asks here first. The game's player set-up (StaticR word 31948.., USA 8052B1xx)
// works out the counts on its own stack (players r1+0xA, screens r1+9, local players r1+8), gives each local player a screen
// (player +0xD) and the screens their players (+0xB64), calls initRng, and writes the counts to the scenario right after it returns
// (2026-12-23: a change made before that was always written back to 2 screens). So here, inside that call, the screen count on its
// stack becomes 1, the one screen shows this phone's player, and the other local player has no screen.
// (linkKartArchiveReload, 22:19: the host showed Daisy floating above a bike for the guest's Yoshi, and a second Yoshi: the kart and
// driver models are loaded per racer slot while the menus run (ArchiveMgr::LoadKartArchive(playerId), USA 8053b900: it keeps a slot's
// archive once loaded), so slot 2 kept the computer's Daisy and bike, and a computer already given Yoshi stayed Yoshi. The slots
// changed are dropped (ArchiveMgr::Unmount(holder)) so the race loads them again from the settings)
const uint32_t kArchiveMgrPtr = MKW_GADDR(809BD738);
void DropKartArchives(CpuContext* ctx, uint32_t mask, const char* why) {
    uint32_t am = 0;
    if (!ctx || !Memory::TryRead32(kArchiveMgrPtr, am) || am == 0) return;
    const SavedRegs saved(ctx);
    uint32_t dropped = 0;
    for (uint32_t p = 0; p < 12; ++p) {
        if (!(mask & (1u << p))) continue;
        for (const uint32_t off : {0x08u, 0x158u}) {
            const uint32_t holder = am + off + p * 0x1C;
            ctx->gpr[3] = holder;
            MKW_GUEST_FUNC(8052A800)(ctx);          // ArchivesHolder::HasArchives
            const bool has = ctx->gpr[3] != 0;
            saved.Restore(ctx);
            if (!has) continue;
            ctx->gpr[3] = am;
            ctx->gpr[4] = holder;
            MKW_GUEST_FUNC(805411E4)(ctx);          // ArchiveMgr::Unmount(holder)
            saved.Restore(ctx);
            dropped |= 1u << p;
        }
    }
    if (dropped) LogShared("kart models dropped to load again (%s): racers %03x", why, dropped);
}

// (linkGuestDrift) a player's controller holder on this phone gets that person's drift choice: SectionPad::SetDriftType (PAL 8061B420,
// USA 805eb3e4: Input::Manager holder (player) +0xC0, and its controller told)
void SetPlayerDrift(CpuContext* ctx, int player, bool automatic, const char* who) {
    if (!ctx || player < 0 || player >= kMaxRacePhones) return;
    const SavedRegs saved(ctx);
    ctx->gpr[3] = 0;
    ctx->gpr[4] = static_cast<uint32_t>(player);
    ctx->gpr[5] = automatic ? 1u : 0u;
    MKW_GUEST_FUNC(8061B420)(ctx);
    saved.Restore(ctx);
    LogShared("player %d's drift (%s): %s", player + 1, who, automatic ? "automatic" : "manual");
}

// (linkMultiPhone) the host picks the race's phones when the course is chosen: the guests heard from in the last 3 s, with the same
// build, at most kMaxRacePhones - 1 of them, in seat order. Kept for that race (g.raceChosen), chosen again once back in the menus
void ChooseRacePhones() {
    uint32_t m = 1;
    std::string who, out;
    {   std::lock_guard<std::mutex> lock(g.mutex);
        const auto now = Clock::now();
        int n = 1;
        for (int s = 1; s < kMaxPhones; ++s) {
            if (g.seatToken[s] == 0 || now - g.heard[s] > std::chrono::seconds(3)) continue;
            char w[48];
            if (g.peerBuild[s] != g.build) { std::snprintf(w, sizeof(w), " seat %d (a different build)", s + 1); out += w; continue; }
            if (n >= kMaxRacePhones) { std::snprintf(w, sizeof(w), " seat %d (the race is full)", s + 1); out += w; continue; }
            m |= 1u << s; ++n;
            std::snprintf(w, sizeof(w), " seat %d", s + 1); who += w;
        }
        SetMask(m);
    }
    g.raceChosen = true;
    g.raceChosenAt = Clock::now();
    LogShared("this race's phones: the host%s (%d players)%s%s", who.c_str(), g.players, out.empty() ? "" : "; left out:", out.c_str());
}

// (linkHostOnePlayer) the host chose in the 1-player menus: players 2.. become the guests' racers, in the given settings and in both
// of RaceConfig's (menu, race): local players (index 1..) with no screen, each guest's own pick, a controller on this phone's list
// (Wii controller 2.., inputs over the link). The counted local players stay 1 (linkOnePlayerOneLocal). (linkGuestBeforeBuild, 21:58:
// done from the set-up alone, the host's race had already built player 2's kart as the computer's Wario, AI-driven, while the 2D HUD
// showed the guest's Yoshi: now also as soon as the course is chosen, before the race is built from the menu settings)
// (linkMultiPhone, 2026-12-26: was player 2 only; now every guest in the race, players 2..4)
void HostGuestsIntoPlayers(CpuContext* ctx, uint32_t cfg, uint32_t scenario, const char* when) {
    const bool was = Memory::Read32(cfg + kMenuScenario + kScenarioPlayers + kPlayerSize + kPlayerType) == 0;
    if (!g.raceChosen) ChooseRacePhones();
    const int players = g.players;
    // (a guest of an earlier race that isn't in this one: its player is a computer racer again, not a human with no controller)
    for (const uint32_t sc : {scenario, cfg + kRaceScenario, cfg + kMenuScenario})
        for (int pl = std::max(players, 1); pl < kMaxRacePhones; ++pl) {
            const uint32_t at = sc + kScenarioPlayers + kPlayerSize * static_cast<uint32_t>(pl);
            if (Memory::Read32(at + kPlayerType) != 0) continue;
            Memory::Write32(at + kPlayerType, 1);
            Memory::Write8(at + kPlayerLocal, 0xFF);
            Memory::Write8(at + kPlayerScreen, 0xFF);
            if (sc == scenario) LogShared("player %d: a computer racer again (its phone isn't in this race)", pl + 1);
        }
    {   uint32_t smList = 0;          // (an earlier race's guest, not in this one: off this phone's controller list again)
        if (Memory::TryRead32(kSectionManagerPtr, smList) && smList != 0)
            for (int pl = std::max(players, 1); pl < kMaxRacePhones; ++pl) {
                const uint32_t e = smList + kRegisteredPads + 0x04 + 0x10 * static_cast<uint32_t>(pl);
                if (Memory::Read32(e) == ((static_cast<uint32_t>(pl + 1) << 8) | 0x13)) for (uint32_t w = 0; w < 0x10; w += 4) Memory::Write32(e + w, 0);
            }
    }
    if (players < 2) return;          // (no guest in this race: the host plays a 1-player race)
    uint32_t pick[kMaxRacePhones];
    {   std::lock_guard<std::mutex> lock(g.mutex);
        for (int pl = 1; pl < players; ++pl) { const int seat = SeatOfPlayer(g.mask, pl); pick[pl] = seat > 0 ? g.peerPick[seat] : 0xFFFFFFFFu; } }
    // (linkNoTwins: a computer racer given a guest's character before the guest was put in gets that player's old one instead)
    uint32_t changed = 0;
    for (int pl = 1; pl < players; ++pl) changed |= 1u << pl;
    if (!was) {
        const uint32_t base = scenario + kScenarioPlayers;
        for (int pl = 1; pl < players; ++pl) {
            if (pick[pl] == 0xFFFFFFFFu) continue;
            const uint32_t oldC = Memory::Read32(base + pl * kPlayerSize + kPlayerCharacter), oldV = Memory::Read32(base + pl * kPlayerSize + kPlayerVehicle);
            for (uint32_t i = static_cast<uint32_t>(players); i < 12; ++i) {
                if (Memory::Read32(base + i * kPlayerSize + kPlayerCharacter) != (pick[pl] >> 16)) continue;
                for (const uint32_t sc : {scenario, cfg + kRaceScenario, cfg + kMenuScenario}) {
                    Memory::Write32(sc + kScenarioPlayers + i * kPlayerSize + kPlayerCharacter, oldC);
                    Memory::Write32(sc + kScenarioPlayers + i * kPlayerSize + kPlayerVehicle, oldV);
                }
                changed |= 1u << i;
                LogShared("racer %u had player %d's character: given %u, vehicle %u instead", i + 1, pl + 1, oldC, oldV);
            }
        }
    }
    for (const uint32_t sc : {scenario, cfg + kRaceScenario, cfg + kMenuScenario}) {
        for (int pl = 1; pl < players; ++pl) {
            const uint32_t at = sc + kScenarioPlayers + kPlayerSize * static_cast<uint32_t>(pl);
            Memory::Write32(at + kPlayerType, 0);
            Memory::Write8(at + kPlayerLocal, static_cast<uint8_t>(pl));
            Memory::Write8(at + kPlayerScreen, 0xFF);
            if (pick[pl] != 0xFFFFFFFFu) { Memory::Write32(at + kPlayerCharacter, pick[pl] >> 16); Memory::Write32(at + kPlayerVehicle, pick[pl] & 0x7FFF); }
        }
        Memory::Write8(sc + 0xB64, 0);
        for (uint32_t k = 1; k < 4; ++k) Memory::Write8(sc + 0xB64 + k, 0xFF);
    }
    uint32_t sm = 0;
    if (Memory::TryRead32(kSectionManagerPtr, sm) && sm != 0) {
        const uint32_t list = sm + kRegisteredPads;
        for (int pl = 1; pl < players; ++pl) {
            const uint32_t e = list + 0x04 + 0x10 * static_cast<uint32_t>(pl);
            if (Memory::Read32(e) != 0) continue;          // (player n on this phone's controller list: like player 1's entry, Wii controller n)
            for (uint32_t w = 0; w < 0x10; w += 4) Memory::Write32(e + w, Memory::Read32(list + 0x04 + w));
            Memory::Write32(e, (static_cast<uint32_t>(pl + 1) << 8) | 0x13);
            Memory::Write32(e + 0x0C, 0);          // (its holder: BindGuestControllers gives it this phone's)
        }
    }
    BindGuestControllers(ctx);
    for (int pl = 1; pl < players; ++pl)
        if (pick[pl] != 0xFFFFFFFFu && (!was || std::strcmp(when, "set-up") == 0)) SetPlayerDrift(ctx, pl, (pick[pl] & 0x8000u) != 0, "the host, the guest's choice");
    if (!was) DropKartArchives(ctx, changed, "the host, the guests' racers");
    if (!was || std::strcmp(when, "set-up") == 0)
        LogShared("1-player menus (%s): players 2-%d are the guests, 1 local player counted, 1 screen", when, players);
}

uint32_t OnePlayerSection(uint32_t s);          // (below)
void OwnScreenSetupImpl(CpuContext* ctx, uint32_t scenario) {
    if (!ctx || !Active() || !g.ownScreen) return;
    uint32_t cfg = 0;
    if (!Memory::TryRead32(kRaceConfigPtr, cfg) || cfg == 0 || (scenario != cfg + kRaceScenario && scenario != cfg + kMenuScenario)) return;
    const uint32_t sp = ctx->gpr[1];
    if (!Memory::Contains(sp, 0x10)) return;
    // (linkHostOnePlayer, 2026-12-25, user: the host's character and kart menus should look like a 1-player game) the host chose in
    // the game's 1-player menus (Single player VS / Grand Prix): one local player, one screen. Here, inside the game's player set-up,
    // player 2 becomes the guest's human racer: a local player (index 1) with no screen, the guest's own pick of character and
    // vehicle, a controller on this phone's list (Wii controller 2, whose inputs come over the link); the local player count on the
    // set-up's stack becomes 2 (the game writes it to the settings right after initRng)
    const int32_t gameMode = static_cast<int32_t>(Memory::Read32(scenario + 0xB50));
    // (linkHostOnePlayerRaceOnly, 2026-12-25: the game also runs this set-up as it boots, on its menu settings: done then, the menus
    // took the game for a 2-player one: "press A on controller 2", two players on the character screen. Only when the next section
    // is a race, i.e. the host has chosen the course)
    uint32_t smNow = 0;
    const bool raceNext = (Memory::TryRead32(kSectionManagerPtr, smNow) && smNow != 0 && InRaceSectionId(OnePlayerSection(Memory::Read32(smNow + kSectionNext)))) || InRaceSection();
    {   // (linkSetupLog, 21:56: the host showed the computer's Wario for the guest, who had picked Yoshi, and it didn't move with the
        // Fold: every call of this set-up, which settings, its counts, and player 2 as it stands)
        const uint32_t p2 = scenario + kScenarioPlayers + kPlayerSize;
        LogShared("set-up (%s settings): screens %u, local %u, race next %d, player 2 type %u character %u vehicle %u local %d screen %d",
                  scenario == cfg + kRaceScenario ? "race" : "menu", Memory::Read8(sp + 9), Memory::Read8(sp + 8), raceNext ? 1 : 0,
                  Memory::Read32(p2 + kPlayerType), Memory::Read32(p2 + kPlayerCharacter), Memory::Read32(p2 + kPlayerVehicle),
                  static_cast<int8_t>(Memory::Read8(p2 + kPlayerLocal)), static_cast<int8_t>(Memory::Read8(p2 + kPlayerScreen)));
    }
    if (g.host && raceNext && Memory::Read8(sp + 9) == 1 && Memory::Read8(sp + 8) == 1 && gameMode >= 0 && gameMode <= 1) {
        HostGuestsIntoPlayers(ctx, cfg, scenario, "set-up");
        return;
    }
    // (the guest, a race from a 1-player-menus host: 1 screen, 1 counted local player, its own racer local player 1 with no screen yet)
    if (!g.host && Memory::Read8(sp + 9) == 1 && Memory::Read8(scenario + kScenarioPlayers + static_cast<uint32_t>(g.me) * kPlayerSize + kPlayerLocal) == static_cast<uint8_t>(g.me)
        && Memory::Read8(scenario + kScenarioPlayers + static_cast<uint32_t>(g.me) * kPlayerSize + kPlayerScreen) != 0) {
        Memory::Write8(scenario + 0xB64, static_cast<uint8_t>(g.me));
        for (uint32_t k = 1; k < 4; ++k) Memory::Write8(scenario + 0xB64 + k, 0xFF);
        for (uint32_t i = 0; i < 12; ++i) {
            const uint32_t pl = scenario + kScenarioPlayers + i * kPlayerSize;
            const uint8_t local = Memory::Read8(pl + kPlayerLocal);
            if (local < kMaxRacePhones) Memory::Write8(pl + kPlayerScreen, i == static_cast<uint32_t>(g.me) ? 0 : 0xFF);          // (every human: linkMultiPhone)
        }
        LogShared("own screen (set-up, from 1-player menus): showing player %u", g.me + 1);
        return;
    }
    // (linkMultiOwnScreen, 2026-12-26, user: "it's doing 4 players split screen instead of each of us getting an individual screen":
    // with two or three guests the race's set-up counted 3-4 local players and gave each a screen (screens 4, local 3), which only the
    // 2-player counts below were turned back from. Now any 2-4 humans of a linked race: one screen, this phone's player, as 2 players)
    const uint8_t screensNow = Memory::Read8(sp + 9), localNow = Memory::Read8(sp + 8);
    const bool multi = g.players >= 3 && screensNow >= 2 && screensNow <= 4 && localNow >= 2 && localNow <= 4;
    if (!(screensNow == 2 && localNow == 2) && !multi) return;
    if (multi) LogShared("own screen (set-up): %u screens and %u local players made 1 and 1 (%d players)", screensNow, localNow, g.players);
    Memory::Write8(sp + 9, 1);
    // (linkOwnScreenOneLocal, 22:57: with 2 local players the race HUD (Pages::RaceHUD, its race balloons, reading the race settings'
    // local player count +0x26 inline in many places) was still the 2-player one over the full screen (two "12th", two countdowns)
    // and crashed after ~10 s in RaceBalloons::Update asking for screen 1. So the count of local players is 1 too: the other human
    // keeps its local index (1) and type, its inputs still come over the link)
    Memory::Write8(sp + 8, 1);
        // (15:12: with screen 1 the race was built, then the name tags over the karts (CtrlRaceNameBalloon::UpdatePosition) asked for
    // screen 1's projection and crashed (a screen that doesn't exist). The driver models no longer need a screen (race_driver.cpp),
    // so the other human has no screen now (0xFF), like a computer racer)
    // (linkOwnScreenKeepModels, before: const uint8_t other = g.me == 0 ? 1 : 0; this phone's player screen 0, the other screen 1)
    Memory::Write8(scenario + 0xB64, static_cast<uint8_t>(g.me));
    for (uint32_t k = 1; k < 4; ++k) Memory::Write8(scenario + 0xB64 + k, 0xFF);
    // (linkOwnScreenPlayerBytes, 22:48: these wrote player +0xD / +0xE, the wrong bytes: a player's screen is its +5 and its local
    // index +6 (the scenario's +0xD / +0xE are player 0's). So the other human kept screen 1 (the user saw 2-player HUD pieces for a
    // moment) and on the guest the host's racer kept screen 0 and local 0)
    for (uint32_t i = 0; i < 12; ++i) {
        const uint32_t pl = scenario + kScenarioPlayers + i * kPlayerSize;
        const uint8_t d = Memory::Read8(pl + kPlayerScreen);
        if (d <= 3) Memory::Write8(pl + kPlayerScreen, i == g.me ? 0 : 0xFF);          // (screens 0-3: linkMultiOwnScreen)
    }
    // (21:42: the guest still crashed in DriverLimbs while its race was built: the full driver resources go to the console's FIRST
    // local player (local index +0xE == 0), which on the guest is the host's racer. So on the guest the two local indices swap: its
    // own racer (player 2) is local player 0 here, the host's local player 1; FramePads swaps the two inputs to match)
    // (linkOwnScreenSameLocals, 2026-12-24: the two phones drifted apart in a long race. The swap made the two phones' races differ
    // in more than the screen: undone, both phones have the host's racer as local player 0 and the guest's as local player 1, as in
    // the split-screen race that stayed in step; the screen (player +5, +0xB64) alone differs. The HUD follows +0xB64 (Racedata::
    // GetPlayerIdOfLocalPlayer = settings +0xB64[n]), not the local index)
    if (false && g.me == 1) {
        for (uint32_t i = 0; i < 12; ++i) {
            const uint32_t pl = scenario + kScenarioPlayers + i * kPlayerSize;
            const uint8_t e = Memory::Read8(pl + kPlayerLocal);
            if (e == 0 || e == 1) Memory::Write8(pl + kPlayerLocal, e ^ 1u);
        }
    }
    LogShared("own screen (set-up, %s settings, lr %08x): 1 screen, showing player %u", scenario == cfg + kRaceScenario ? "race" : "menu", ctx->lr, g.me + 1);
}

// the 1-screen section of a split-screen race section (VS 2-4P -> VS1P, team VS -> TeamVS1P, battle -> Battle1P; mkw-sp SectionId)
uint32_t OnePlayerSection(uint32_t s) {
    if (s >= 0x21 && s <= 0x23) return 0x20;
    if (s >= 0x25 && s <= 0x27) return 0x24;
    if (s >= 0x29 && s <= 0x2B) return 0x28;
    return s;
}

Clock::time_point gHostSectionAt{};          // (linkGuestNoOwnStart: when the host last sent this phone to a race)
void SetNextSection(CpuContext* ctx, uint32_t section, bool dropModels = true) {
    if (!ctx || section < 0x19 || section > 0x2B) { Log("not a race section (%08x): the guest stays where it is", section); return; }          // (19-1D: the course intros, linkSharedIntro)  // (ffffffff crashed the guest, 2026-12-17)
    uint32_t sm = 0;
    if (!Memory::TryRead32(kSectionManagerPtr, sm) || sm == 0) return;
    const SavedRegs saved(ctx);
    ctx->gpr[3] = sm;
    ctx->gpr[4] = section;
    ctx->gpr[5] = 0;
    MKW_GUEST_FUNC(80635A3C)(ctx);
    saved.Restore(ctx);
    // ... and start going there: setNextSection only names the next section, the change itself is UI::SectionManager::startChangeSection
    // (SectionMgr::RequestSceneChange, PAL 80635AC8: delay frames, fade colour). Without it the guest stayed on its own screen while the
    // host waited 20 s (2026-12-18: "the other phone never got to the race")
    ctx->gpr[3] = sm;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = 0x000000FFu;
    MKW_GUEST_FUNC(80635AC8)(ctx);
    saved.Restore(ctx);
    gHostSectionAt = Clock::now();
    const uint32_t nowSec = CurrentSection();
    if (dropModels && g.ownScreen && !(nowSec >= 0x19 && nowSec <= 0x1D)) {          // (from the host's intro its models are the host's already, and in use; from the last race's results too: linkNextRaceMeet)
        DropKartArchives(ctx, 0xFFF, "the guest, the host's racers");
        uint32_t im = 0;          // (linkGuestDrift: this phone's own choice was made as player 1; in the race it is player 2)
        if (Memory::TryRead32(kInputManagerPtr, im) && im != 0) SetPlayerDrift(ctx, g.me, Memory::Read16(im + 4 + 0xC0) != 0, "the guest, its own choice");
    }
    LogShared("going to section %02x", section);
}

// ---------------------------------------------------------------- waiting for the other phone
// Pumps until ready() or the time is up. The game thread stops meanwhile (as a console does waiting for a friend).
template <typename F>
bool WaitFor(F ready, int timeoutMs, void (*every)(), int everyMs) {
    const auto start = Clock::now();
    auto last = start - std::chrono::milliseconds(everyMs);
    while (true) {
        { std::lock_guard<std::mutex> lock(g.mutex); if (ready()) return true; }
        const auto now = Clock::now();
        if (every && now - last >= std::chrono::milliseconds(everyMs)) { every(); last = now; }
        if (now - start > std::chrono::milliseconds(timeoutMs)) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
}

// (linkMultiPhone) every guest in the race (g.mask) has ... (call with g.mutex held)
template <typename F> bool AllGuests(F has) { for (int s = 1; s < kMaxPhones; ++s) if ((g.mask & (1u << s)) && g.dropAt[s] == 0 && !has(s)) return false; return true; }          // (a dropped phone isn't waited for: linkDropOut)
// the race's blob ends with its phones (4 bytes, the mask) after the two scenarios
constexpr size_t kBlobBase = 4 + kRegisteredPadsSize + kScenarioSize * 2;

// (linkDropOut) the host: every dropped seat and its frame, to the guests still in the race
void SendDrops() {
    if (!g.host) return;
    uint32_t at[kMaxPhones];
    { std::lock_guard<std::mutex> lock(g.mutex); std::memcpy(at, g.dropAt, sizeof(at)); }
    for (int x = 1; x < kMaxPhones; ++x) {
        if (at[x] == 0) continue;
        uint8_t body[5]; body[0] = static_cast<uint8_t>(x); std::memcpy(body + 1, &at[x], 4);
        Send(DROP, g.epoch, body, sizeof(body));
    }
}

void SendHello() {
    uint32_t body[3] = {g.build, g.pick, g.token};          // (linkMultiPhone: the guest's token, for its seat)
    Send(HELLO, g.epoch, body, sizeof(body), g.host ? -2 : -1);
}

void SendInputs() {
    // the newest few of this phone's inputs (each is sent several times: a lost packet costs nothing)
    const uint32_t newest = g.frame + g.delay;
    const uint32_t first = newest >= 7 ? newest - 7 : 0;
    uint8_t body[5 + 8 * sizeof(Pad12) + 2];
    uint8_t n = 0;
    for (uint32_t f = first; f <= newest; ++f) {
        if (g.localFrame[f % kRing] != f + 1) continue;
        std::memcpy(body + 5 + n * sizeof(Pad12), &g.local[f % kRing], sizeof(Pad12));
        if (n == 0) std::memcpy(body, &f, 4);
        ++n;
    }
    if (n == 0) return;
    body[4] = n;
    if (!g.host || g.players <= 2) {
        const int16_t adv = static_cast<int16_t>(g.myAdvQ);
        std::memcpy(body + 5 + n * sizeof(Pad12), &adv, 2);
        Send(INPUT, g.epoch, body, 5 + n * sizeof(Pad12) + 2);
        return;
    }
    // (linkMultiPhone) the host: each guest gets how far ahead of IT the host is (its time sync lines up with the host)
    for (int x = 1; x < kMaxPhones; ++x) {
        if (!(g.mask & (1u << x))) continue;
        int16_t adv; { std::lock_guard<std::mutex> lock(g.mutex); adv = static_cast<int16_t>(g.myAdvQSeat[x]); }
        std::memcpy(body + 5 + n * sizeof(Pad12), &adv, 2);
        Send(INPUT, g.epoch, body, 5 + n * sizeof(Pad12) + 2, x);
    }
}

void SendScenario() {
    const size_t total = g.hostScen.size();
    const uint16_t count = static_cast<uint16_t>((total + 1023) / 1024);
    for (uint16_t i = 0; i < count; ++i) {
        const uint16_t n = static_cast<uint16_t>(std::min<size_t>(1024, total - static_cast<size_t>(i) * 1024));
        uint8_t body[6 + 1024];
        std::memcpy(body, &i, 2);
        std::memcpy(body + 2, &count, 2);
        std::memcpy(body + 4, &n, 2);
        std::memcpy(body + 6, g.hostScen.data() + static_cast<size_t>(i) * 1024, n);
        Send(SCEN, g.epoch, body, 6u + n);
    }
}

// (linkSharedIntro) the host's menus go to a course intro: the race's settings so far (menu settings, controllers) go to the guest with
// the intro's section, as a race's do (AfterInitRace), without starting a race here
void SendIntro(uint32_t raceConfig, uint32_t section) {
    uint32_t sm = 0;
    if (!Memory::TryRead32(kSectionManagerPtr, sm) || sm == 0) return;
    if (!g.raceChosen) ChooseRacePhones();
    std::vector<uint8_t> blob(kBlobBase + 4);
    std::memcpy(blob.data() + kBlobBase, &g.mask, 4);          // (linkMultiPhone: the race's phones)
    std::memcpy(blob.data(), &section, 4);
    std::memcpy(blob.data() + 4, Memory::GetPointer(sm + kRegisteredPads, kRegisteredPadsSize), kRegisteredPadsSize);
    std::memcpy(blob.data() + 4 + kRegisteredPadsSize, Memory::GetPointer(raceConfig + kMenuScenario, kScenarioSize), kScenarioSize);
    std::memcpy(blob.data() + 4 + kRegisteredPadsSize + kScenarioSize, Memory::GetPointer(raceConfig + kMenuScenario, kScenarioSize), kScenarioSize);
    {   // (linkIntroSeeds) the race's seeds, chosen now
        std::random_device rd;
        g.introSeed1 = rd() ^ static_cast<uint32_t>(Clock::now().time_since_epoch().count());
        g.introSeed2 = (rd() & 0xFFFF) | 0x01000000u;
        g.introSeeds = true;
        uint8_t* at = blob.data() + 4 + kRegisteredPadsSize + kScenarioSize + 0xB74;
        const uint32_t s1 = g.introSeed1, s2 = g.introSeed2;
        at[0] = s1 >> 24; at[1] = s1 >> 16; at[2] = s1 >> 8; at[3] = s1; at[4] = s2 >> 24; at[5] = s2 >> 16; at[6] = s2 >> 8; at[7] = s2;
    }
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        ++g.epoch;
        for (auto& a : g.scenAcked) a = false;
    }
    g.hostScen = std::move(blob);
    g.introPending = true;
    Log("race %u: the course intro (section %02x) goes to the other phone", g.epoch, section);
    SendScenario();
}

void EndRace(const char* why) {
    Log("race over (%s) at frame %u", why, g.frame);
    g.phase = Phase::Idle;
}

// ---------------------------------------------------------------- the race meeting point
void StartSyncedRace() {
    // both phones have the race loaded: meet, take the host's random numbers, start counting frames
    uint32_t race = 0;
    Memory::TryRead32(kRaceManagerPtr, race);
    g.doneRace = race;  // (whatever happens next, this race isn't waited on again: the game used to sit black, waiting again every minute)
    g.raceChosen = false;          // (linkMultiPhone: the next race picks its phones again)
    {   // never heard from the other phones at all: don't stop the game waiting for them (2026-12-17: the host sat on a black screen)
        bool seen; { std::lock_guard<std::mutex> lock(g.mutex); seen = g.players >= 2 && (g.host ? AllGuests([](int x) { return g.peerBuild[x] != 0; }) : g.peerBuild[0] != 0); }
        if (!seen) { Log("race %u: no other phone has answered: playing alone", g.epoch); g.phase = Phase::Idle; return; }
    }
    Log("race %u loaded, waiting for the other phone", g.epoch);
    {   // (linkNameDump, 2026-12-25, user: on the guest the host's name tag is a blank line; the host sees the guest's name) both humans'
        // player entries in the race settings, to find where their names (Mii data) differ between the two phones
        uint32_t cfg = 0;
        if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0)
            for (uint32_t i = 0; i < static_cast<uint32_t>(g.players); ++i) { char what[32]; std::snprintf(what, sizeof(what), "name dump player %u", i + 1); DumpWords(what, cfg + kRaceScenario + kScenarioPlayers + i * kPlayerSize, kPlayerSize); }
    }
    // (linkMultiPhone: the host waits for every guest in the race; a guest for the host)
    const bool met = WaitFor([] { return g.host ? AllGuests([](int x) { return g.peerReady[x]; }) : g.peerReady[0]; }, 20000,
                             [] { Send(READY, g.epoch);
                                  if (g.host) { bool acked; { std::lock_guard<std::mutex> lock(g.mutex); acked = AllGuests([](int x) { return g.scenAcked[x]; }); }
                                                if (!acked) SendScenario(); } }, 100);          // (linkNextRaceMeet: the settings again until every guest has them)
    if (!met) {
        std::string missing;
        bool anyone = false;
        {   std::lock_guard<std::mutex> lock(g.mutex);
            for (int x = 1; x < kMaxPhones; ++x) if ((g.mask & (1u << x)) && !g.peerReady[x]) { char w[16]; std::snprintf(w, sizeof(w), " %d", x + 1); missing += w; }
            // (linkDropOut) the host: the phones that did come race on; the missing ones' racers do nothing (out from frame 0)
            if (g.host) for (int x = 1; x < kMaxPhones; ++x) if (g.mask & (1u << x)) { if (g.peerReady[x]) anyone = true; else g.dropAt[x] = 1; }
        }
        if (!g.host || !anyone) {
            Log("%s never got to the race: playing alone", g.host ? ("seat(s)" + missing).c_str() : "the host");
            g.phase = Phase::Idle; return;
        }
        LogShared("seat(s)%s never got to the race: the others race on, their racers do nothing", missing.c_str());
    }
    if (g.host) {
        uint8_t body[8 + kRandomSize * 2]{};
        // (the host's own clock, the race's time base on both phones)
        g.baseTime = (static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count()) * 60750000ull) / 1000000ull;
        std::memcpy(body, &g.baseTime, 8);
        for (int i = 0; i < 2; ++i) {
            uint32_t rnd = 0;
            if (Memory::TryRead32(race + (i ? kRaceStaticRandom : kRaceDynamicRandom), rnd) && rnd != 0 && Memory::Contains(rnd, kRandomSize))
                std::memcpy(body + 8 + i * kRandomSize, Memory::GetPointer(rnd, kRandomSize), kRandomSize);
        }
        // send GO until the guest says it has it (or its first inputs arrive)
        static uint8_t goBody[8 + kRandomSize * 2 + 4];          // (+ the race's phones: linkMultiPhone)
        std::memcpy(goBody, body, sizeof(body));
        std::memcpy(goBody + sizeof(body), &g.mask, 4);
        const bool acked = WaitFor([] { return AllGuests([](int x) { return g.goAcked[x] || g.remoteFrame[x][g.delay % kRing] == g.delay + 1; }); }, 30000,
                                   [] { Send(GO, g.epoch, goBody, sizeof(goBody)); }, 50);
        if (!acked) { Log("a guest never answered GO: playing alone"); g.phase = Phase::Idle; return; }
        SendDrops();          // (linkDropOut: the phones that never came)
    } else {
        const bool go = WaitFor([] { return g.goReceived; }, 30000, [] { Send(READY, g.epoch); }, 100);
        if (!go) { Log("no GO from the host: playing alone"); g.phase = Phase::Idle; return; }
        uint8_t rnd8[kRandomSize * 2];
        { std::lock_guard<std::mutex> lock(g.mutex); std::memcpy(rnd8, g.goRandom, sizeof(rnd8)); g.baseTime = g.goTime; }
        for (int i = 0; i < 2; ++i) {
            uint32_t rnd = 0;
            if (Memory::TryRead32(race + (i ? kRaceStaticRandom : kRaceDynamicRandom), rnd) && rnd != 0 && Memory::Contains(rnd, kRandomSize))
                std::memcpy(Memory::GetPointer(rnd + 4, kRandomSize - 4), rnd8 + i * kRandomSize + 4, kRandomSize - 4);  // (keep its vtable)
        }
        for (int i = 0; i < 3; ++i) Send(GO_ACK, g.epoch);
    }
    {   const uint32_t n = ReseedRandoms(g.baseTime); LogShared("race %u: %u other random number makers given the same seeds", g.epoch, n); }
    {   uint32_t race = 0, dyn = 0; if (Memory::TryRead32(kRaceManagerPtr, race) && race != 0) Memory::TryRead32(race + kRaceDynamicRandom, dyn); g.syncDyn = dyn; g.restartSeeds = false; g.restarts = 0; g.restartAskFrame = 0;
        g.syncEpoch = g.epoch; }          // (linkNextRaceInStep, linkNextRaceMeet)
    LogHashParts("meeting point");
    DumpInput("meeting point");
    LogKartFlags("meeting point");
    g.frame = 0;
    g.advAvg = 0;
    for (uint32_t i = 0; i < kRing; ++i) { g.localFrame[i] = 0; g.myHashFrame[i] = 0; }
    // the pads until the first in-step frame fills them: players 1 and 2 there and idle, 3 and 4 nobody (they were left over or
    // zero, so 3 and 4 seemed to plug in for one frame and come out again, 2026-12-20 logs)
    for (uint32_t i = 0; i < PAD_CHANMAX; ++i) { g.framePads[i] = PADStatus{}; g.framePads[i].err = i < static_cast<uint32_t>(g.players) ? PAD_ERR_NONE : PAD_ERR_NO_CONTROLLER; }
    g.desyncSaid = false;
    g.phase = Phase::Synced;
    LogShared("race %u in step (delay %u), %d phones, this one player %d", g.epoch, g.delay, g.players, g.me + 1);
}

// (armplayTestSkipToFinish, PC test version only: ARMPLAY_TEST_SKIP_SECONDS=n) n seconds into a race run in step, every copy ends the race
// of every human player at the same frame (Raceinfo::EndPlayerRace, PAL 80533C6C: r3 the race manager, r4 the player), so race end,
// the results and Next Race get tested without anybody driving a lap. Off unless the variable is set; phones never set it
void TestSkipToFinish(CpuContext* ctx) {
    static const int seconds = [] { const char* v = std::getenv("ARMPLAY_TEST_SKIP_SECONDS"); return v ? std::atoi(v) : 0; }();
    if (seconds <= 0 || !ctx || g.frame != static_cast<uint32_t>(seconds) * 60u) return;
    uint32_t race = 0;
    if (!Memory::TryRead32(kRaceManagerPtr, race) || race == 0) return;
    for (int pl = 0; pl < g.players && pl < kMaxRacePhones; ++pl) {
        const SavedRegs saved(ctx);
        ctx->gpr[3] = race;
        ctx->gpr[4] = static_cast<uint32_t>(pl);
        MKW_GUEST_FUNC(80533C6C)(ctx);
        saved.Restore(ctx);
    }
    LogShared("test: the race ended for the %d human players at frame %u (ARMPLAY_TEST_SKIP_SECONDS=%d)", g.players, g.frame, seconds);
}

void RunSyncedFrame() {
    // this phone's input now is for frame + delay; the frame itself waits for the other phone's
    PADStatus local[PAD_CHANMAX]{};
    if (g.reader) g.reader(local);
    // (linkTimeSync, 23:45: the dips came from the two phones not being lined up: the one ahead kept stopping a few ms to wait for the
    // other's input and its retrace clock then caught up again, over and over ("waited for the other phone ... 81 frames waited").
    // Each phone counts how far ahead of the other it is (its frame minus the other's newest input frame minus the delay: includes
    // the network's delay), sends that count, and the difference of the two counts halved is how far ahead it really is. The one ahead
    // by more than half a frame eases its retrace clock back 1 ms a frame (a frame of 17.7 ms instead of 16.7, not a stop) until the
    // two are lined up. Bigger gaps (a phone stalling) are left to the retrace clock's own catching up)
    {
        int myAdvQ = 0;
        double rel = 0;
        // (linkMultiPhone) a guest lines up with the host; the host with the guest furthest behind (the largest lead it has)
        {   std::lock_guard<std::mutex> lock(g.mutex);
            bool any = false;
            for (int x = 0; x < kMaxPhones; ++x) {
                if (x == g.seat || !(g.mask & (1u << x)) || (!g.host && x != 0) || g.peerNewest[x] == 0 || g.dropAt[x] != 0) continue;
                const double remoteNow = static_cast<double>(g.peerNewest[x] - 1) - static_cast<double>(g.delay);
                const double mine = static_cast<double>(g.frame) - remoteNow;
                const double r = (mine - g.peerAdvQ[x] / 16.0) / 2.0;
                g.myAdvQSeat[x] = static_cast<int>(std::lround(std::clamp(mine, -1000.0, 1000.0) * 16.0));
                if (!any || r > rel) { rel = r; myAdvQ = static_cast<int>(std::lround(std::clamp(mine, -1000.0, 1000.0) * 16.0)); }
                any = true;
            }
            g.myAdvQ = myAdvQ;
        }
        if (g.frame > g.delay + 30) {
            g.advAvg = g.advAvg * 0.9 + rel * 0.1;
            if (g.advAvg > 0.5 && g.advAvg < 6.0) { VI_HLE_DelaySchedule(1000); ++g.easeCount; }
        }
    }
    g.local[(g.frame + g.delay) % kRing] = Pack(local[0]);
    g.localFrame[(g.frame + g.delay) % kRing] = g.frame + g.delay + 1;
    SendInputs();
    Pad12 mine = g.frame < g.delay ? Neutral() : g.local[g.frame % kRing];
    if (g.frame % 600 == 300) Log("own input (frame %u): read buttons %04x stick %d, used buttons %04x stick %d, as player %d", g.frame, local[0].button, local[0].stickX, mine.button, mine.sx, g.me + 1);
    Pad12 inputs[kMaxRacePhones];          // (linkMultiPhone: per player of the race)
    for (auto& x : inputs) x = Neutral();
    if (g.frame >= g.delay) {
        const uint32_t f = g.frame;
        const auto w0 = Clock::now();
        // (linkNextRaceMeet) a guest stops waiting when the host has sent its next race or said BYE: not 15 s of a frozen game
        const auto moved = [] { return !g.host && (g.epoch != g.syncEpoch || g.seatBye[0]); };
        // (linkDropOut) a seat that is out of the race from a frame on isn't waited for from then; the host puts a seat out when it said
        // BYE (it left, or went on to the next race first) or after 2.5 s without its inputs
        static uint32_t fNow; fNow = f;
        const auto have = [](int x) { return g.remoteFrame[x][fNow % kRing] == fNow + 1 || (g.dropAt[x] != 0 && fNow + 1 >= g.dropAt[x]); };
        if (g.host) {
            std::lock_guard<std::mutex> lock(g.mutex);
            for (int x = 1; x < kMaxPhones; ++x) if ((g.mask & (1u << x)) && g.seatBye[x] && g.dropAt[x] == 0 && !have(x)) { g.dropAt[x] = f + 1; Log("seat %d said bye: out of the race from frame %u", x + 1, f); }
        }
        // (the host: a seat that says BYE while this frame waits for it stops the wait at once: 17:04 log, the host sat 2.5 s at each race's
        // end while a guest that had gone on to the next race's intro first was waited for)
        const auto all = [have] { for (int x = 0; x < kMaxPhones; ++x) if (x != g.seat && (g.mask & (1u << x)) && !have(x) && !(g.host && g.seatBye[x])) return false; return true; };
        bool got = WaitFor([moved, all] { return moved() || all(); }, g.host ? 8000 : 12000,          // (linkDropOutSlower: 2.5 s dropped a guest that only hitched at the start)
                            [] { SendInputs(); if (g.host) SendDrops(); }, 16);
        if (moved()) { LogShared("the host went on (to the next race, or left) at this phone's frame %u: this race ends here", g.frame); EndRace("the host went on"); return; }
        if (g.host) {
            bool any = false;
            {   std::lock_guard<std::mutex> lock(g.mutex);
                for (int x = 1; x < kMaxPhones; ++x) if ((g.mask & (1u << x)) && g.seatBye[x] && g.dropAt[x] == 0 && !have(x)) { g.dropAt[x] = f + 1; any = true; Log("seat %d said bye: out of the race from frame %u", x + 1, f); } }
            if (any) SendDrops();
        }
        if (!got && g.host) {
            std::string who;
            {   std::lock_guard<std::mutex> lock(g.mutex);
                for (int x = 1; x < kMaxPhones; ++x) if ((g.mask & (1u << x)) && !have(x)) { g.dropAt[x] = f + 1; char w[16]; std::snprintf(w, sizeof(w), " %d", x + 1); who += w; } }
            LogShared("seat(s)%s silent for 8 s: out of the race from frame %u, their racers do nothing; the others race on", who.c_str(), f);
            SendDrops();
            got = true;
        }
        {   // how long the frames waited for the other phone (logged every 600 frames with the frame rate: "quite laggy", 2026-12-20)
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - w0).count();
            g.waitMs += ms; if (ms > g.waitMax) g.waitMax = ms; if (ms > 2.0) ++g.waitCount; if (ms > 16.7) ++g.waitLong;
            g.lastWaitMs = ms;
            g_linkWaitMsSecond.store(g_linkWaitMsSecond.load(std::memory_order_relaxed) + ms, std::memory_order_relaxed);
        }
        if (!got) {
            std::string who;
            {   std::lock_guard<std::mutex> lock(g.mutex);
                for (int x = 0; x < kMaxPhones; ++x) if (x != g.seat && (g.mask & (1u << x)) && g.remoteFrame[x][f % kRing] != f + 1) { char w[16]; std::snprintf(w, sizeof(w), " %d", x + 1); who += w; } }
            Log("seat(s)%s stopped answering at frame %u", who.c_str(), g.frame);
            Send(BYE, g.epoch);
            EndRace("no answer");
            return;
        }
        if (g.host && f % 10 == 0) SendDrops();          // (linkDropOut: again now and then, for a lost packet)
        std::lock_guard<std::mutex> lock(g.mutex);
        for (int x = 0; x < kMaxPhones; ++x) {
            const int pl = PlayerOfSeat(g.mask, x);
            if (pl < 0 || pl >= kMaxRacePhones || x == g.seat) continue;
            inputs[pl] = (g.dropAt[x] != 0 && f + 1 >= g.dropAt[x]) ? Neutral() : g.remote[x][f % kRing];          // (linkDropOut: out: does nothing)
        }
    }
    if (g.me >= 0 && g.me < kMaxRacePhones) inputs[g.me] = mine;
    {   // (linkStaticRandomFrame, 2026-12-26: three phones in step, every kart in the same place, but the race's second Random (the
        // "static" one) differed on every phone from the first check on: it is also used by what each phone draws (each shows its own
        // player), so it is drawn from a different number of times. At the finish the racers not yet home got their times from it.)
        // (linkRandomsEveryFrame, 17:04 Grand Prix log: then the race's main ("dynamic") Random split the same way near each race's end,
        // only on the phone whose player had just finished (its finish screen draws from it too); an item roll later the whole race
        // differed.) Every Random of the race now starts every in-step frame with the same seed on every phone, so the race's own logic,
        // which runs first in a frame, draws the same numbers everywhere whatever each phone's screen drew the frame before
        uint32_t race = 0, dyn = 0, sta = 0;
        if (Memory::TryRead32(kRaceManagerPtr, race) && race != 0) {
            Memory::TryRead32(race + kRaceDynamicRandom, dyn);
            Memory::TryRead32(race + kRaceStaticRandom, sta);
            uint32_t list[18]; uint32_t n = 0;
            if (dyn != 0) list[n++] = dyn;
            if (sta != 0) list[n++] = sta;
            for (uint32_t i = 0; i < g.otherRandomCount && n < 18; ++i) list[n++] = g.otherRandoms[i];
            uint32_t vt = 0;
            if (dyn != 0) Memory::TryRead32(dyn, vt);
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t r = list[i];
                uint32_t rv = 0;          // (still a Random: same vtable as the race's own; one freed since isn't written to)
                if (!Memory::Contains(r, kRandomSize) || !Memory::TryRead32(r, rv) || vt == 0 || rv != vt) continue;
                uint64_t z = g.baseTime + 0x9E3779B97F4A7C15ull * (static_cast<uint64_t>(g.frame) * 32 + 7 + i);
                z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; z ^= z >> 31;
                Memory::Write32(r + 8, uint32_t(z >> 32)); Memory::Write32(r + 12, uint32_t(z));
                Memory::Write32(r + 16, uint32_t(z >> 32)); Memory::Write32(r + 20, uint32_t(z));
            }
        }
    }
    // the frame's pads: chan n player n (the host's player 0), the chans past the race's phones nobody
    // (linkOwnScreenGuestFirst, undone 2026-12-24: was "const bool mineFirst = g.host || g.ownScreen;"; linkMultiPhone: no swap at all)
    for (auto& s : g.framePads) { s = PADStatus{}; s.err = PAD_ERR_NO_CONTROLLER; }
    for (int pl = 0; pl < g.players && pl < kMaxRacePhones && pl < static_cast<int>(PAD_CHANMAX); ++pl) Unpack(inputs[pl], g.framePads[pl]);

    {   // (armplayLinkFinishWatch, linkFinishWatch, 2026-12-26 20:13: the host crossed the line, its race went on, and at that moment its copy of the guests'
        // karts left the others' (OUT OF STEP at the next check, the guests' players in other places). Every phone logs each human
        // player's finish and the race's stage as they change, and what the controllers give shortly after, to see what the finish
        // changes on the finisher's phone)
        static uint32_t lastFlags[kMaxRacePhones] = {};
        static uint32_t lastStage = 0xFFFFFFFF, dumpAt = 0, raceEpoch = 0;
        if (raceEpoch != g.epoch) { raceEpoch = g.epoch; for (auto& f : lastFlags) f = 0; lastStage = 0xFFFFFFFF; dumpAt = 0; }
        uint32_t race = 0, list = 0;
        if (Memory::TryRead32(kRaceManagerPtr, race) && race != 0 && Memory::TryRead32(race + kRacePlayers, list) && list != 0) {
            for (int pl = 0; pl < g.players && pl < kMaxRacePhones; ++pl) {
                uint32_t p = 0, flags = 0;
                if (!Memory::TryRead32(list + 4u * pl, p) || p == 0 || !Memory::TryRead32(p + 0x38, flags)) continue;
                if (flags != lastFlags[pl]) {
                    LogShared("finish watch: player %d's race flags %08x -> %08x at frame %u", pl + 1, lastFlags[pl], flags, g.frame);
                    lastFlags[pl] = flags;
                    if (dumpAt == 0) dumpAt = g.frame + 30;
                }
            }
            uint32_t stage = 0;
            if (Memory::TryRead32(race + 0x28, stage) && stage != lastStage) {
                LogShared("finish watch: race stage %u -> %u at frame %u", lastStage, stage, g.frame);
                lastStage = stage;
            }
        }
        if (dumpAt != 0 && g.frame == dumpAt) { DumpInput("30 frames after a finish"); LogKartPositions("30 frames after a finish"); }
        if (dumpAt != 0 && g.frame == dumpAt + 90) { DumpInput("2 s after a finish"); LogKartPositions("2 s after a finish"); }
    }
    if (g.frame == 120) DumpInput("frame 120");
    if (g.frame == 300 || g.frame == 900) LogKartFlags(g.frame == 300 ? "frame 300" : "frame 900");
    // the in-step check, every second: both phones hash the race at the same frame
    if (g.frame % 60 == 0) {
        const uint32_t h = RaceHash();
        g.myHash[g.frame % kRing] = h;
        g.myHashFrame[g.frame % kRing] = g.frame + 1;
        uint32_t body[2] = {g.frame, h};
        Send(HASH, g.epoch, body, sizeof(body));
    }
    if (!g.desyncSaid) {
        bool out = false; uint32_t outF = 0, mineH = 0, theirH = 0; int outSeat = 0;
        {   std::lock_guard<std::mutex> lock(g.mutex);   // (logged after: sending takes this lock too)
            // (linkMultiPhone: the host checks every guest, a guest the host)
            for (uint32_t back = 60; back <= 240 && back <= g.frame && !out; back += 60) {
                const uint32_t f = (g.frame - back) / 60 * 60;
                for (int x = 0; x < kMaxPhones; ++x) {
                    if (x == g.seat || !(g.mask & (1u << x)) || (!g.host && x != 0)) continue;
                    if (g.peerHashFrame[x][f % kRing] == f + 1 && g.myHashFrame[f % kRing] == f + 1 && g.peerHash[x][f % kRing] != g.myHash[f % kRing]) {
                        out = true; outF = f; mineH = g.myHash[f % kRing]; theirH = g.peerHash[x][f % kRing]; outSeat = x;
                        break;
                    }
                }
            }
        }
        if (out) {
            LogShared("OUT OF STEP at frame %u with seat %d (mine %08x, theirs %08x)", outF, outSeat + 1, mineH, theirH);
            LogHashParts("now, after OUT OF STEP");
            LogKartPositions("after OUT OF STEP");
            g.desyncSaid = true;
        }
    }
    {   // (linkFrameWork, 2026-12-24: after time sync the waits were small but both phones still ran 53-56 fps at times; which phone is slow by itself?)
        const auto t = Clock::now();
        if (g.frame > 0 && g.lastFrameAt != Clock::time_point{}) {
            const double work = std::chrono::duration<double, std::milli>(t - g.lastFrameAt).count() - g.lastWaitMs;
            if (work > g.workMax) g.workMax = work;
            if (work > 18.5) ++g.slowFrames;
        }
        g.lastFrameAt = t; g.lastWaitMs = 0;
    }
    if (g.frame % 600 == 0) {
        const auto now = Clock::now();
        const double secs = g.frame == 0 ? 0.0 : std::chrono::duration<double>(now - g.statAt).count();
        if (g.frame == 0) Log("frame 0");
        else LogShared("frame %u: %.1f fps; waited for the other phone %.0f ms in all (%u frames waited, %u over a frame, longest %.0f ms); "
                 "ahead by %.2f frames, eased back %u ms; own slow frames %u (longest %.0f ms, not counting waits)", g.frame,
                 secs > 0 ? 600.0 / secs : 0.0, g.waitMs, g.waitCount, g.waitLong, g.waitMax, g.advAvg, g.easeCount, g.slowFrames, g.workMax);
        g.statAt = now; g.waitMs = 0; g.waitMax = 0; g.waitCount = 0; g.waitLong = 0; g.easeCount = 0; g.slowFrames = 0; g.workMax = 0;
        if (g.frame == 600) DumpInput("frame 600");
        if (g.frame <= 3600) { char when[24]; std::snprintf(when, sizeof(when), "frame %u", g.frame); LogHashParts(when); }
        if (g.frame % 1800 == 0) LogKartPositions("every 30 s");
    }
    ++g.frame;
}

} // namespace

// ---------------------------------------------------------------- the API
bool Active() { Configure(); return g.active; }
bool IsHost() { return Active() && g.host; }
int Me() { return g.me; }

// (armplayTestAutopilotRoute) the kart of player Me() (player 1 when there is no link); the route from CourseMap (PAL *0x809BD6E8):
// +0x08 the ENPT accessor (KMP section order: the file 0, KTPT 4, ENPT 8, ENPH 0x0C; the first try read +0x0C and got the 6 paths): +0 the entries (pointers), +4 their count (u16); each entry +0 -> the raw point: x y z, then its width
bool OwnKartPos(float out[3]) {
    uint32_t at = 0;
    if (!KartPos(static_cast<uint32_t>(g.me > 0 ? g.me : 0), at)) return false;
    for (int k = 0; k < 3; ++k) { const uint32_t v = Memory::Read32(at + 4u * k); std::memcpy(&out[k], &v, 4); }
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

int CourseRoute(float* xyz, int maxPoints) {
    // (the accessor's count read 1 on the 2nd try, so only its first entry is trusted: that is a pointer into the KMP file itself,
    // where the ENPT section is "ENPT", u16 count, u16 0, then the points one after another, 0x14 bytes each: x y z, width, 4 bytes)
    uint32_t map = 0, acc = 0, entries = 0, e = 0, raw = 0;
    if (!Memory::TryRead32(MKW_GADDR(809BD6E8), map) || map == 0 || !Memory::TryRead32(map + 0x08, acc) || acc == 0) return 0;
    if (!Memory::TryRead32(acc, entries) || entries == 0 || !Memory::TryRead32(entries, e) || e == 0 || !Memory::TryRead32(e, raw) || raw < 8) return 0;
    // (the 3rd try found 'KTPT', the start points, there: the KMP's sections come one after another, KTPT then ENPT, so the ENPT
    // header is looked for after it)
    uint32_t magic = 0, header = raw - 8;
    bool found = false;
    for (uint32_t step = 0; step < 0x4000; step += 4) {
        if (!Memory::TryRead32(header + step, magic)) break;
        if (magic == 0x454E5054u) { header += step; found = true; break; }          // 'ENPT'
    }
    if (!found) {
        static bool said = false;
        if (!said) { said = true; LogShared("autopilot: no ENPT section after the start points"); }
        return 0;
    }
    raw = header + 8;
    const int count = std::min<int>(Memory::Read16(header + 4), maxPoints);
    { static int said = -1; if (said != count) { said = count; LogShared("autopilot: route of %d points from the course file", count); } }
    int got = 0;
    for (int i = 0; i < count; ++i) {
        const uint32_t at = raw + 0x14u * static_cast<uint32_t>(i);
        if (!Memory::Contains(at, 12)) break;
        bool ok = true;
        for (int k = 0; k < 3; ++k) {
            const uint32_t v = Memory::Read32(at + 4u * k);
            float f; std::memcpy(&f, &v, 4);
            if ((v & 0x7F800000u) == 0x7F800000u || std::fabs(f) > 1.0e6f) ok = false;          // (bits: fast-math builds drop isfinite)
            xyz[3 * got + k] = f;
        }
        if (!ok) break;
        ++got;
    }
    return got;
}
bool Synced() { return g.active && g.phase == Phase::Synced; }
int Humans() { return Synced() ? std::min(g.players, kMaxRacePhones) : 0; }
void SetLocalReader(LocalReader reader) { g.reader = reader; }

// (linkIntroTogether, 2026-12-26, user: the course intro's flyover and its sound ran at different times on each phone, then the race was
// in step, "it does not feel like the same game") Each phone's course intro is held at its first frame once it is loaded: the guests
// tell the host, the host waits for every guest in the race (10 s at most) and says go, and every phone starts the flyover then, so
// the pictures and the music run together (within the network's delay, a few ms). Once per intro.
void HoldIntroTogether() {
    if (g.phase != Phase::Idle) return;
    const uint32_t section = CurrentSection();
    if (section < 0x19 || section > 0x1D) return;
    if (g.host ? g.mask == 1u : !g.inHostIntro) return;          // (no guests in the race / not the host's intro)
    if (g.host && g.nextIntroToSend) return;          // (the next race's intro: held once its settings have gone to the guests, a frame later)
    const uint32_t key = (g.host ? g.epoch : g.introEpoch) + 1;
    static uint32_t heldFor = 0;
    if (heldFor == key) return;
    heldFor = key;
    const auto start = Clock::now();
    if (g.host) {
        const bool all = WaitFor([&] { return AllGuests([&](int s) { return g.introReady[s] == key; }); }, 10000, nullptr, 0);
        for (int i = 0; i < 3; ++i) Send(INTRO_GO, key - 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(4));          // (about the network's delay: the guests start with the host)
        LogShared("course intro: %s; started on every phone together after %lld ms", all ? "every phone ready" : "NOT every phone ready in 10 s",
                  static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()));
    } else {
        const bool go = WaitFor([&] { return g.introGo == key; }, 12000, [] { Send(INTRO_READY, g.introEpoch); }, 100);
        LogShared("course intro: %s after %lld ms", go ? "the host said go" : "NO go from the host in 12 s, starting anyway",
                  static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()));
    }
}

void OnInputFrame(CpuContext* ctx) {
    if (!Active()) return;
    HoldIntroTogether();
    const auto now = Clock::now();
    if (now - g.lastHello > std::chrono::seconds(1)) {
        g.lastHello = now;
        SendHello();
        std::lock_guard<std::mutex> lock(g.mutex);
        // (linkMultiPhone: each phone, the first time it's heard from)
        static bool told[kMaxPhones] = {};
        for (int x = 0; x < kMaxPhones; ++x) {
            if (x == g.seat || g.peerBuild[x] == 0 || told[x]) continue;
            told[x] = true;
            Log("%s is here (seat %d, build %08x%s, pick %08x)", x == 0 ? "the host" : "a guest", x + 1, g.peerBuild[x], g.peerBuild[x] == g.build ? ", the same" : ", A DIFFERENT BUILD", g.peerPick[x]);
        }
    }

    // (linkOwnPicks, 2026-12-25, user: "players can each select their own karts and characters") the guest picks its character and
    // vehicle in its own game's menus (a 1-player VS race's character and vehicle screens, while the host is choosing): its menu
    // settings' player 0 is read every second and goes to the host in HELLO; the host puts it in as player 2 when its race is chosen
    // (BeforeInitRace, which was written for ARMPLAY_LINK_PICK but never called). Only a pick that changed from what the guest's menus
    // held at the start counts (the menus start with a default), and Miis (ids from 0x18) stay the host's choice: a Mii's look is
    // each console's own
    // (linkPickOwnMenusOnly, 00:13: once the host's settings were here the guest read the HOST's character as its own pick (player 1 of
    // the copied settings) and sent it: the host raced the guest as itself, with the guest's models floating over it. Only in the
    // guest's own menus, before the host's settings came)
    if (!g.host && g.phase == Phase::Idle && !g.inHostIntro && (CurrentSection() == 0x48 || CurrentSection() == 0x49)) {
        static auto lastPickLook = Clock::time_point{};
        static uint32_t firstSeen = 0xFFFFFFFEu;
        if (now - lastPickLook > std::chrono::seconds(1)) {
            lastPickLook = now;
            uint32_t cfg = 0;
            static uint32_t pickApplied = 0xFFFFFFFEu;          // (linkPickOwnMenusOnly: after the host's settings came, the pick is looked for afresh)
            if (pickApplied != g.appliedEpoch) { pickApplied = g.appliedEpoch; firstSeen = 0xFFFFFFFEu; }
            if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) {
                const uint32_t pl = cfg + kMenuScenario + kScenarioPlayers;
                const uint32_t c = Memory::Read32(pl + kPlayerCharacter), v = Memory::Read32(pl + kPlayerVehicle);
                // (linkGuestDrift, 23:01: the guest's drift choice never reached the host: it rides in the pick's bit 15, from this
                // phone's player 1 controller holder (Input::Manager + 4, +0xC0: RealControllerHolder::SetDriftType's value, 0 manual))
                uint32_t im = 0;
                const uint32_t drift = Memory::TryRead32(kInputManagerPtr, im) && im != 0 && Memory::Read16(im + 4 + 0xC0) != 0 ? 0x8000u : 0u;
                const uint32_t both = (c << 16) | (v & 0x7FFF) | drift;
                if (firstSeen == 0xFFFFFFFEu) firstSeen = both;
                if (both != firstSeen && c < 0x18 && v < 0x24 && Memory::Read32(pl + kPlayerType) == 0 && both != g.pick) {
                    g.pick = both;
                    LogShared("the guest picked character %u, vehicle %u, %s drift", c, v, drift ? "automatic" : "manual");
                    SendHello();
                }
            }
        }
    }

    // (linkGuestStraightToCharacters, 22:02: the guest had to choose Grand Prix / VS / ... itself, and could choose wrong; and it could
    // start a race of its own. linkGuestVsPage, 22:15: the "change driver" menus (section 49) went on as a Time Trial (race the ghost?) and
    // Back still reached the mode select. Now the guest stays in the ordinary Single Player menus (48): whenever their top page is the
    // mode select (page 69) it does what that page's VS button does (Pages::SinglePlayer::OnButtonClick, USA 8082fc84, read from the
    // game) and goes straight to the character select (6B), so Back from the characters comes straight back. A race the guest's own
    // menus start goes back to those menus: only the host starts races. linkSkipMainMenu: on both phones the main menu (section 41,
    // Single Player / Multiplayer) goes straight to the Single Player menus)
    if (g.ownScreen && g.phase == Phase::Idle) {
        uint32_t sm = 0, cur = 0, cfg = 0;
        if (Memory::TryRead32(kSectionManagerPtr, sm) && sm != 0) {
            const uint32_t next = Memory::Read32(sm + kSectionNext);
            const uint32_t curId = Memory::TryRead32(sm + kSectionCurrent, cur) && cur != 0 ? Memory::Read32(cur) : 0xFFFFFFFFu;
            {   // (linkSectionLog, 22:36: none of the menu skips showed in the log: every change of this phone's section, current and next)
                static uint32_t lastCur = 0xFFFFFFFEu, lastNext = 0xFFFFFFFEu;
                if (curId != lastCur || next != lastNext) { lastCur = curId; lastNext = next; LogShared("sections: current %02x, next %02x", curId, next); }
            }
            // (linkGuestProfileThenCharacters, 23:11, user: "all the connected user does is select a profile, then it goes straight to
            // character selection". The guest's menus are the "change driver" ones (section 49), which start at the character select,
            // with the VS settings put back whenever its character select set them otherwise (CharacterSelect::OnInit writes the game
            // mode: in 49 it was Time Trial, 22:15). Its mode select (48) is never reached: 48 and the main menu go to 49)
            const bool guestMenus = curId == 0x48 || curId == 0x49;
            // (linkGuestLicenseSkip, 23:33, user: the Fold "still makes you click on the main menu screen that you're player 1": the
            // license select (page 65). On the guest it presses the first license itself, as its button does
            // (Pages::LicenseSelect::OnLicenseButtonClick, PAL 805EB7A0, USA 80632a78: the license from the button's +0x240, 1-4); the
            // buttons are the page's array at +0x468, 0x254 each (Pages::LicenseSelect::__ct). Only a first button that reads license 1)
            // (23:39, user: "I don't want it to auto select a licence. The user chooses that": undone (false &&). It's the page after
            // the license, the main menu, that goes: linkSkipMainMenuPage below)
            if (false && !g.host && cur != 0 && next == 0xFFFFFFFFu) {
                static auto lastLook = Clock::time_point{};
                static auto lastPress = Clock::time_point{};
                const uint32_t licPage = Memory::Read32(cur + 0x08 + 0x65 * 4);
                if (licPage != 0 && Clock::now() - lastLook > std::chrono::milliseconds(200) && Clock::now() - lastPress > std::chrono::seconds(3)) {
                    lastLook = Clock::now();
                    const SavedRegs saved(ctx);
                    ctx->gpr[3] = cur;
                    MKW_GUEST_FUNC(80622EA0)(ctx);          // Section::GetTopLayerPage
                    const uint32_t top = ctx->gpr[3];
                    saved.Restore(ctx);
                    const uint32_t button = licPage + 0x468;
                    if (top == licPage && Memory::Read32(button + 0x240) == 1) {
                        lastPress = Clock::now();
                        ctx->gpr[3] = licPage;
                        ctx->gpr[4] = button;
                        ctx->gpr[5] = 0;
                        MKW_GUEST_FUNC(805EB7A0)(ctx);      // Pages::LicenseSelect::OnLicenseButtonClick
                        saved.Restore(ctx);
                        LogShared("the guest's license select: the first license pressed for it");
                    }
                }
            }
            // (linkSkipMainMenuPage, 23:39: the main menu (Single Player / Multiplayer...) is a page (5A) of the title's section (3F), not
            // section 41, so skipping 41 never caught it. On both phones, once it is the top page it does what its Single Player button
            // does (Pages::MainMenu::OnButtonClick, USA 80831af8): ResetSectionParamsAndRacedataScenario1(page, 1), then
            // Pages::Menu::ChangeSectionWithDelayById(page, 48, 0). The guest's 48 then becomes 49 below)
            // (linkSkipMainMenuEarly, 23:50: it still showed for a moment, waiting for the page to be fully in. Now the section change
            // starts as soon as the license select has chosen to go to it (its next page, +0x1308 (the license page's own), is 5A and
            // it is no longer the active page) or the main menu page is on top at all, through the section manager itself
            // (setNextSection 48 + startChangeSection), so the main menu is never drawn)
            if (cur != 0 && next == 0xFFFFFFFFu) {
                static auto lastLook = Clock::time_point{};
                static auto lastPress = Clock::time_point{};
                const uint32_t mainPage = Memory::Read32(cur + 0x08 + 0x5A * 4);
                const uint32_t licPage = Memory::Read32(cur + 0x08 + 0x65 * 4);
                if (mainPage != 0 && Clock::now() - lastLook > std::chrono::milliseconds(16) && Clock::now() - lastPress > std::chrono::seconds(3)) {
                    lastLook = Clock::now();
                    const SavedRegs saved(ctx);
                    ctx->gpr[3] = cur;
                    MKW_GUEST_FUNC(80622EA0)(ctx);          // Section::GetTopLayerPage
                    const uint32_t top = ctx->gpr[3];
                    saved.Restore(ctx);
                    // (00:02, user: the main menu still showed too long. The license page's +0x1308 is its next page: OnActivate sets it to -1
                    // (Pages::LicenseSelect::OnActivate, USA 80632a4c), a license pressed sets 5A (the main menu). So 5A there means the
                    // license was chosen: the black fade into the Single Player menus starts then, while the license page goes out)
                    const bool licLeaving = licPage != 0 && top == licPage && Memory::Read32(licPage + 0x1308) == 0x5A;
                    if (top == mainPage || licLeaving) {
                        lastPress = Clock::now();
                        ctx->gpr[3] = mainPage;
                        ctx->gpr[4] = 1;
                        MKW_GUEST_FUNC(808516BC)(ctx);      // Pages::MainMenu::ResetSectionParamsAndRacedataScenario1
                        saved.Restore(ctx);
                        ctx->gpr[3] = sm;
                        ctx->gpr[4] = 0x48;
                        ctx->gpr[5] = 0;
                        MKW_GUEST_FUNC(80635A3C)(ctx);      // SectionManager::setNextSection
                        saved.Restore(ctx);
                        ctx->gpr[3] = sm;
                        ctx->gpr[4] = 0;
                        ctx->gpr[5] = 0x000000FFu;
                        MKW_GUEST_FUNC(80635AC8)(ctx);      // SectionManager::startChangeSection
                        saved.Restore(ctx);
                        LogShared("the main menu: Single Player chosen for this phone (%s)", licLeaving ? "as the license select left" : "main menu on top");
                    }
                }
            }
            if ((g.host || g.inHostIntro) && curId >= 0x19 && curId <= 0x1D && next != curId && next >= 0x1E && next <= 0x2B) {
                // (linkIntroBothWays: this phone's intro is going to the race (skipped or ended): the other phone's goes too. The guest
                // goes on its own, with the host's settings it got with the intro; the host's race then finds it already on its way)
                static uint32_t toldFor = 0xFFFFFFFFu;
                if (toldFor != g.epoch) { toldFor = g.epoch; Send(INTRO_SKIP, g.epoch); LogShared("this phone's intro is going to the race (%02x): told the other phone", next); }
            }
            if (next != curId && (next == 0x41 || (!g.host && next == 0x48))) {
                const uint32_t to = g.host ? 0x48 : 0x49;
                Memory::Write32(sm + kSectionNext, to);
                LogShared("straight to section %02x instead of %02x", to, next);
            } else if (!g.host && curId == 0x49 && !g.inHostIntro && Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0 && Memory::Read32(cfg + kMenuScenario + 0xB50) != 1) {
                // (linkIntroKeepsHostSettings, 00:02: this put the VS settings back over the host's (a Grand Prix) just as its intro came,
                // so the guest's race had other computer racers: not once the host's settings are here)
                uint32_t gc = 0;
                if (Memory::TryRead32(sm + 0x98, gc) && gc != 0) Memory::Write32(gc + 0x74, 2);
                Memory::Write32(cfg + 0x1780, Memory::Read32(cfg + 0x1780) & ~3u);
                Memory::Write32(cfg + 0x1770, 0);
                const uint32_t menu = cfg + kMenuScenario;
                for (uint32_t i = 0; i < 12; ++i) Memory::Write32(menu + kScenarioPlayers + i * kPlayerSize + kPlayerType, i == 0 ? 0 : 1);
                Memory::Write32(menu + 0xB50, 1);          // VS
                Memory::Write32(menu + 0xB54, 5);
                LogShared("the guest's menus: VS settings put back");
            } else if (!g.host && guestMenus && next != curId && next >= 0x19 && next <= 0x2B && Clock::now() - gHostSectionAt > std::chrono::seconds(10)) {
                // (linkGuestNoOwnStart2, 22:49: the guest got past the cup select to the course and into section 1A (the race's
                // course intro) before the race; sent back from there to the menus it crashed. Now caught while still in the menus,
                // 19-2B: the course intros and the races)
                Memory::Write32(sm + kSectionNext, 0x49);
                LogShared("the guest's own menus started a race (section %02x): back to the character select, the host starts races", next);
            } else if (!g.host && guestMenus && cur != 0 && Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) {          // (any next: it needn't read 48 once there)
                static auto lastSkip = Clock::time_point{};
                const uint32_t modePage = Memory::Read32(cur + 0x08 + 0x69 * 4);
                const uint32_t cupPage = Memory::Read32(cur + 0x08 + 0x6E * 4);
                const uint32_t coursePage = Memory::Read32(cur + 0x08 + 0x6F * 4);
                static auto lastBounce = Clock::time_point{};
                if ((modePage != 0 || cupPage != 0) && Clock::now() - lastSkip > std::chrono::milliseconds(1500) && Clock::now() - lastBounce > std::chrono::milliseconds(300)) {
                    const SavedRegs saved(ctx);
                    const PPC_FPR f1 = ctx->fpr[1];
                    ctx->gpr[3] = cur;
                    MKW_GUEST_FUNC(80622EA0)(ctx);          // Section::GetTopLayerPage
                    const uint32_t top = ctx->gpr[3];
                    saved.Restore(ctx);
                    if (top != 0 && top == modePage) {
                        lastSkip = Clock::now();
                        uint32_t gc = 0;
                        if (Memory::TryRead32(sm + 0x98, gc) && gc != 0) Memory::Write32(gc + 0x74, 2);
                        Memory::Write32(cfg + 0x1780, Memory::Read32(cfg + 0x1780) & ~3u);
                        Memory::Write32(cfg + 0x1770, 0);
                        const uint32_t menu = cfg + kMenuScenario;
                        for (uint32_t i = 0; i < 12; ++i) Memory::Write32(menu + kScenarioPlayers + i * kPlayerSize + kPlayerType, i == 0 ? 0 : 1);
                        Memory::Write32(menu + 0xB50, 1);          // VS
                        Memory::Write32(menu + 0xB54, 5);
                        ctx->gpr[3] = modePage;
                        ctx->gpr[4] = 0x6B;
                        ctx->fpr[1].d = 0.0;
                        MKW_GUEST_FUNC(8083761C)(ctx);      // Pages::Menu::LoadNextPageWithDelayById(page, character select, 0)
                        saved.Restore(ctx);
                        ctx->fpr[1] = f1;
                        LogShared("the guest skips the mode select: VS, straight to the character select");
                    } else if (false && top != 0 && (top == cupPage || (coursePage != 0 && top == coursePage))) {
                        // (linkGuestBrowseCourses, 23:22: undone, the guest may look through the cups and courses now; pressing a course
                        // does nothing on the guest: hle/course_click.cpp)
                        // (linkGuestNoCups, 22:18: picking a track sent the guest back to the character select and it lost its place;
                        // the cup select page goes straight back to the drift select, so confirming the kart does nothing)
                        // (linkGuestNoCups2: looked at every frame, not every 1.5 s: tapping through the cups reached a course)
                        lastBounce = Clock::now();
                        ctx->gpr[3] = top;
                        ctx->gpr[4] = 0x6D;
                        ctx->fpr[1].d = 0.0;
                        MKW_GUEST_FUNC(80837830)(ctx);      // Pages::Menu::LoadPrevPageWithDelayById(page, drift select, 0)
                        saved.Restore(ctx);
                        ctx->fpr[1] = f1;
                        LogShared("the guest's cup select: back to the drift select (the host picks the track)");
                    }
                }
            }
        }
    }

    if (g.phase == Phase::Synced) {
        if (!RacePresent()) { g.syncDyn = 0; EndRace("the race left"); return; }
        {   // (linkNextRaceMeet, 2026-12-26: the results' "Next Race" builds the next race while the phones are still in step, but each
            // phone got there on a different frame (8621, 8882, 8969 in one test: the frames counted while loading differ), so the next
            // race ran out of step from its start. Now the phones stop at the next race and meet again, as at any race: the host sends
            // the race's settings anew, every phone waits at the meeting point, then all start counting from frame 0 together)
            uint32_t race = 0, dyn = 0;
            if (Memory::TryRead32(kRaceManagerPtr, race) && race != 0 && Memory::TryRead32(race + kRaceDynamicRandom, dyn) && dyn != 0 && dyn != g.syncDyn && !InRaceSection()) {
                // (linkNextRaceMeet, 16:27 test: the next race of a cup goes through its course intro first (section 19): the host sent
                // the intro's settings as the race's (section ffffffff, local players 3) and a guest crashed. At the intro the phones
                // just stop being in step; they meet again when the race itself is there)
                LogShared("the next race's course intro (frame %u): out of step until the race itself", g.frame);
                for (int i = 0; i < 3; ++i) Send(BYE, g.epoch);
                EndRace("the next race's intro");
                if (!g.host) g.syncDyn = 0;
                // (armplayLinkNextRaceIntro, linkNextRaceIntro, 2026-12-26 20:13, user: "when I continue the next race, none of them play the next race's video":
                // only the host went through the intro; the guests went straight from the results to the race. The host now sends the
                // intro as at a cup's first race, so every phone plays it)
                if (g.host) g.nextIntroToSend = true;
                return;
            }
            if (Memory::TryRead32(kRaceManagerPtr, race) && race != 0 && Memory::TryRead32(race + kRaceDynamicRandom, dyn) && dyn != 0 && dyn != g.syncDyn) {
                LogShared("the next race was built while in step (frame %u): the phones meet again", g.frame);
                EndRace("the next race");
                if (g.host) {
                    uint32_t cfg = 0;
                    g.raceChosen = true; g.raceChosenAt = Clock::now();          // (the same phones)
                    if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) AfterInitRace(cfg);
                } else {
                    g.syncDyn = 0; g.waitDyn = 0;          // (its next race is here already: it waits for the host's settings)
                    for (int i = 0; i < 3; ++i) Send(BYE, g.epoch);          // (the host stops waiting for this phone's inputs)
                }
                return;
            }
        }
        TestSkipToFinish(ctx);
        RunSyncedFrame();
        return;
    }

    if (g.host && g.ownScreen && g.phase == Phase::Idle) {
        // the host's menus chose a split-screen race: it goes to the 1-screen section of it instead (the next section is an id)
        uint32_t sm = 0;
        if (Memory::TryRead32(kSectionManagerPtr, sm) && sm != 0) {
            const uint32_t next = Memory::Read32(sm + kSectionNext);
            if (OnePlayerSection(next) != next) { Memory::Write32(sm + kSectionNext, OnePlayerSection(next)); LogShared("own screen: section %02x instead of %02x", OnePlayerSection(next), next); }
            uint32_t cfg = 0;
            // (linkGuestBeforeIntro, 23:33: the host crashed going from the course intro (section 19) into the race: the guest was put
            // into player 2 only at 19 -> race, after the intro had already loaded every racer's kart models (RaceScene::OnEnter, USA
            // 8054e0d4), so the computer's models were dropped while in use. Now also when the menus go to a course intro (19-1D))
            if (next >= 0x19 && next <= 0x1D && Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) {
                const uint32_t menu = cfg + kMenuScenario;
                const int32_t mode = static_cast<int32_t>(Memory::Read32(menu + 0xB50));
                if (Memory::Read8(menu + 5) == 1 && Memory::Read8(menu + 6) == 1 && mode >= 0 && mode <= 1) HostGuestsIntoPlayers(ctx, cfg, menu, "course intro chosen");
                static auto introSentAt = Clock::time_point{};
                if (!g.introPending && now - introSentAt > std::chrono::seconds(5)) { introSentAt = now; SendIntro(cfg, next); }
            }
            if (g.nextIntroToSend) {          // (linkNextRaceIntro) the next race's intro, once it is on
                const uint32_t current = CurrentSection();
                if (current >= 0x19 && current <= 0x1D && Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) {
                    g.nextIntroToSend = false;
                    LogShared("the next race's course intro goes to the other phones too (section %02x)", current);
                    SendIntro(cfg, current);
                } else if (InRaceSectionId(current)) {
                    g.nextIntroToSend = false;          // (skipped already: the race itself meets as usual)
                }
            }
            if (g.introPending) {          // (resent until the guest has it)
                static auto lastIntro = Clock::time_point{};
                bool acked; { std::lock_guard<std::mutex> lock(g.mutex); acked = AllGuests([](int x) { return g.scenAcked[x]; }); }
                if (acked) { g.introPending = false; Log("race %u: the other phone has the intro's settings", g.epoch); }
                else if (now - lastIntro > std::chrono::milliseconds(250)) { lastIntro = now; SendScenario(); }
            }
            if (InRaceSectionId(OnePlayerSection(next)) && Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) {
                OwnScreenScenario(cfg + kMenuScenario, "race chosen");
                BeforeInitRace(cfg);          // (linkOwnPicks: the guest's own character and vehicle for player 2)
                const uint32_t menu = cfg + kMenuScenario;
                const int32_t mode = static_cast<int32_t>(Memory::Read32(menu + 0xB50));
                if (Memory::Read8(menu + 5) == 1 && Memory::Read8(menu + 6) == 1 && mode >= 0 && mode <= 1) HostGuestsIntoPlayers(ctx, cfg, menu, "race chosen");
            }
        }
    }
    if (g.host) {
        // (linkMultiPhone) back in the menus without a race (the host backed out of the course select): the next race picks its phones again
        if (g.raceChosen && g.phase == Phase::Idle && !g.introPending && now - g.raceChosenAt > std::chrono::seconds(5)) {
            const uint32_t cs = CurrentSection();
            if (cs == 0x48 || cs == 0x49) g.raceChosen = false;
        }
        // a race appeared on the host: its settings go to the guests, then all meet
        uint32_t rm = 0;
        if (!Memory::TryRead32(kRaceManagerPtr, rm) || rm == 0) g.doneRace = 0;
        // (the game makes a RaceManager outside races too, 2026-12-17: one in section 1a before the menus' VS race: only a race section counts)
        uint32_t dynIdle = 0;          // (linkNextRaceMeet: the next race built after this phone stopped waiting: a new race too)
        const bool rebuilt = g.syncDyn != 0 && rm != 0 && Memory::TryRead32(rm + kRaceDynamicRandom, dynIdle) && dynIdle != 0 && dynIdle != g.syncDyn;
        if (g.phase == Phase::Idle && rm != 0 && (rm != g.doneRace || rebuilt) && InRaceSection()) {
            if (rebuilt) { LogShared("the next race is here: the phones meet again"); g.raceChosen = true; g.raceChosenAt = Clock::now(); g.syncDyn = 0; }
            uint32_t cfg = 0;
            if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) AfterInitRace(cfg);
        }
        if (g.phase == Phase::RaceComing) {
            // resend the race's settings until the guest has them
            static auto lastScen = Clock::time_point{};
            bool acked;
            { std::lock_guard<std::mutex> lock(g.mutex); acked = AllGuests([](int x) { return g.scenAcked[x]; }); }
            if (!acked && now - lastScen > std::chrono::milliseconds(250)) { lastScen = now; SendScenario(); }
            static uint32_t ackLogged = 0;
            if (acked && ackLogged != g.epoch) { ackLogged = g.epoch; Log("race %u: the other phone has the race's settings", g.epoch); }
            // (linkIntroRaceWait, 00:02: with the course intro the race manager is already there during the intro, so both phones
            // met and started counting frames in the intro, before the race was even built: countdown and racers off. Only in the race)
            if (RacePresent() && InRaceSection()) StartSyncedRace();
        }
        return;
    }

    // (linkIntroBothWays) the guest left the host's intro on its own and its race is here before the host's race settings: it waits
    // for them (5 s at most), so its race doesn't run ahead
    if (g.inHostIntro && InRaceSection() && RacePresent()) {
        const auto t0 = Clock::now();
        bool got = false;
        while (Clock::now() - t0 < std::chrono::seconds(5)) {
            { std::lock_guard<std::mutex> lock(g.mutex); got = g.scenComplete && g.appliedEpoch != g.epoch; }
            if (got) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        LogShared("the guest's race came before the host's: waited %lld ms (%s)", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()), got ? "it came" : "it didn't");
        if (!got) g.inHostIntro = false;
    }
    // guest: a race from the host arrived: go to it
    bool complete = false;
    uint32_t epoch = 0;
    std::vector<uint8_t> scen;
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        complete = g.scenComplete;
        epoch = g.epoch;
        if (complete && g.appliedEpoch != epoch) {
            scen = g.scen;
            if (scen.size() >= kBlobBase + 4) { uint32_t m; std::memcpy(&m, scen.data() + kBlobBase, 4); SetMask(m); }          // (linkMultiPhone: this phone's player in it)
        }
    }
    if (complete) Send(SCEN_ACK, epoch);
    if (!scen.empty() && scen.size() >= 4 + kRegisteredPadsSize + kScenarioSize * 2) {
        g.appliedEpoch = epoch;
        uint32_t section = 0;
        std::memcpy(&section, scen.data(), 4);
        uint32_t sm = 0, cfg = 0;
        if (Memory::TryRead32(kSectionManagerPtr, sm) && sm != 0) {
            {   // TEMP (2026-12-18, "communication with the controller has been interrupted" on the guest): both lists, word by word
                const uint8_t* own = Memory::GetPointer(sm + kRegisteredPads, kRegisteredPadsSize);
                std::string a, b;
                char w[12];
                for (uint32_t i = 0; i + 4 <= kRegisteredPadsSize; i += 4) {
                    std::snprintf(w, sizeof(w), "%02x%02x%02x%02x ", own[i], own[i + 1], own[i + 2], own[i + 3]); a += w;
                    std::snprintf(w, sizeof(w), "%02x%02x%02x%02x ", scen[4 + i], scen[5 + i], scen[6 + i], scen[7 + i]); b += w;
                }
                LogShared("controllers, this phone's: %s", a.c_str());
                LogShared("controllers, the host's:   %s", b.c_str());
            }
            // the host's list word by word, except the words that point into the game's memory: each player's entry starts with a
            // pointer to that player's controller object on the host's own heap (0x9025afb4 there, 0x90364754 on the guest, 2026-12-20).
            // Copied over, player 2's pointed at nothing on the guest, and its game said communication with the controller was
            // interrupted. Those keep this phone's own pointers; the controller ids (0x113 player 1, 0x213 player 2) come from the host
            uint8_t* own = Memory::GetPointer(sm + kRegisteredPads, kRegisteredPadsSize);
            for (uint32_t i = 0; i + 4 <= kRegisteredPadsSize; i += 4) {
                const uint32_t theirs = (uint32_t(scen[4 + i]) << 24) | (uint32_t(scen[5 + i]) << 16) | (uint32_t(scen[6 + i]) << 8) | uint32_t(scen[7 + i]);
                if (theirs >= 0x80000000u && theirs < 0x94000000u) continue;
                std::memcpy(own + i, scen.data() + 4 + i, 4);
            }
            if (kRegisteredPadsSize % 4) std::memcpy(own + kRegisteredPadsSize / 4 * 4, scen.data() + 4 + kRegisteredPadsSize / 4 * 4, kRegisteredPadsSize % 4);
        }
        if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) {
            uint8_t* menu = Memory::GetPointer(cfg + kMenuScenario, kScenarioSize);
            uint32_t ghost = 0;
            std::memcpy(&ghost, menu + kScenarioGhostBuffer, 4);
            std::memcpy(menu, scen.data() + 4 + kRegisteredPadsSize, kScenarioSize);
            std::memcpy(menu + kScenarioGhostBuffer, &ghost, 4);
        }
        LogShared("race %u from the host: section %02x, seat %d races as player %d of %d", epoch, section, g.seat + 1, g.me + 1, g.players);
        BindGuestControllers(ctx);
        {   uint32_t cfg = 0; if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) OwnScreenScenario(cfg + kMenuScenario, "race from the host"); }
        if (g.ownScreen && OnePlayerSection(section) != section) { LogShared("own screen: section %02x instead of %02x", OnePlayerSection(section), section); section = OnePlayerSection(section); }
        if (section >= 0x19 && section <= 0x1D) {          // (linkSharedIntro: the host's course intro: played here too, the race comes after)
            SetNextSection(ctx, section);
            g.inHostIntro = true;
            g.introEpoch = epoch;
            LogShared("the host's course intro (section %02x): playing it here too", section);
        } else {
            uint32_t smNow = 0;
            const bool there = CurrentSection() == section || (Memory::TryRead32(kSectionManagerPtr, smNow) && smNow != 0 && Memory::Read32(smNow + kSectionNext) == section);
            // (linkNextRaceMeet) still in the finished race (its results) while the host has gone on: it goes on to the next race too
            uint32_t raceNow = 0, dynNow = 0;
            const bool oldRace = there && g.syncDyn != 0 && Memory::TryRead32(kRaceManagerPtr, raceNow) && raceNow != 0 &&
                                 Memory::TryRead32(raceNow + kRaceDynamicRandom, dynNow) && dynNow == g.syncDyn;
            if (oldRace) { g.waitDyn = dynNow; SetNextSection(ctx, section, false); LogShared("still in the last race: going on to the host's next race"); }
            else if (there) { gHostSectionAt = Clock::now(); LogShared("already going to section %02x", section); }
            else SetNextSection(ctx, section);
            g.inHostIntro = false;
            g.phase = Phase::RaceComing;
        }
    }
    if (g.waitDyn != 0) {          // (linkNextRaceMeet: the last race still up: not met with)
        uint32_t raceNow = 0, dynNow = 0;
        if (Memory::TryRead32(kRaceManagerPtr, raceNow) && raceNow != 0 && Memory::TryRead32(raceNow + kRaceDynamicRandom, dynNow) && dynNow == g.waitDyn) return;
        g.waitDyn = 0;
    }
    if (g.phase == Phase::RaceComing && RacePresent() && InRaceSection()) {          // (linkIntroRaceWait)
        uint32_t cfg = 0;
        if (Memory::TryRead32(kRaceConfigPtr, cfg) && cfg != 0) {
            // (logged: how far this phone's own race settings were from the host's)
            std::vector<uint8_t> hostRace;
            { std::lock_guard<std::mutex> lock(g.mutex); if (g.scen.size() >= 4 + kRegisteredPadsSize + kScenarioSize * 2) hostRace.assign(g.scen.begin() + 4 + kRegisteredPadsSize + kScenarioSize, g.scen.begin() + 4 + kRegisteredPadsSize + kScenarioSize * 2); }
            if (!hostRace.empty()) {
                const uint8_t* mine = Memory::GetPointer(cfg + kRaceScenario, kScenarioSize);
                uint32_t diff = 0;
                std::string where;
                for (uint32_t i = 0; i < kScenarioSize; ++i) if ((i < kScenarioGhostBuffer || i >= kScenarioGhostBuffer + 4) && !(g.ownScreen && (i == 5 || (i >= 0xB64 && i < 0xB68) || (i >= kScenarioPlayers && i < kScenarioPlayers + 12 * kPlayerSize && ((i - kScenarioPlayers) % kPlayerSize == kPlayerScreen || (i - kScenarioPlayers) % kPlayerSize == kPlayerLocal)))) && mine[i] != hostRace[i]) {
                    ++diff;
                    if (diff <= 16) { char w[24]; std::snprintf(w, sizeof(w), " +%03x %02x/%02x", i, mine[i], hostRace[i]); where += w; }
                }
                LogShared("race settings: %u bytes differ from the host's (offset mine/host:%s)", diff, where.c_str());
            }
            AfterInitRace(cfg);
        }
        StartSyncedRace();
    }
}

// RaceConfig::Scenario::initRng (hle/race_seeds.cpp) asks here as each race is set up: the guest's race takes the host's two seeds
// (the race the host sent, +0xB74 / +0xB78), so both phones build the same course objects and computer racers (2026-12-23)
void OwnScreenSetup(CpuContext* ctx, uint32_t scenario) { OwnScreenSetupImpl(ctx, scenario); }
bool OwnScreenOn() { return Active() && g.ownScreen; }
// a line in this phone's log and the other phone's (for the engine's own HLE files)
void Note(const char* fmt, ...) {
    char text[1000];
    va_list ap; va_start(ap, fmt); std::vsnprintf(text, sizeof(text), fmt, ap); va_end(ap);
    LogShared("%s", text);
}

void HostRaceSeeds(uint32_t scenario, uint32_t& seed1, uint32_t& seed2) {
    if (!Active()) return;
    uint32_t cfg = 0;
    Memory::TryRead32(kRaceConfigPtr, cfg);
    // (2026-12-23: no seeds line at all in the first test: every ask is logged now; the game may make them on its menu copy of the
    // race and copy that to the race, so both copies take the host's)
    static int asks = 0;
    const char* which = cfg == 0 ? "?" : scenario == cfg + kRaceScenario ? "race" : scenario == cfg + kMenuScenario ? "menu" : "other";
    if (asks < 40) { ++asks; LogShared("race seeds asked for (%s settings %08x, phase %d): %08x %08x", which, scenario, static_cast<int>(g.phase), seed1, seed2); }
    if (cfg == 0 || (scenario != cfg + kRaceScenario && scenario != cfg + kMenuScenario)) return;
    // own screen: one screen (scenario +5, the screen count) showing this phone's player (the settings' screen players, +0xB64), with
    // both players still local (+6)
    OwnScreenScenario(scenario, "race seeds");
    uint32_t smNow = 0;
    const bool forRace = InRaceSection() || (Memory::TryRead32(kSectionManagerPtr, smNow) && smNow != 0 && InRaceSectionId(Memory::Read32(smNow + kSectionNext)));
    // (linkNextRaceInStep) a next race built while the phones are in step (no race settings from the host come for it): its seeds from
    // what every phone shares (the race's time base, its number and the in-step frame), the same on all of them; the players'
    // controller types as the host's last race had them
    if (g.phase == Phase::Synced && forRace) {
        if (g.restartAskFrame == 0 || g.frame + 1 > g.restartAskFrame + 120) ++g.restarts;          // (a new next race; its other asks count with it)
        g.restartAskFrame = g.frame + 1;
        uint64_t z = g.baseTime ^ (static_cast<uint64_t>(g.epoch) << 40) ^ (static_cast<uint64_t>(g.restarts) << 8) ^ 0x5EEDull;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; z ^= z >> 31;
        const uint32_t mine1 = seed1, mine2 = seed2;
        seed1 = uint32_t(z >> 32); seed2 = uint32_t(z) & 0xFFFFu;
        g.restartSeeds = true;
        if (!g.host) {
            uint8_t d0[12][4]; bool have = false;
            {   std::lock_guard<std::mutex> lock(g.mutex);
                const size_t race = 4 + kRegisteredPadsSize + kScenarioSize;
                if (g.scen.size() >= race + kScenarioSize) { have = true; for (uint32_t i = 0; i < 12; ++i) std::memcpy(d0[i], g.scen.data() + race + kScenarioPlayers + i * kPlayerSize + 0xD0, 4); } }
            if (have) for (const uint32_t sc : {scenario, cfg + kRaceScenario, cfg + kMenuScenario})
                for (uint32_t i = 0; i < 12; ++i) std::memcpy(Memory::GetPointer(sc + kScenarioPlayers + i * kPlayerSize + 0xD0, 4), d0[i], 4);
        }
        LogShared("race seeds (next race %u, in step at frame %u): %08x %08x in place of this phone's %08x %08x", g.restarts, g.frame, seed1, seed2, mine1, mine2);
        return;
    }
    if (g.host) {
        if (g.introSeeds && forRace) {          // (linkIntroSeeds: the seeds sent with the intro)
            LogShared("race seeds: the ones sent with the intro %08x %08x in place of %08x %08x", g.introSeed1, g.introSeed2, seed1, seed2);
            seed1 = g.introSeed1; seed2 = g.introSeed2;
            return;
        }
        LogShared("race seeds (the host's own): %08x %08x", seed1, seed2);
        return;
    }
    const bool fromIntro = g.inHostIntro && forRace && g.appliedEpoch == g.introEpoch;          // (linkIntroSeeds: the guest's race came first)
    // (linkGuestWaitsForRace, 2026-12-26 Grand Prix test: after each race's intro one guest built the next race before the host's settings
    // for it had come, from its own (seeds, the cup's standings): out of step from frame 0, a different guest each race. A guest of a
    // linked session that builds a race with no settings from the host for it waits for them here (15 s at most), inside the game's
    // player set-up, and builds the race from them: the host's settings in place of its own, this phone's screen and counts kept)
    if (forRace && g.phase != Phase::RaceComing && !fromIntro && g.syncEpoch != 0 && g.havePeer.load() && g.seat != kNoSeat) {
        const auto t0 = Clock::now();
        const bool came = WaitFor([] { std::lock_guard<std::mutex> lock(g.mutex); return g.scenComplete && g.epoch != g.syncEpoch && g.epoch != g.appliedEpoch; },
                                  15000, [] { SendHello(); }, 250);
        std::vector<uint8_t> scen;
        if (came) { std::lock_guard<std::mutex> lock(g.mutex); scen = g.scen; if (scen.size() >= kBlobBase + 4) { uint32_t m; std::memcpy(&m, scen.data() + kBlobBase, 4); SetMask(m); } }
        if (came && scen.size() >= 4 + kRegisteredPadsSize + kScenarioSize * 2) {
            const bool raceCopy = scenario == cfg + kRaceScenario;
            uint8_t* mine = Memory::GetPointer(scenario, kScenarioSize);
            uint8_t keep5 = mine[5], keep6 = mine[6], shown[4], screenOf[12], localOf[12]; uint32_t ghost = 0;
            std::memcpy(shown, mine + 0xB64, 4); std::memcpy(&ghost, mine + kScenarioGhostBuffer, 4);
            for (uint32_t i = 0; i < 12; ++i) { screenOf[i] = mine[kScenarioPlayers + i * kPlayerSize + kPlayerScreen]; localOf[i] = mine[kScenarioPlayers + i * kPlayerSize + kPlayerLocal]; }
            std::memcpy(mine, scen.data() + 4 + kRegisteredPadsSize + (raceCopy ? kScenarioSize : 0), kScenarioSize);
            mine[5] = keep5; mine[6] = keep6; std::memcpy(mine + 0xB64, shown, 4); std::memcpy(mine + kScenarioGhostBuffer, &ghost, 4);
            for (uint32_t i = 0; i < 12; ++i) { mine[kScenarioPlayers + i * kPlayerSize + kPlayerScreen] = screenOf[i]; mine[kScenarioPlayers + i * kPlayerSize + kPlayerLocal] = localOf[i]; }
            const uint8_t* hb = scen.data() + 4 + kRegisteredPadsSize + kScenarioSize + 0xB74;
            const uint32_t mine1 = seed1, mine2 = seed2;
            seed1 = (uint32_t(hb[0]) << 24) | (uint32_t(hb[1]) << 16) | (uint32_t(hb[2]) << 8) | hb[3];
            seed2 = (uint32_t(hb[4]) << 24) | (uint32_t(hb[5]) << 16) | (uint32_t(hb[6]) << 8) | hb[7];
            LogShared("this phone's next race was coming before the host's settings: waited %lld ms for them; built from them, seeds %08x %08x in place of %08x %08x",
                      static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()), seed1, seed2, mine1, mine2);
            return;
        }
        LogShared("this phone's next race: the host's settings didn't come in 15 s: its own");
    }
    if (g.phase != Phase::RaceComing && !fromIntro) { Log("race seeds: this phone's own (%08x %08x): no race from the host coming", seed1, seed2); return; }
    uint8_t b[8];
    uint8_t d0[12][4];   // each player's +0xD0 in the host's race (2026-12-23: ffffffff on the Fold, 00000002 on the host, players 1-2)
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        const size_t race = 4 + kRegisteredPadsSize + kScenarioSize, at = race + 0xB74;
        if ((g.appliedEpoch != g.epoch && !fromIntro) || g.scen.size() < at + 8) { Log("race seeds: the host's are not here yet"); return; }
        std::memcpy(b, g.scen.data() + at, 8);
        for (uint32_t i = 0; i < 12; ++i) std::memcpy(d0[i], g.scen.data() + race + kScenarioPlayers + i * kPlayerSize + 0xD0, 4);
    }
    uint32_t fixed = 0;
    for (const uint32_t sc : {scenario, cfg + kRaceScenario, cfg + kMenuScenario})          // (linkNextRaceInStep: both copies; the race's kept its own)
        for (uint32_t i = 0; i < 12; ++i) {
            uint8_t* mine = Memory::GetPointer(sc + kScenarioPlayers + i * kPlayerSize + 0xD0, 4);
            if (std::memcmp(mine, d0[i], 4) != 0) { std::memcpy(mine, d0[i], 4); if (sc == scenario) ++fixed; }
        }
    if (fixed) LogShared("race settings: %u players' +0xD0 set to the host's", fixed);
    const uint32_t mine1 = seed1, mine2 = seed2;
    seed1 = (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3];
    seed2 = (uint32_t(b[4]) << 24) | (uint32_t(b[5]) << 16) | (uint32_t(b[6]) << 8) | b[7];
    LogShared("race seeds: the host's %08x %08x in place of this phone's %08x %08x", seed1, seed2, mine1, mine2);
}

bool FramePads(PADStatus* statuses) {
    if (!Synced()) return false;
    for (uint32_t i = 0; i < PAD_CHANMAX; ++i) statuses[i] = g.framePads[i];
    return true;
}

void MenuPads(PADStatus* statuses) {
    if (!Active() || g.phase == Phase::Synced) return;
    {   // (linkSharedIntro, linkIntroBothWays 00:13) the course intro: a press to skip it on either phone also goes to the other phone, which
        // presses A in its own intro then, so both leave it together (the guest's own presses used to wait for the host: its intro ran
        // on, ended first and started again)
        const uint32_t sec = CurrentSection();
        if (sec >= 0x19 && sec <= 0x1D && (g.host || g.inHostIntro)) {
            static uint16_t was = 0;
            const uint16_t b = statuses[0].err == PAD_ERR_NONE ? statuses[0].button : 0;
            constexpr uint16_t kSkip = PAD_BUTTON_A | PAD_BUTTON_B | PAD_BUTTON_START | PAD_BUTTON_X | PAD_BUTTON_Y;
            if ((b & kSkip) && !(was & kSkip)) { Send(INTRO_SKIP, g.epoch); LogShared("intro skip pressed here: told the other phone"); }
            was = b;
            bool skip; { std::lock_guard<std::mutex> lock(g.mutex); skip = Clock::now() < g.skipUntil; }
            if (skip) {
                statuses[0].button |= PAD_BUTTON_A;
                static auto said = Clock::time_point{};
                if (Clock::now() - said > std::chrono::seconds(2)) { said = Clock::now(); LogShared("the other phone left the intro: A pressed here"); }
            }
        }
    }
    if (!g.host && !InRaceSection()) {
        // (the guest, user 2026-12-23: with no button pressed on this phone before the race, its game never registered player 1 and
        // the race said "Communication with the controller has been interrupted"; one press at the title or menus fixed it. So until
        // player 1 is on this phone's controller list, A is tapped on its controller now and then, as the player would)
        uint32_t sm = 0;
        // (23:50, user: "I don't think you need to auto click the first screen on the connecting devices anymore because the user has
        // to click it": the player picks the license now, which registers player 1. Off: false &&)
        if (false && statuses[0].err == PAD_ERR_NONE && Memory::TryRead32(kSectionManagerPtr, sm) && sm != 0 && Memory::Read32(sm + kRegisteredPads + 0x04) == 0) {
            static uint32_t tick = 0;
            ++tick;
            if (tick % 40 < 3) statuses[0].button |= PAD_BUTTON_A;
            static bool said = false;
            if (!said && tick % 40 == 0) { said = true; LogShared("controllers: player 1 not registered on this phone yet: pressing A for it"); }
        }
    }
    if (!g.host || InRaceSection()) {
        // (the guest: the host's controller list, copied in with the race, has player 2 on chan 1; with nothing there the guest's game
        // said the controller was disconnected and waited, 2026-12-18 on the Fold)
        // a race played alone (no other phone): player 2 is a controller that is there and does nothing, so the race runs (empty, the
        // game stopped at the start asking for player 2's controller, 2026-12-17); a real second controller on this phone still plays
        // (linkMultiPhone: every other phone's player in the race, chans 1..)
        for (int c = 1; c < g.players && c < static_cast<int>(PAD_CHANMAX); ++c)
            if (statuses[c].err != PAD_ERR_NONE) { statuses[c] = PADStatus{}; statuses[c].err = PAD_ERR_NONE; }
        return;
    }
    statuses[1] = statuses[0];  // the host chooses for both players in the menus
}

void NotePads(const PADStatus* statuses) {
    if (!Active() || statuses == nullptr) return;
    static int8_t last[PAD_CHANMAX] = {99, 99, 99, 99};
    static int lines = 0;
    for (uint32_t i = 0; i < PAD_CHANMAX; ++i) {
        if (statuses[i].err == last[i]) continue;
        if (lines < 300) { ++lines; Log("pad chan %u: %s (err %d, phase %d, frame %u, section %02x)", i, statuses[i].err == PAD_ERR_NONE ? "there" : "gone",
                                        static_cast<int>(statuses[i].err), static_cast<int>(g.phase), g.frame, CurrentSection()); }
        last[i] = statuses[i].err;
    }
}

bool LinkTime(uint64_t& timeBase) {
    if (!Synced()) return false;
    timeBase = g.baseTime + static_cast<uint64_t>(g.frame) * kTicksPerFrame;
    return true;
}

void BeforeInitRace(uint32_t raceConfig) {
    if (!Active() || !g.host || raceConfig == 0) return;
    // each guest's own character and vehicle for its player (players 2.. of this phone's race; linkMultiPhone)
    for (int pl = 1; pl < g.players && pl < kMaxRacePhones; ++pl) {
        uint32_t pick;
        { std::lock_guard<std::mutex> lock(g.mutex); const int seat = SeatOfPlayer(g.mask, pl); pick = seat > 0 ? g.peerPick[seat] : 0xFFFFFFFFu; }
        if (pick == 0xFFFFFFFFu) continue;
        const uint32_t at = raceConfig + kMenuScenario + kScenarioPlayers + kPlayerSize * static_cast<uint32_t>(pl);
        if (Memory::Read32(at + kPlayerType) == 0 && (Memory::Read32(at + kPlayerCharacter) != (pick >> 16) || Memory::Read32(at + kPlayerVehicle) != (pick & 0x7FFF))) {
            Memory::Write32(at + kPlayerCharacter, pick >> 16);
            Memory::Write32(at + kPlayerVehicle, pick & 0x7FFF);
            LogShared("player %d races as its own pick: character %u, vehicle %u", pl + 1, pick >> 16, pick & 0x7FFF);
        }
    }
}

void AfterInitRace(uint32_t raceConfig) {
    if (!Active() || raceConfig == 0) return;
    uint8_t* race = Memory::GetPointer(raceConfig + kRaceScenario, kScenarioSize);
    if (g.host) {
        // a new race: its settings (the section it goes to, the controllers, both scenarios) for the guest
        // the race's section (VS / team VS / battle for 1-4 screens, 0x20-0x2B): the one being entered, else the current one
        uint32_t sm = 0, section = 0, cur = 0;
        const auto raceSection = [](uint32_t id) { return id >= 0x1E && id <= 0x2B; };
        if (Memory::TryRead32(kSectionManagerPtr, sm) && sm != 0) {
            const uint32_t next = Memory::Read32(sm + kSectionNext);
            const uint32_t now = Memory::TryRead32(sm + kSectionCurrent, cur) && cur != 0 ? Memory::Read32(cur) : 0;
            section = raceSection(next) ? next : raceSection(now) ? now : next;
            Log("sections: next %08x, current %08x (id %08x)", next, cur, now);  // (the first test read ffffffff: to see where the id is)
        }
        if (!g.raceChosen) ChooseRacePhones();
        std::vector<uint8_t> blob(kBlobBase + 4);
        std::memcpy(blob.data() + kBlobBase, &g.mask, 4);          // (linkMultiPhone: the race's phones)
        std::memcpy(blob.data(), &section, 4);
        if (sm != 0) std::memcpy(blob.data() + 4, Memory::GetPointer(sm + kRegisteredPads, kRegisteredPadsSize), kRegisteredPadsSize);
        std::memcpy(blob.data() + 4 + kRegisteredPadsSize, Memory::GetPointer(raceConfig + kMenuScenario, kScenarioSize), kScenarioSize);
        std::memcpy(blob.data() + 4 + kRegisteredPadsSize + kScenarioSize, race, kScenarioSize);
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            ++g.epoch;
            {   // (linkDropOut: a new race, every phone in it again; one not heard from for 3 s (it crashed or closed) is out from the
                // start, so nobody waits for it at the meeting point; its racer does nothing)
                const auto nowT = Clock::now();
                for (int x = 0; x < kMaxPhones; ++x) g.dropAt[x] = (x > 0 && (g.mask & (1u << x)) && nowT - g.heard[x] > std::chrono::seconds(3)) ? 1 : 0;
            }
            for (auto& b : g.seatBye) b = false;
            for (auto& a : g.scenAcked) a = false;
            for (auto& r : g.peerReady) r = false;
            for (auto& a : g.goAcked) a = false;
            for (auto& rf : g.remoteFrame) for (auto& x : rf) x = 0;
            for (auto& hf : g.peerHashFrame) for (auto& x : hf) x = 0;
            for (auto& x : g.peerNewest) x = 0;
            for (auto& x : g.peerAdvQ) x = 0;
            g.myAdvQ = 0; g.advAvg = 0;
        }
        g.hostScen = std::move(blob);
        g.introPending = false;
        g.introSeeds = false;          // (used by this race's set-up already)
        g.phase = Phase::RaceComing;
        Log("race %u set up: section %02x, %u racers, %d phones (mask %03x)", g.epoch, section, race[4], g.players, g.mask);
        SendScenario();
        return;
    }
    // guest: the race exactly as the host's (whatever this phone's menus said)
    std::vector<uint8_t> scen;
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        if (g.appliedEpoch != g.epoch) return;
        scen = g.scen;
    }
    if (scen.size() < 4 + kRegisteredPadsSize + kScenarioSize * 2) return;
    uint32_t ghost = 0;
    std::memcpy(&ghost, race + kScenarioGhostBuffer, 4);
    uint8_t screens = race[5], localCount = race[6], shown[4], screenOf[12];
    std::memcpy(shown, race + 0xB64, 4);
    uint8_t localOf[12];
    for (uint32_t i = 0; i < 12; ++i) { screenOf[i] = race[kScenarioPlayers + i * kPlayerSize + kPlayerScreen]; localOf[i] = race[kScenarioPlayers + i * kPlayerSize + kPlayerLocal]; }
    std::memcpy(race, scen.data() + 4 + kRegisteredPadsSize + kScenarioSize, kScenarioSize);
    if (g.ownScreen) { race[5] = screens; race[6] = localCount; std::memcpy(race + 0xB64, shown, 4); for (uint32_t i = 0; i < 12; ++i) { race[kScenarioPlayers + i * kPlayerSize + kPlayerScreen] = screenOf[i]; race[kScenarioPlayers + i * kPlayerSize + kPlayerLocal] = localOf[i]; } }          // (this phone's own screen: its own player)
    std::memcpy(race + kScenarioGhostBuffer, &ghost, 4);
    LogShared("race %u: the host's settings in place (%u players)", g.epoch, race[4]);
}

} // namespace ArmLink

// the half of the split screen this phone shows full screen (0 top = player 1, 1 bottom = player 2), -1 when drawing is unchanged:
// a Link race in step, "own view" on (ARMPLAY_LINK_SCREENS=own, the app's default), two screens
extern "C" int ArmPlayLinkViewHalf() {
    using namespace ArmLink;
    if (!ArmLink::Active() || !g.ownView || g.phase != Phase::Synced) return -1;
    uint32_t cfg = 0;
    if (!Memory::TryRead32(kRaceConfigPtr, cfg) || cfg == 0 || Memory::Read8(cfg + kRaceScenario + 5) != 2) return -1;
    return g.me == 0 ? 0 : 1;
}

// (linkFrameBlame) the waits for the other phone since the last call, for vi.cpp's per-second frame file
double ArmPlayLinkTakeWaitMs() { return ArmLink::g_linkWaitMsSecond.exchange(0.0, std::memory_order_relaxed); }
