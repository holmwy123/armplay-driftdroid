// ArmPlay big races (armplayBigRacesStubs): what MKW100 features that aren't ported yet give the ported code: off, none, 0.
// (Online play, save states, race recording and the race studio, TV cameras, race moments, Retro Rewind's KO modes, 8-player
// split screen, the access tracer, the write watcher, video captions; karts on several threads and far-pair culling.)
#include "save_state.h"
#include "hle/netplay.h"
#include "hle/race_studio.h"
#include "hle/tv_camera.h"
#include "hle/race_moments.h"
#include "race_recorder.h"
#include "rr_ko_modes.h"
#include "hle/splitscreen8.h"
#include "guest_abi/access_trace.h"
#include "hle/write_watch.h"
#include "video_caption.h"
#include "kart_workers.h"
#include <type_traits>

namespace SaveState::Detail {
void Add(Variable variable) {}
} // namespace SaveState::Detail

namespace SaveState {
KeepPart::KeepPart(const Part & part) {}
void RaceFrame(std::uint32_t raceinfo) {}
void RaceLeft() {}
void TestFrame(std::uint32_t frame, std::uint64_t trajectory) {}
void HandleKey(std::uint32_t scancode, bool down) {}
void DrawHud() {}
} // namespace SaveState

namespace Netplay {
bool ParseArgument(std::string_view arg) { return {}; }
void Validate(int argc, char ** argv) {}
bool Active() { return {}; }
uint32_t RaceSeconds() { return {}; }
uint32_t LocalSlot() { return {}; }
uint32_t LocalRacer() { return {}; }
bool OwnView() { return {}; }
bool IsRemoteHuman(uint32_t racer) { return {}; }
bool RaceSceneRunning() { return {}; }
void FilterPads(PADStatus * statuses) {}
void LetPeersFinish() {}
void PanelHost(uint16_t port, bool thisPcOnly, uint32_t delay, const PanelPlayer & player) {}
void PanelJoin(const std::string & address, const PanelPlayer & player) {}
void PanelSetPlayer(const PanelPlayer & player) {}
void PanelStartRace(const PanelRace & race) {}
void PanelLeave() {}
PanelState PanelSnapshot() { return {}; }
bool PanelOpenRequested() { return {}; }
uint32_t RouteSection(uint32_t id) { return {}; }
bool TakeHeldSceneChange() { return {}; }
bool MenuRace() { return {}; }
void TestWatchFast(CpuContext * ctx, uint32_t raceFrame) {}
bool VrRace() { return {}; }
uint32_t RacerVr(uint32_t racer) { return {}; }
void SetOwnVr(uint32_t vr) {}
uint32_t OwnVr() { return {}; }
uint32_t RoomRace() { return {}; }
bool AutoMenu() { return {}; }
std::vector<std::string> LocalAddresses() { return {}; }
std::string BuildId() { return {}; }
uint64_t BuildHash() { return {}; }
uint64_t PackHash() { return {}; }
std::string PlayerName() { return {}; }
bool WfcMenus() { return {}; }
uint32_t GpRacesSetting() { return {}; }
void SetGpRacesSetting(uint32_t races) {}
uint32_t GpRaces() { return {}; }
void WfcRoomJoin(const std::string & address, const PanelPlayer & player, bool host, bool friendRoom) {}
void WfcWatch(const std::string & address, const std::string & name, bool friendRoom) {}
bool Watching() { return {}; }
bool JoiningCover() { return {}; }
void SetJoiningCover(bool on) {}
void WfcRoomStart(uint32_t course, uint32_t racers, int series, uint32_t battle, bool teams, uint32_t gpRaces) {}
void SetWfcFriendMode(uint32_t mode) {}
uint32_t WfcFriendMode() { return {}; }
bool WfcRoom() { return {}; }
uint32_t WfcRoomMembers() { return {}; }
bool WfcVoteDone() { return {}; }
void WfcFrame(CpuContext * ctx) {}
float ResultsSecondsLeft() { return {}; }
void WfcSectionPages(CpuContext * ctx, uint32_t section) {}
void WfcPageActivated(CpuContext * ctx, uint32_t page) {}
int WfcTestPad() { return {}; }
int WfcTestPadDirection() { return {}; }
void NoteMenuShoulders(bool l, bool r) {}
} // namespace Netplay

namespace RaceStudio {
bool ParseArgument(std::string_view arg) { return {}; }
void DrawPanel() {}
void HandleKey(uint32_t scancode, bool down) {}
void BeforeItems(CpuContext * ctx, uint32_t itemPlayer) {}
void AfterItems(CpuContext * ctx, uint32_t itemPlayer) {}
int LookBack(CpuContext * ctx) { return {}; }
void LookedBack(CpuContext * ctx, int before, bool looks) {}
bool ComputerDrives() { return {}; }
bool NoBumps() { return {}; }
} // namespace RaceStudio

namespace TvCamera {
const char * Name(int view) { return {}; }
int ByWord(std::string_view word) { return {}; }
bool ParseArgument(std::string_view arg) { return {}; }
void Set(int view) {}
int Current() { return {}; }
void RaceFrame(uint32_t raceinfo) {}
bool Place(uint32_t camera) { return {}; }
} // namespace TvCamera

namespace RaceMoments {
void RaceFrame(uint32_t raceinfo) {}
void Add(std::string text) {}
void Lightning() {}
} // namespace RaceMoments

namespace RaceRecorder {
bool Available() { return {}; }
bool Enabled() { return {}; }
void SetEnabled(bool on) {}
void RecordThisRun() {}
std::filesystem::path Folder() { return {}; }
Status CurrentStatus() { return {}; }
void RaceStep(uint32_t raceinfo) {}
bool Recording() { return {}; }
void Moment(std::string_view text) {}
void Caption(const VideoCaption::Text & text) {}
void RaceLeft() {}
void BeforePresent(bool gamePicture) {}
int64_t SoundMicros(int64_t real) { return {}; }
bool SoundFollowsRace() { return {}; }
void Sound(uint32_t address, uint32_t bytes) {}
void Finish() {}
} // namespace RaceRecorder

namespace RrKoModes {
void OnSeriesStandings(CpuContext * ctx, const std::vector<Standing> & standings) {}
uint32_t RoyaleStartingBalloons(CpuContext * ctx) { return {}; }
uint32_t LapKoLaps(CpuContext * ctx) { return {}; }
} // namespace RrKoModes

namespace SplitScreen8 {
uint32_t MenuLocals() { return {}; }
} // namespace SplitScreen8

namespace AccessTrace {
int g_rangeCount{};
uint32_t g_tick{};
void SetRange(uint32_t lo, uint32_t hi) {}
void RefreshObjects() {}
void Record(int range, uint32_t address, uint32_t size, bool isWrite) {}
void Dump() {}
void KartPhase(int phase, uint32_t stackTop) {}
void KartAccess(uint32_t address, uint32_t size, bool isWrite) {}
void KartDump(uint32_t frames, uint32_t karts) {}
} // namespace AccessTrace

namespace WriteWatch {
void RaceFrame(uint32_t raceinfo) {}
void ArmRange(uint32_t guest) {}
void LogHostStack(int depth) {}
void TrapWords(uint32_t guest, uint32_t words, bool on) {}
void SetContext(uint32_t guest) {}
} // namespace WriteWatch

namespace VideoCaption {
void Draw(uint8_t * picture, uint32_t width, uint32_t height, const Text & text) {}
} // namespace VideoCaption

namespace AccessTrace {
uint32_t g_lo[kMaxRanges]{};
uint32_t g_hi[kMaxRanges]{};
[[clang::require_constant_initialization]] thread_local int t_kart = -1;
} // namespace AccessTrace

// (karts on one thread: nothing is left out, and the roulette is the game's own)
const uint8_t* FarPairs_Units(uint32_t) { return nullptr; }
void FarPairs_LeftOut(uint32_t) {}
void FarPairs_NewRace() {}
void KartLoops_Decides(bool) {}

// (kart_workers.h: a kart's scratch kept across a call; one thread, so there is nothing to keep)
namespace KartScratch {
Kept::Kept() {}
Kept::~Kept() {}
} // namespace KartScratch

// (team_ui.cpp: the team colours on result and award rows; teams aren't ported)
#include "hle/teams.h"
namespace Teams {
void TintAwardRow(CpuContext*, uint32_t, uint32_t, bool) {}
void ForgetAwardRows() {}
void TintResultRow(CpuContext*, uint32_t, uint32_t) {}
} // namespace Teams

// (kart_loops.cpp: karts on several threads, not ported: one thread)
namespace KartWorkers {
bool Allowed() { return false; }
void SetAllowed(bool) {}
} // namespace KartWorkers

// (base_product.cpp: the base game is no Retro Rewind build)
extern "C" const uint8_t kMkwRetroRewindBuild = 0;

// (tests and tools MKW100 builds in: star_trace.cpp, test_profiler.cpp, thread_cpu_time.cpp, far_pairs.cpp, kart_lod.cpp,
// hud_speedometer.cpp: off)
namespace StarTrace {
void* PairBegin(uint32_t, uint32_t) { return nullptr; }
void PairEnd(void*) {}
} // namespace StarTrace
void TestProfiler_StartLoad() {}
bool TestProfiler_LoadMode() { return false; }
void TestProfiler_Dump() {}
uint64_t GameThreadCpuNanos() { return 0; }
bool FarPairs_Skip(uint32_t, uint32_t) { return false; }
void KartLod_OnLoadKartArchive(CpuContext*) {}
bool HudSpeedometerNative() { return false; }
