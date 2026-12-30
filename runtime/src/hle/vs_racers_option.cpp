// mkw100: a "Racers" row on the VS rules page, below "Number of Races", and the same on the battle
// rules page (Pages::BattleSettings, ctor 0x80629184, the same base with its own copies of the
// handlers, string table and layout names "BattleSetting...": 4 radio rows and the round count at
// id 4, so the new row is id 5; its help line is message 3466).
//
// Pages::VSSettings (page 0x73, ctor 0x806284C8) builds 6 controls through CreateControl
// (0x808530B8): 5 radio rows and, for id 5, the race count UpDownControl. Its count lives at
// page +0x3D8. Here the count becomes 7 and id 6 is built like id 5, from the same layout files
// (VSSettingUpDownBase variant "UpDownRaceNum" and its buttons and value text), one row lower
// (rows are 40 units apart: race count at y -60, the new row at -100). The OK button moves down
// to stay clear of it. Nothing from the game is copied: the controls load the game's own files at
// runtime.
//
// Its label is the race count's own message (BMG 3450) swapped for "Racers" while the row loads,
// by answering that one lookup from a runtime string (BMGHolder::GetMsgId 0x805F8C88,
// GetMsgByMsgId 0x805F8CF0, GetFontIndex 0x805F8D2C). Its value uses message 3451, the number
// the race count shows; its help line swaps 3465 the same way. Changes go to LocalVs::SetDesiredCount, the setting F10 > Local VS edits.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "abi_bridge.h"
#include <algorithm>
#include <vector>
#include <functional>
#include <cmath>
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_function_imports.h"
#include "local_vs.h"
#include "hle/cc200.h"
#include "hle/custom_messages.h"
#include "memory.h"
#include "runtime_log.h"

#include <array>
#include <cstring>
#include <cstdio>
#include <atomic>
#include <cstdlib>
#include <cstdint>
#include <string>

namespace {

constexpr uint32_t kVsControlCount = 0x3D8;      // page: internal control count, 6
constexpr uint32_t kVsControlCursor = 0x654;     // page: next control index for AddControl

const uint32_t kOperatorNew = ::GuestRegion::Translate(0x80229DCCu);
const uint32_t kAddControl = ::GuestRegion::Translate(0x8060246Cu);// MenuInteractable: page, index, control, 0
const uint32_t kSprintf = ::GuestRegion::Translate(0x80011938u);// snprintf(buffer, size, format, ...)
const uint32_t kUpDownCtor = ::GuestRegion::Translate(0x8063E960u);
const uint32_t kUpDownLoad = ::GuestRegion::Translate(0x8063EBDCu);
constexpr uint32_t kUpDownSize = 1480;
constexpr uint32_t kUpDownId = 0x20C;            // the page's handlers read the row id here
constexpr uint32_t kUpDownHandlerFields = 0x29C; // copies of the three handler pointers
const uint32_t kTextCtor = ::GuestRegion::Translate(0x806405D0u);
const uint32_t kTextLoad = ::GuestRegion::Translate(0x806406B0u);
constexpr uint32_t kTextSize = 1140;
constexpr uint32_t kTextInner = 0x174;           // the TextControl the UpDown displays through
constexpr uint32_t kTextHandlerField = 0x178;
const uint32_t kTextInfoInit = ::GuestRegion::Translate(0x805CD94Cu);
const uint32_t kSetMessage = ::GuestRegion::Translate(0x8063DDB4u);// LayoutUIControl: control, bmg id, Text::Info*

constexpr uint32_t kLabelBmg = 3450;             // "Number of Races"
constexpr uint32_t kValueBmg = 3451;             // the number in Text::Info intToPass[0]
constexpr uint32_t kRacersValueSlot = 20;        // CustomMessages::LabelBmg slot
constexpr uint32_t kInjectedMsg = 0x7FFF;        // msg index no BMG file reaches
constexpr uint32_t kHelpMsg = 0x7FFE;
constexpr float kRowStep = 20.0f;                // measured: 40 put the row two rows below Races
constexpr float kOkDrop = 12.0f;
constexpr float kOkScaleY = 0.85f;               // with the drop, keeps OK clear of both the row and the help bar

// "Racers" as UTF-16BE in the fixed runtime table span. Its INF entry (font and attributes) is
// the race count label's own: a zeroed entry selected a caps-only font.
constexpr uint32_t kLabelText = ArrayOverflow::kMenuText;
constexpr char kLabel[] = "Racers";
constexpr uint32_t kHelpText = kLabelText + 0x40;
constexpr char kHelp[] = "Set the number of racers.";

// The page the row goes on; the two rules pages differ only in these.
struct RacersPage {
    uint32_t ctor, strings, variants, variantOffset, upDownHandlers, textHandler, rowId, helpBmg;
};
const RacersPage kVsPage{::GuestRegion::Translate(0x806284C8u), ::GuestRegion::Translate(0x808AE874u), ::GuestRegion::Translate(0x808AE7E8u), 128, 0x1E00, 0x1E0C, 6, 3465};
const RacersPage kBattlePage{::GuestRegion::Translate(0x80629184u), ::GuestRegion::Translate(0x808ACE44u), ::GuestRegion::Translate(0x808ACDD8u), 96, 0x1B68, 0x1B74, 5, 3466};
// String offsets in each table (the same names, "VSSetting..." / "BattleSetting...").
struct RacersStrings { uint32_t format, control, base, buttonR, right, buttonL, left, textControl, value, valueName, text, textName; };
constexpr RacersStrings kVsStringsAt{93, 102, 110, 130, 153, 165, 188, 199, 207, 228, 234, 254};
constexpr RacersStrings kBattleStringsAt{105, 114, 122, 146, 173, 185, 212, 223, 231, 256, 262, 286};

uint32_t gHelpBmg = 3465;

bool gLoadingRow = false;     // game thread only: the row's layout is loading
uint32_t gLabelMsg = 0;       // BMG msg index of kLabelBmg, for its INF entry
bool gSettingHelp = false;    // game thread only: the row's help text is being set
uint32_t gHelpMsgIndex = 0;
// The row built on each rules page (VS and battle pages, single and multiplayer sections all exist
// at once): handlers get their page in r3 and look its row up here. Game thread only.
struct RacersRow { uint32_t page, row, text; };
std::array<RacersRow, 8> gRows{};
RacersRow* RowOf(uint32_t page) {
    for (auto& r : gRows) if (r.page == page && page != 0) return &r;
    return nullptr;
}
void ForgetPage(uint32_t page) {
    for (auto& r : gRows) if (r.page == page) r = {};
}
void RememberRow(uint32_t page, uint32_t row, uint32_t text) {
    ForgetPage(page);
    for (auto& r : gRows) if (r.page == 0) { r = {page, row, text}; return; }
    for (size_t i = 1; i < gRows.size(); ++i) gRows[i - 1] = gRows[i];  // full: drop the oldest
    gRows.back() = {page, row, text};
}
bool IsRow(uint32_t page, uint32_t control) { const RacersRow* r = RowOf(page); return r && control == r->row; }
// The handler gets the value's inner TextControl (text +0x17C), so match the whole object.
uint32_t gClassRowText = 0;   // (armplayBigRacesClassRacers) the class page row's value text: the VS handler it borrows sets it here
bool IsRowText(uint32_t page, uint32_t control) {
    if (gClassRowText != 0 && control - gClassRowText < kTextSize) return true;
    const RacersRow* r = RowOf(page); return r && control - r->text < kTextSize;
}

void WriteLabel() {
    for (uint32_t i = 0; i < sizeof kLabel; ++i) Memory::Write16(kLabelText + i * 2, uint8_t(kLabel[i]));
    for (uint32_t i = 0; i < sizeof kHelp; ++i) Memory::Write16(kHelpText + i * 2, uint8_t(kHelp[i]));
}

uint32_t Call(CpuContext* ctx, uint32_t function) {
    InvokeIndirectCpu(function, ctx);
    return ctx->gpr[3];
}

void ShiftY(uint32_t control, float dy) {
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t y = control + 4 + i * 0x18 + 4;
        Memory::WriteFloat32(y, Memory::ReadFloat32(y) + dy);
    }
}

// The arrow buttons and the value text are children (UIControl childrenGroup at +0x68: array at
// +0, count at +0x10) with their own positions, so they move with the row explicitly.
void ShiftTree(uint32_t control, float dy) {
    ShiftY(control, dy);
    const uint32_t children = Memory::Read32(control + 0x68);
    const uint32_t count = Memory::Read32(control + 0x78);
    for (uint32_t i = 0; children != 0 && i < count && i < 8; ++i) {
        const uint32_t child = Memory::Read32(children + i * 4);
        if (child != 0) ShiftTree(child, dy);
    }
}

uint32_t BuildRow(CpuContext* ctx, uint32_t page, const RacersPage& kind, bool handlers = true, float shiftY = -kRowStep) {
    const RacersStrings& at = &kind == &kBattlePage ? kBattleStringsAt : kVsStringsAt;
    const uint32_t strings = kind.strings;
    const CpuContext entry = *ctx;
    const uint32_t sp = entry.gpr[1] - 0x80;
    Memory::Write32(sp, entry.gpr[1]);
    ctx->gpr[1] = sp;
    const CpuContext base = *ctx;

    *ctx = base; ctx->gpr[3] = kUpDownSize; const uint32_t row = Call(ctx, kOperatorNew);
    *ctx = base; ctx->gpr[3] = kTextSize; const uint32_t text = Call(ctx, kOperatorNew);
    if (row == 0 || text == 0) { *ctx = entry; return 0; }
    *ctx = base; ctx->gpr[3] = row; Call(ctx, kUpDownCtor);
    *ctx = base; ctx->gpr[3] = text; Call(ctx, kTextCtor);
    // Set before Load: Load already fires the change handlers with the initial option.
    RememberRow(page, row, text);

    const uint32_t index = Memory::Read32(page + kVsControlCursor);
    Memory::Write32(page + kVsControlCursor, index + 1);
    *ctx = base; ctx->gpr[3] = page; ctx->gpr[4] = index; ctx->gpr[5] = row; ctx->gpr[6] = 0;
    Call(ctx, kAddControl);

    // Variant name "UpDownRaceNum" in the frame's scratch area.
    const uint32_t variant = sp + 0x40;
    *ctx = base; ctx->gpr[3] = variant; ctx->gpr[4] = 16; ctx->gpr[5] = strings + at.format;
    ctx->gpr[6] = Memory::Read32(kind.variants + kind.variantOffset); ctx->cr &= ~(1u << (31 - 6));
    Call(ctx, kSprintf);

    // (armplayBigRacesRacerSteps) the row steps through LocalVs's counts, not every number up to the most
    const uint32_t count = uint32_t(LocalVs::RacerStepCount());
    *ctx = base;
    ctx->gpr[3] = row; ctx->gpr[4] = count; ctx->gpr[5] = uint32_t(LocalVs::RacerStepIndex(LocalVs::DesiredCount()));
    ctx->gpr[6] = strings + at.control; ctx->gpr[7] = strings + at.base; ctx->gpr[8] = variant;
    ctx->gpr[9] = strings + at.buttonR; ctx->gpr[10] = strings + at.right;
    Memory::Write32(sp + 8, strings + at.buttonL); Memory::Write32(sp + 12, strings + at.left);
    Memory::Write32(sp + 16, text + kTextInner); Memory::Write32(sp + 20, 1);
    Memory::Write32(sp + 24, 0); Memory::Write32(sp + 28, 0);
    Memory::Write32(sp + 32, 1); Memory::Write32(sp + 36, 1);
    WriteLabel();
    // (the class page's row, user 2026-12-29 on the phone: wider than the class buttons, the arrows far from the box) the VS page's
    // rows have a wider 16:9 placement; a phone (2:1) plays the 16:9 menus, the PC window (1.6:1) the 4:3 ones, so the row looked
    // right on the PC only. The class row always takes the 4:3 placement (SystemManager's aspect field, read by LoadVariant)
    const uint32_t sysMgr = Memory::Read32(MKW_GADDR(80386000));
    const uint32_t aspectSaved = (!handlers && sysMgr != 0) ? Memory::Read32(sysMgr + 0x58) : 0;
    if (!handlers && sysMgr != 0) Memory::Write32(sysMgr + 0x58, 0);
    gLoadingRow = true;
    Call(ctx, kUpDownLoad);
    gLoadingRow = false;
    for (uint32_t k = 0; handlers && k < 3; ++k) {
        Memory::Write32(row + kUpDownHandlerFields + k * 4, Memory::Read32(page + kind.upDownHandlers + k * 4));
    }
    Memory::Write32(row + kUpDownId, 1);

    *ctx = base;
    ctx->gpr[3] = text; ctx->gpr[4] = strings + at.textControl; ctx->gpr[5] = strings + at.value;
    ctx->gpr[6] = strings + at.valueName; ctx->gpr[7] = strings + at.text; ctx->gpr[8] = strings + at.textName;
    Call(ctx, kTextLoad);
    if (!handlers && sysMgr != 0) Memory::Write32(sysMgr + 0x58, aspectSaved);
    if (handlers) Memory::Write32(text + kTextHandlerField, Memory::Read32(page + kind.textHandler));

    ShiftTree(row, shiftY);
    RT_LOGF("vs-racers", "racers row built: control %08X, %u options, value %d\n", row, count, LocalVs::DesiredCount());
    *ctx = entry;
    return row;
}

// (armplayBigRacesClassRacers) the class row value's two number controls, which the game slides past each other on a change.
// (user 2026-12-30, phone videos: hiding a sliding number let a frame past the right arrow through; blanking it until it arrived
// made the number blink out on every press) Now there's no slide to see: the shown number's text is held where it rests by moving
// its text pane against the slide pane ("text_null", which the game's animation moves; its child panes the animation doesn't
// touch), and the other number is blank. The switch is made in the game's own handler (SetRowValue), before that frame is drawn:
// the new number becomes the shown one (held in place) and the old one is blanked.
struct ClassNum { uint32_t control = 0, textNull = 0; std::vector<std::pair<uint32_t, float>> kids; bool blank = false; bool seen = false; float prevX = 0.0f; bool hasPrev = false; std::vector<std::pair<uint32_t, uint8_t>> alpha; };   // alpha: every pane of the number, its own alpha   // kids: text_null's child panes, their own x; seen: the game's handler wrote its text (SetMessage on it is safe)
std::vector<ClassNum> gClassNums;
int gClassShown = -1;
float gClassRest = 0.0f;
int ClassNumIndex(uint32_t control) { for (size_t i = 0; i < gClassNums.size(); ++i) if (gClassNums[i].control == control) return int(i); return -1; }
// (user 2026-12-30, phone: held still in the middle "it doesn't feel like it's switching") A number's text follows the game's slide
// at a fraction of its distance (ARMPLAY_CLASS_SLIDE_SCALE, 0.22: 239 units becomes 53, inside the box), so the numbers still slide
// past each other and fade as the game does, only inside the box. The game moves the slide pane after this runs and before the
// frame is drawn (phone video: the held number lagged behind by a frame's move), so the pane's next place is guessed from its last
// move.
float ClassSlideScale() {
    static const float f = [] { const char* v = std::getenv("ARMPLAY_CLASS_SLIDE_SCALE"); return v ? float(std::atof(v)) : 1.0f; }();   // (1: the game's own slide, cut at the box's edges, dynamic_aspect.cpp; 0.22 felt wrong, user 2026-12-30)
    return f;
}
void ClassNumHold(int i, bool predict) {
    if (i < 0 || size_t(i) >= gClassNums.size()) return;
    ClassNum& n = gClassNums[size_t(i)];
    if (n.textNull == 0) return;
    const float x = Memory::ReadFloat32(n.textNull + 0x2C);
    float next = x;
    if (predict && n.hasPrev) {
        next = x + (x - n.prevX);
        if ((x - gClassRest) * (next - gClassRest) < 0.0f) next = gClassRest;   // (not past where it rests)
    }
    if (predict) { n.prevX = x; n.hasPrev = true; }
    const float off = -(next - gClassRest) * (1.0f - ClassSlideScale());
    for (const auto& [pane, x0] : n.kids) if (Memory::IsObjectRam(pane)) Memory::WriteFloat32(pane + 0x2C, x0 + off);
}

// infoAt: where the Text::Info goes (0: the stack, as in the VS page's own handler, whose message is done before it returns;
// the class page's row, set outside a handler, keeps its own: armplayBigRacesClassRacers)
void SetRowValue(CpuContext* ctx, uint32_t textControl, uint32_t option, uint32_t infoAt = 0) {
    const CpuContext entry = *ctx;
    const uint32_t sp = entry.gpr[1] - 0x100;
    Memory::Write32(sp, entry.gpr[1]);
    ctx->gpr[1] = sp;
    const uint32_t info = infoAt ? infoAt : sp + 0x10;
    ctx->gpr[3] = info; Call(ctx, kTextInfoInit);
    const int racers = LocalVs::RacerStepValue(int(option));  // (armplayBigRacesRacerSteps)
    Memory::Write32(info, uint32_t(racers));
    // The race count's value message reads "Races: N"; this row says "Racers: N" (a runtime label).
    // (the class page's row: just the number. Its label already says Racers, and unselected the box showed "Racers: 10" for 100,
    // its last digit cut off, PC)
    const bool classRow = gClassRowText != 0 && textControl - gClassRowText < kTextSize;
    const uint32_t value = CustomMessages::LabelBmg(classRow ? 31u : kRacersValueSlot,
                                                    (classRow ? std::string() : std::string("Racers: ")) + std::to_string(racers), kValueBmg);
    if (classRow) { static bool once = false; if (!once) { once = true; RT_LOGF("vs-racers", "class row value: just the number (%d)\n", racers); } }
    uint32_t message = value ? value : kValueBmg;
    if (classRow) {
        const int k = ClassNumIndex(textControl);
        static int said = 0;
        if (said < 30) { ++said; RT_LOGF("vs-racers", "class row value: set %d to %08X (text +%X, number %d of %zu, shown %d)\n", racers, textControl, textControl - gClassRowText, k, gClassNums.size(), gClassShown); }
        if (k >= 0) {
            gClassNums[size_t(k)].seen = true; gClassNums[size_t(k)].blank = false;
            if (gClassShown >= 0 && k != gClassShown) gClassShown = k;   // a change: k is the new number
            ClassNumHold(k, false);
        }
    }
    ctx->gpr[1] = sp; ctx->gpr[3] = textControl; ctx->gpr[4] = message; ctx->gpr[5] = info;
    Call(ctx, kSetMessage);
    *ctx = entry;
}

} // namespace

uint32_t gVsPage = 0;   // (armplayBigRacesClassRacers) the VS rules page last built: its text handler shows the class row's value too
extern "C" void VsSettings_Ctor_806284c8(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    gVsPage = page;
    MKW_GUEST_NEXT(806284C8)(ctx);
    Memory::Write32(page + kVsControlCount, kVsPage.rowId + 1);
    ForgetPage(page);
}

extern "C" void BattleSettings_Ctor_80629184(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(80629184)(ctx);
    Memory::Write32(page + kVsControlCount, kBattlePage.rowId + 1);
    ForgetPage(page);
}
REGISTER_NATIVE_WRAPPER_AS(0x80629184, BattleSettings_Ctor_80629184, "BattleSettings_Ctor_80629184");
REGISTER_NATIVE_WRAPPER_AS(0x806284C8, VsSettings_Ctor_806284c8, "VsSettings_Ctor_806284c8");

// The Class row offers Mirror only when the license's completion bit 52 is set (an inlined
// RKSYS::LicenseCompletion::IsCompleted). With the unlocks setting it is set for the row's build
// and put back after, so nothing reaches the save.
const uint32_t kSaveManager = ::GuestRegion::Translate(0x809BD748u);// SaveDataManager instance (current license +0x36)
constexpr uint32_t kLicenseBase = 0x38, kLicenseSize = 0x93F0, kMirrorWord = 0x9000, kMirrorBit = 1u << 20;

// Sets the Mirror completion bit for its scope (with the unlocks setting) and puts it back after.
struct MirrorUnlockScope {
    uint32_t word = 0, saved = 0;
    MirrorUnlockScope() {
        if (!LocalVs::UnlocksEnabled()) return;
        const uint32_t sdm = Memory::Read32(kSaveManager);
        const int16_t license = sdm ? int16_t(Memory::Read16(sdm + 0x36)) : -1;
        if (license < 0) return;
        word = sdm + kLicenseBase + uint32_t(license) * kLicenseSize + kMirrorWord;
        saved = Memory::Read32(word);
        Memory::Write32(word, saved | kMirrorBit);
    }
    ~MirrorUnlockScope() { if (word) Memory::Write32(word, saved); }
};

extern "C" void VsSettings_CreateControl_808530b8(CpuContext* ctx) {
    if (ctx->gpr[4] != kVsPage.rowId) {
        MirrorUnlockScope unlock;
        MKW_GUEST_NEXT(808530B8)(ctx);
        return;
    }
    ctx->gpr[3] = BuildRow(ctx, ctx->gpr[3], kVsPage);
}

extern "C" void BattleSettings_CreateControl_8083bfe0(CpuContext* ctx) {
    if (ctx->gpr[4] != kBattlePage.rowId) {
        MKW_GUEST_NEXT(8083BFE0)(ctx);
        return;
    }
    ctx->gpr[3] = BuildRow(ctx, ctx->gpr[3], kBattlePage);
}
REGISTER_NATIVE_WRAPPER_AS(0x8083BFE0, BattleSettings_CreateControl_8083bfe0, "BattleSettings_CreateControl_8083bfe0");
REGISTER_NATIVE_WRAPPER_AS(0x808530B8, VsSettings_CreateControl_808530b8, "VsSettings_CreateControl_808530b8");

// The OK button, the page's only external control, moves below the new row.
extern "C" void VsSettings_CreateExternalControl_80853028(CpuContext* ctx) {
    MKW_GUEST_NEXT(80853028)(ctx);
    const uint32_t ok = ctx->gpr[3];
    if (ok == 0) return;
    ShiftY(ok, -kOkDrop);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t scaleY = ok + 4 + i * 0x18 + 0x10;
        Memory::WriteFloat32(scaleY, Memory::ReadFloat32(scaleY) * kOkScaleY);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80853028, VsSettings_CreateExternalControl_80853028, "VsSettings_CreateExternalControl_80853028");

// OnUpDownChange(page, control, hudSlot, option): the race count's handler stores the option in
// the license; the new row's option is the racer count minus one.
extern "C" void VsSettings_OnUpDownChange_80853998(CpuContext* ctx) {
    if (IsRow(ctx->gpr[3], ctx->gpr[4])) {
        LocalVs::SetDesiredCount(LocalVs::RacerStepValue(int(ctx->gpr[6])));  // (armplayBigRacesRacerSteps)
        return;
    }
    MKW_GUEST_NEXT(80853998)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80853998, VsSettings_OnUpDownChange_80853998, "VsSettings_OnUpDownChange_80853998");

// OnTextChange(page, textControl, option): the race count's looks the option up in its own table.
extern "C" void VsSettings_OnTextChange_80853a10(CpuContext* ctx) {
    if (IsRowText(ctx->gpr[3], ctx->gpr[4])) {
        SetRowValue(ctx, ctx->gpr[4], ctx->gpr[5]);
        return;
    }
    MKW_GUEST_NEXT(80853A10)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80853A10, VsSettings_OnTextChange_80853a10, "VsSettings_OnTextChange_80853a10");

// OnUpDownSelect(page, control, hudSlot) sets the help bar to message 3465; for the new row that
// one lookup answers "Set the number of racers.".
extern "C" void VsSettings_OnUpDownSelect_80853988(CpuContext* ctx) {
    gSettingHelp = IsRow(ctx->gpr[3], ctx->gpr[4]);
    gHelpBmg = kVsPage.helpBmg;
    MKW_GUEST_NEXT(80853988)(ctx);
    gSettingHelp = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x80853988, VsSettings_OnUpDownSelect_80853988, "VsSettings_OnUpDownSelect_80853988");

// Menu.bmg 3414 "Mirror" and 3418 "150cc class with mirrored courses." when Mirror is 200cc.
constexpr uint32_t kMirrorBmg = 3414, kMirrorHelpBmg = 3418;
// GP class page (Pages::GPClassSelect::CreateControl: 3006 + button): 3006 "50cc Karts Only",
// 3007 "100cc Bikes Only", 3009 "Mirror Karts and Bikes", 3010/3011 50cc/100cc "Karts and Bikes";
// 3063 the Mirror help; 4322/4327/4330 "The next race is Mirror class!"; Race.bmg 1420 "Mirror".
constexpr uint32_t kGpClass50 = 3006, kGpClass100 = 3007, kGpClassMirror = 3009, kGpMirrorHelp = 3063;
constexpr uint32_t kRaceMirrorBmg = 1420;

// The CPU row (local_vs.cpp PrepareRace turns the choice into Hard CPUs with ai_impossible.cpp's
// tables for Very Hard and Impossible). Labels 3421-3424 Easy, Normal, Hard, Off; help 3425-3428.
//   2-4P (4 options): Normal, Hard, Very Hard, Impossible (each stock label one along).
//   1P (3 buttons; Off exists with 2+ local players only): Hard, Very Hard, Impossible.
constexpr uint32_t kCpuEasyBmg = 3421, kCpuHardBmg = 3423, kCpuOffBmg = 3424;
constexpr uint32_t kCpuEasyHelpBmg = 3425, kCpuHardHelpBmg = 3427, kCpuOffHelpBmg = 3428;

extern "C" void BmgHolder_GetMsgId_805f8c88(CpuContext* ctx) {
    const uint32_t id = ctx->gpr[4];
    const bool help = id >= kCpuEasyHelpBmg && id <= kCpuOffHelpBmg;
    if ((id >= kCpuEasyBmg && id <= kCpuOffBmg) || help) {
        // shown: 0 Normal, 1 Hard, 2 Very Hard, 3 Impossible
        const uint32_t option = id - (help ? kCpuEasyHelpBmg : kCpuEasyBmg);
        const uint32_t shown = LocalVs::SectionLocalPlayers() <= 1 ? option + 1 : option;
        if (shown == 3) {
            ctx->gpr[4] = CustomMessages::LabelBmg(help ? 24 : 23, help ? "CPU players are much faster." : "Impossible", id);
        } else if (shown == 2) {
            ctx->gpr[4] = CustomMessages::LabelBmg(help ? 26 : 25, help ? "CPU players are faster." : "Very Hard", id);
        } else {
            ctx->gpr[4] = (help ? kCpuEasyHelpBmg : kCpuEasyBmg) + shown + 1;  // Normal or Hard
        }
    }
    // GP class page: 50cc and 100cc race with karts and bikes (local_vs.cpp LocalVs_GpClassClick), so
    // their buttons show the game's own "Karts and Bikes" texts (3010, 3011) in place of 3006, 3007.
    if (ctx->gpr[4] == kGpClass50 || ctx->gpr[4] == kGpClass100) ctx->gpr[4] += 4;
    if (Cc200::ReplacesMirror()) {
        switch (ctx->gpr[4]) {
        case kGpClassMirror: ctx->gpr[4] = CustomMessages::LabelBmg(27, "200cc\nKarts and Bikes", kGpClassMirror); break;
        case kGpMirrorHelp:
            ctx->gpr[4] = CustomMessages::LabelBmg(28, "A 200cc Grand Prix (karts and bikes).", kGpMirrorHelp);
            break;
        case 4322: case 4327: case 4330:
            ctx->gpr[4] = CustomMessages::LabelBmg(29, "The next race is 200cc class!", ctx->gpr[4]);
            break;
        case kRaceMirrorBmg: ctx->gpr[4] = CustomMessages::LabelBmg(30, "200cc", kRaceMirrorBmg); break;
        default: break;
        }
    }
    if (Cc200::ReplacesMirror() && (ctx->gpr[4] == kMirrorBmg || ctx->gpr[4] == kMirrorHelpBmg)) {
        const bool help = ctx->gpr[4] == kMirrorHelpBmg;
        ctx->gpr[4] = CustomMessages::LabelBmg(help ? 22 : 21, help ? "200cc class with brake drifting." : "200cc",
                                               help ? kMirrorHelpBmg : kMirrorBmg);
    }
    if (uint32_t custom = ctx->gpr[4], fontBmg = 0; CustomMessages::IsCustom(custom, fontBmg)) {  // custom_messages.h
        ctx->gpr[4] = fontBmg;
        MKW_GUEST_NEXT(805F8C88)(ctx);
        // Not in this holder (-1): say so, and the game asks the next holder (Common.bmg) the same.
        if (ctx->gpr[3] != 0xFFFFFFFFu) ctx->gpr[3] = CustomMessages::Index(custom, ctx->gpr[3]);
        return;
    }
    if (gSettingHelp && ctx->gpr[4] == gHelpBmg) {
        MKW_GUEST_NEXT(805F8C88)(ctx);
        gHelpMsgIndex = ctx->gpr[3];
        ctx->gpr[3] = kHelpMsg;
        return;
    }
    if (gLoadingRow && ctx->gpr[4] == kLabelBmg) {
        MKW_GUEST_NEXT(805F8C88)(ctx);
        gLabelMsg = ctx->gpr[3];
        ctx->gpr[3] = kInjectedMsg;
        return;
    }
    MKW_GUEST_NEXT(805F8C88)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805F8C88, BmgHolder_GetMsgId_805f8c88, "BmgHolder_GetMsgId_805f8c88");

extern "C" void BmgHolder_GetMsgByMsgId_805f8cf0(CpuContext* ctx) {
    if (uint32_t text = 0; CustomMessages::Text(ctx->gpr[4], text)) { ctx->gpr[3] = text; return; }
    if (ctx->gpr[4] == kInjectedMsg || ctx->gpr[4] == kHelpMsg) {
        ctx->gpr[3] = ctx->gpr[4] == kHelpMsg ? kHelpText : kLabelText;
        return;
    }
    MKW_GUEST_NEXT(805F8CF0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805F8CF0, BmgHolder_GetMsgByMsgId_805f8cf0, "BmgHolder_GetMsgByMsgId_805f8cf0");

extern "C" void BmgHolder_GetFontIndex_805f8d2c(CpuContext* ctx) {
    if (uint32_t real = 0; CustomMessages::FontIndex(ctx->gpr[4], real)) ctx->gpr[4] = real;
    if (ctx->gpr[4] == kInjectedMsg) ctx->gpr[4] = gLabelMsg;
    else if (ctx->gpr[4] == kHelpMsg) ctx->gpr[4] = gHelpMsgIndex;
    MKW_GUEST_NEXT(805F8D2C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805F8D2C, BmgHolder_GetFontIndex_805f8d2c, "BmgHolder_GetFontIndex_805f8d2c");

// The battle rules page's handlers, as the VS page's above.
extern "C" void BattleSettings_CreateExternalControl_8083bf50(CpuContext* ctx) {
    MKW_GUEST_NEXT(8083BF50)(ctx);
    const uint32_t ok = ctx->gpr[3];
    if (ok == 0) return;
    ShiftY(ok, -kOkDrop);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t scaleY = ok + 4 + i * 0x18 + 0x10;
        Memory::WriteFloat32(scaleY, Memory::ReadFloat32(scaleY) * kOkScaleY);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8083BF50, BattleSettings_CreateExternalControl_8083bf50, "BattleSettings_CreateExternalControl_8083bf50");

extern "C" void BattleSettings_OnUpDownChange_8083c848(CpuContext* ctx) {
    if (IsRow(ctx->gpr[3], ctx->gpr[4])) {
        LocalVs::SetDesiredCount(LocalVs::RacerStepValue(int(ctx->gpr[6])));  // (armplayBigRacesRacerSteps)
        return;
    }
    MKW_GUEST_NEXT(8083C848)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8083C848, BattleSettings_OnUpDownChange_8083c848, "BattleSettings_OnUpDownChange_8083c848");

extern "C" void BattleSettings_OnTextChange_8083c8c0(CpuContext* ctx) {
    if (IsRowText(ctx->gpr[3], ctx->gpr[4])) {
        SetRowValue(ctx, ctx->gpr[4], ctx->gpr[5]);
        return;
    }
    MKW_GUEST_NEXT(8083C8C0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8083C8C0, BattleSettings_OnTextChange_8083c8c0, "BattleSettings_OnTextChange_8083c8c0");

extern "C" void BattleSettings_OnUpDownSelect_8083c838(CpuContext* ctx) {
    gSettingHelp = IsRow(ctx->gpr[3], ctx->gpr[4]);
    gHelpBmg = kBattlePage.helpBmg;
    MKW_GUEST_NEXT(8083C838)(ctx);
    gSettingHelp = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x8083C838, BattleSettings_OnUpDownSelect_8083c838, "BattleSettings_OnUpDownSelect_8083c838");

// (ArmPlay big races, armplayBigRacesClassRacers, 2026-12-28) the class page (Grand Prix and VS both pick their class there) gets
// a Racers row in place of its 4th button (Mirror, 200cc here): the user's idea, as Grand Prix has no rules page. The page is
// built with 3 class buttons (the game's own layout for Mirror not unlocked: the completion bit cleared while OnInit and
// CreateExternalControl read it) and a second internal control (count at +0x3D8, 1 in the ctor), the VS rules page's Racers row
// (BuildRow, from the VS page's own layout names, which the class page's archive holds too). The row gets no handlers (the
// VS page's are its own members); AfterControlUpdate reads its option (+0x204) every frame instead and sets the count and the
// label. 200cc stays on the VS rules page's class row.
constexpr uint32_t kUpDownOption = 0x204;
// Where things go (layout units, up positive), measured on the PC: the 3 class buttons move up and the row sits under them
// (in the VS layout's place the row lay right on 150cc). ARMPLAY_CLASS_LAYOUT="b0,b1,b2,row" overrides them (tests).
struct ClassLayout { float button[3]; float row; };
const ClassLayout& ClassLayoutNow() {
    static const ClassLayout l = [] {
        ClassLayout v{{7.0f, 16.0f, 24.0f}, -16.0f};
        if (const char* e = std::getenv("ARMPLAY_CLASS_LAYOUT")) std::sscanf(e, "%f,%f,%f,%f", &v.button[0], &v.button[1], &v.button[2], &v.row);
        return v;
    }();
    return l;
}
struct MirrorLockScope {
    uint32_t word = 0, saved = 0;
    MirrorLockScope() {
        const uint32_t sdm = Memory::Read32(kSaveManager);
        const int16_t license = sdm ? int16_t(Memory::Read16(sdm + 0x36)) : -1;
        if (license < 0) return;
        word = sdm + kLicenseBase + uint32_t(license) * kLicenseSize + kMirrorWord;
        saved = Memory::Read32(word);
        Memory::Write32(word, saved & ~kMirrorBit);
    }
    ~MirrorLockScope() { if (word) Memory::Write32(word, saved); }
};
// On everywhere (seen working on the PC 2026-12-28: 3 class buttons, the row under them, its arrows step the count and the Grand
// Prix gets it); ARMPLAY_CLASS_RACERS=0 turns it off.
bool ClassRacersOn() {
    static const bool on = [] { const char* v = std::getenv("ARMPLAY_CLASS_RACERS"); return !v || v[0] != '0'; }();
    return on;
}
struct ClassRow { uint32_t page = 0, row = 0, text = 0, option = ~0u, info = 0; };
// (user 2026-12-29, phone: the row still as wide as before, the arrows still far from the box, though its log showed every change made)
// The row is placed by its 4:3 record, but on a 16:9 screen (the phone) the game places its controls again later from the 16:9 records
// (the PC window plays the 4:3 menus, so the two agree there): where each control of the row was put is kept and put back each frame
struct HeldPlace { uint32_t control; float x, y; };
extern uint32_t g_armplayWatchPanes[160];
extern const char* g_armplayWatchWhat[160];
extern int g_armplayWatchCount;
extern int g_armplayWatchDraws[160];
extern uint32_t g_armplayClipBoxPane, g_armplayClipPanes[48];
extern int g_armplayClipCount;
extern float g_armplayClipBoxX, g_armplayClipBoxHalf;
extern uint32_t g_armplayClipStamp;
std::vector<HeldPlace> gClassPlaces;
void HoldPlace(uint32_t c) { if (c != 0) gClassPlaces.push_back({c, Memory::ReadFloat32(c + 4), Memory::ReadFloat32(c + 8)}); }
// a control's place: 4 records of 0x18 (x at +0, y at +4): 0 and 1 where the layout put it, 2 the slide-in's offset, 3 the sum (PC log)
void KeepPlaces() {
    {   // (for the phone, 2026-12-29: where the row's controls are, now and then: copy 0..3 x of each, and the value's number controls)
        static uint32_t frames = 0; static int said = 0;
        if (said < 12 && (frames++ % 90) == 0 && !gClassPlaces.empty()) {
            ++said;
            std::string line;
            char b[96];
            for (const HeldPlace& h : gClassPlaces) {
                std::snprintf(b, sizeof b, " [%08X %.0f/%.0f/%.0f/%.0f y%.0f]", h.control, Memory::ReadFloat32(h.control + 4), Memory::ReadFloat32(h.control + 4 + 0x18),
                              Memory::ReadFloat32(h.control + 4 + 0x30), Memory::ReadFloat32(h.control + 4 + 0x48), Memory::ReadFloat32(h.control + 8));
                line += b;
                const uint32_t ch = Memory::Read32(h.control + 0x68), n = Memory::Read32(h.control + 0x78);
                for (uint32_t i = 0; ch != 0 && i < n && i < 4; ++i) {
                    const uint32_t c = Memory::Read32(ch + i * 4);
                    if (c == 0) continue;
                    std::snprintf(b, sizeof b, " (%08X %.0f/%.0f/%.0f/%.0f v%u)", c, Memory::ReadFloat32(c + 4), Memory::ReadFloat32(c + 4 + 0x18),
                                  Memory::ReadFloat32(c + 4 + 0x30), Memory::ReadFloat32(c + 4 + 0x48),
                                  Memory::IsObjectRam(Memory::Read32(c + 0xA8 + 0x14)) ? unsigned(Memory::Read8(Memory::Read32(c + 0xA8 + 0x14) + 0xBB) & 1) : 9u);
                    line += b;
                }
            }
            RT_LOGF("vs-racers", "class row places:%s\n", line.c_str());
        }
    }
    for (const HeldPlace& h : gClassPlaces) {
        const float dx = h.x - Memory::ReadFloat32(h.control + 4), dy = h.y - Memory::ReadFloat32(h.control + 8);
        if (std::fabs(dx) < 0.01f && std::fabs(dy) < 0.01f) continue;
        for (uint32_t k = 0; k < 2; ++k) {   // (records 0 and 1: the place; record 2 is the slide-in's offset, record 3 their sum, each frame)
            Memory::WriteFloat32(h.control + 4 + k * 0x18, Memory::ReadFloat32(h.control + 4 + k * 0x18) + dx);
            Memory::WriteFloat32(h.control + 8 + k * 0x18, Memory::ReadFloat32(h.control + 8 + k * 0x18) + dy);
        }
        static int said = 0;
        if (said < 8) { ++said; RT_LOGF("vs-racers", "class row: control %08X placed again, moved %+.0f,%+.0f back\n", h.control, dx, dy); }
    }
}
// nw4r::lyt::Pane: children list at +0x10 (count, then the node at +0x14), a child's link at +0x4, translate +0x2C, size +0x4C,
// flags +0xBB (bit 0 visible), name +0xBC. A LayoutUIControl's Layout at +0xA8, its root pane at +0xBC.
std::string PaneName(uint32_t pane) {
    std::string n;
    for (uint32_t i = 0; i < 16; ++i) { const char c = char(Memory::Read8(pane + 0xBC + i)); if (!c) break; n += c; }
    return n;
}
template <typename F> void ForEachPane(uint32_t pane, int depth, F&& f) {
    if (!Memory::IsObjectRam(pane) || depth > 12) return;
    f(pane, depth);
    const uint32_t end = pane + 0x14;
    uint32_t n = Memory::Read32(end);
    for (int guard = 0; n != end && Memory::IsObjectRam(n) && guard < 256; ++guard) { ForEachPane(n - 4, depth + 1, f); n = Memory::Read32(n); }
}
void LogPanes(const char* what, uint32_t control) {
    const uint32_t root = Memory::Read32(control + 0xA8 + 0x14);   // (Layout::GetPaneByName reads the root there)
    ForEachPane(root, 0, [&](uint32_t pane, int depth) {
        float t[3], sz[2];
        for (int i = 0; i < 3; ++i) { const uint32_t v = Memory::Read32(pane + 0x2C + i * 4); std::memcpy(&t[i], &v, 4); }
        for (int i = 0; i < 2; ++i) { const uint32_t v = Memory::Read32(pane + 0x4C + i * 4); std::memcpy(&sz[i], &v, 4); }
        RT_LOGF("vs-racers", "%s pane %*s%s at %.0f,%.0f size %.0fx%.0f visible %d\n", what, depth * 2, "", PaneName(pane).c_str(), t[0], t[1],
                sz[0], sz[1], int(Memory::Read8(pane + 0xBB) & 1));
    });
}
ClassRow gClassRow;   // game thread only

extern "C" void GpClassSelect_Ctor_80626950(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(80626950)(ctx);
    if (!ClassRacersOn()) return;
    Memory::Write32(page + kVsControlCount, 2);   // the title, and the Racers row
    if (gClassRow.page == page) gClassRow = {};
}
REGISTER_NATIVE_WRAPPER_AS(0x80626950, GpClassSelect_Ctor_80626950, "GpClassSelect_Ctor_80626950");

extern "C" void GpClassSelect_CreateControl_8083f7b0(CpuContext* ctx) {
    if (ctx->gpr[4] != 1 || !ClassRacersOn()) { MKW_GUEST_NEXT(8083F7B0)(ctx); return; }
    const uint32_t page = ctx->gpr[3];
    const uint32_t row = BuildRow(ctx, page, kVsPage, false, ClassLayoutNow().row);
    ForgetPage(page);   // (its own record: the VS handlers never see it)
    gClassRow = {};
    if (row != 0) {
        gClassRow.page = page; gClassRow.row = row;
        gClassRowText = Memory::Read32(row + 0x214) - kTextInner;
        gClassRow.text = Memory::Read32(row + 0x214) - kTextInner;
        {   // the value's text control moves with the row unless it is one of the row's children (ShiftTree moved those)
            bool child = false;
            const uint32_t children = Memory::Read32(row + 0x68), n = Memory::Read32(row + 0x78);
            for (uint32_t i = 0; children != 0 && i < n && i < 8; ++i) child = child || Memory::Read32(children + i * 4) == gClassRow.text;
            if (!child) ShiftTree(gClassRow.text, ClassLayoutNow().row);
            RT_LOGF("vs-racers", "class row: value text %s\n", child ? "a child of the row" : "moved with the row");
            // the row's bar (shadow, black_base_00, fuchi_pattern, color_down_00, color_down: 800 wide, for the VS page's full-width
            // rows) ran off the right side here (user): every pane under pause_w_null is cut to end at the right arrow, its left
            // edge kept. ARMPLAY_CLASS_BAR_END (units right of pause_w_null) changes where (tests)
            // (2026-12-29: the bar spans the class buttons, 226 layout units each side of the middle: 41 to 543 right of
            // pause_w_null, measured on the PC; ARMPLAY_CLASS_BAR_START / _END for tests)
            static const float barStart = [] { const char* v = std::getenv("ARMPLAY_CLASS_BAR_START"); return v ? float(std::atof(v)) : 41.0f; }();
            static const float barEnd = [] { const char* v = std::getenv("ARMPLAY_CLASS_BAR_END"); return v ? float(std::atof(v)) : 543.0f; }();
            static const float labelShift = [] { const char* v = std::getenv("ARMPLAY_CLASS_LABEL_SHIFT"); return v ? float(std::atof(v)) : 56.0f; }();
            // (a ragged right end, user: the left-based panes, black_base and black_base_00, were moved as if centred. Each pane now keeps
            // its own base position, +0xBA)
            const uint32_t root = Memory::Read32(row + 0xA8 + 0x14);
            auto rf = [](uint32_t a) { const uint32_t v = Memory::Read32(a); float f; std::memcpy(&f, &v, 4); return f; };
            auto wf = [](uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); Memory::Write32(a, v); };
            float refW = 0;
            ForEachPane(root, 0, [&](uint32_t pane, int depth) { if (depth == 3) refW = std::max(refW, rf(pane + 0x4C)); });
            ForEachPane(root, 0, [&](uint32_t pane, int depth) {
                if (depth != 3) return;   // RootPane > pause_w_fade_n > pause_w_null > the bar's panes
                const float x = rf(pane + 0x2C), w = rf(pane + 0x4C);
                if (!(w >= refW * 0.4f)) {   // the label's text panes (120 wide): moved in with the bar's left end
                    wf(pane + 0x2C, x + labelShift);
                    return;
                }
                // the pane's origin is its base position (+0xBA, horizontal = %3: left, centre, right): black_base is left-based, and
                // moving it as if centred pushed it off the left side (PC)
                const uint8_t base = Memory::Read8(pane + 0xBA);
                const float h = (base % 3) * 0.5f;
                // (each to end at barEnd, its left kept. The share cut overshot black_base_00, the bar's right half, which starts at 388:
                // cut by the same share it ended past the others, off to the right side, PC)
                const float left = x - w * h;
                // (and from barStart: the bar as wide as the class buttons, user 2026-12-29)
                const float nl = std::max(left, barStart), nr = std::min(left + w, barEnd);
                if (nl == left && nr == left + w) return;
                const float nw = std::max(0.0f, nr - nl);
                wf(pane + 0x4C, nw);
                wf(pane + 0x2C, nl + nw * h);
                RT_LOGF("vs-racers", "class row: %s %.0f wide (base %u) cut to %.0f\n", PaneName(pane).c_str(), w, unsigned(base), nw);
                // (user: the right end should look like the left) the VS rows' bar fades out to the right (its picture panes' corner
                // colours: top-left, top-right, bottom-left, bottom-right at +0xD8 in nw4r's Picture), so cut short its right end was a
                // see-through fade where the left is solid: the right corners take the left ones' colours. ARMPLAY_CLASS_SOLID=0: as before
                static const bool solid = [] { const char* v = std::getenv("ARMPLAY_CLASS_SOLID"); return !v || v[0] != '0'; }();
                const uint32_t c0 = Memory::Read32(pane + 0xD8), c1 = Memory::Read32(pane + 0xDC), c2 = Memory::Read32(pane + 0xE0), c3 = Memory::Read32(pane + 0xE4);
                RT_LOGF("vs-racers", "class row: %s corners %08X %08X %08X %08X\n", PaneName(pane).c_str(), c0, c1, c2, c3);
                if (solid && PaneName(pane).rfind("text", 0) != 0) { Memory::Write32(pane + 0xDC, c0); Memory::Write32(pane + 0xE4, c2); }
            });
            // the value box's own shading (fukashi_00, 400 wide round the box) also ran off to the right: the same cut, in the value
            // control's units (ARMPLAY_CLASS_VALUE_END, right of its centre)
            static const float valueEnd = [] { const char* v = std::getenv("ARMPLAY_CLASS_VALUE_END"); return v ? float(std::atof(v)) : 210.0f; }();
            ForEachPane(Memory::Read32(gClassRow.text + 0xA8 + 0x14), 0, [&](uint32_t pane, int depth) {
                if (depth != 3) return;
                auto rf = [](uint32_t a) { const uint32_t v = Memory::Read32(a); float f; std::memcpy(&f, &v, 4); return f; };
                auto wf = [](uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); Memory::Write32(a, v); };
                const float x = rf(pane + 0x2C), w = rf(pane + 0x4C);
                const uint8_t base = Memory::Read8(pane + 0xBA);
                const float h = (base % 3) * 0.5f;          // (its base position, as the bar's: left, centre, right)
                const float left = x - w * h, right = left + w;
                if (!(right > valueEnd) || !(w > 0)) return;
                const float nw = std::max(0.0f, valueEnd - left);
                wf(pane + 0x4C, nw);
                wf(pane + 0x2C, left + nw * h);
                RT_LOGF("vs-racers", "class row value: %s at %.0f, %.0f wide (base %u) cut to %.0f, corners %08X %08X %08X %08X\n", PaneName(pane).c_str(), x, w,
                        unsigned(base), nw, Memory::Read32(pane + 0xD8), Memory::Read32(pane + 0xDC), Memory::Read32(pane + 0xE0), Memory::Read32(pane + 0xE4));
            });
        }
        {   // (user: the arrows a bit closer to the number box) each arrow moves toward the value text by ARMPLAY_CLASS_ARROW_IN units
            // (2026-12-29: each arrow's middle this far from the value box's middle: the box is about 91 units each side of it and an
            // arrow 19, so 116 leaves about 6 between them)
            static const float apart = [] { const char* v = std::getenv("ARMPLAY_CLASS_ARROW_APART"); return v ? float(std::atof(v)) : 116.0f; }();
            const uint32_t children = Memory::Read32(row + 0x68), cn = Memory::Read32(row + 0x78);
            const float tx = Memory::ReadFloat32(gClassRow.text + 4);
            for (uint32_t i = 0; children != 0 && i < cn && i < 8; ++i) {
                const uint32_t c = Memory::Read32(children + i * 4);
                if (c == 0 || c == gClassRow.text) continue;
                const float cx = Memory::ReadFloat32(c + 4);
                const float dx = (cx < tx ? tx - apart : tx + apart) - cx;
                for (uint32_t k = 0; k < 4; ++k) Memory::WriteFloat32(c + 4 + k * 0x18, Memory::ReadFloat32(c + 4 + k * 0x18) + dx);
                RT_LOGF("vs-racers", "class row: arrow %u at %.0f (value at %.0f) moved %+.0f\n", i, cx, tx, dx);
                // (user 2026-12-29: the arrow boxes as tall as the number box) the box's frame panes (not the arrow mark itself, chara*,
                // or its shadow_00) taller by ARMPLAY_CLASS_ARROW_TALL (box 37 px against the number box's 62 on the PC)
                static const float tall = [] { const char* v = std::getenv("ARMPLAY_CLASS_ARROW_TALL"); return v ? float(std::atof(v)) : 1.68f; }();
                ForEachPane(Memory::Read32(c + 0xA8 + 0x14), 0, [&](uint32_t pane, int depth) {
                    if (depth != 3) return;
                    const std::string name = PaneName(pane);
                    if (name.rfind("chara", 0) == 0 || name == "shadow_00") return;
                    Memory::WriteFloat32(pane + 0x50, Memory::ReadFloat32(pane + 0x50) * tall);
                });
            }
        }
        {   // (user 2026-12-29, phone: the row wider than the class buttons) the phone plays the 16:9 menus: the game draws each control
            // squeezed to 608/832 of its width about its own place and the picture is stretched back out to the screen, so sizes come
            // out right but places are 832/608 further out than written (drawing log: the arrows and the box drawn at the places
            // written, -49 / 67 / 183, each squeezed to 0.73; the row's bar squeezed about its pause_w_null at -264, so 71 units left of
            // the PC's). On the 16:9 menus: the arrows' and the box's places are written 608/832 as far out, and the row's panes
            // (pause_w_null) moved right so the bar's squeeze is about the middle. ARMPLAY_CLASS_WIDE_K (1: off), _WIDE_DX for tests
            const uint32_t sm = Memory::Read32(MKW_GADDR(80386000));
            static const float k = [] { const char* v = std::getenv("ARMPLAY_CLASS_WIDE_K"); return v ? float(std::atof(v)) : 832.0f / 608.0f; }();
            static const float dx = [] { const char* v = std::getenv("ARMPLAY_CLASS_WIDE_DX"); return v ? float(std::atof(v)) : 73.0f; }();   // (67: the bar 4 drawn units left of the middle still, phone draw log: 73)   // (108 put the bar 45 too far right on the phone, 144 for 108: 67)
            if (sm != 0 && Memory::Read32(sm + 0x58) == 1 && k > 1.001f) {
                const uint32_t ch = Memory::Read32(row + 0x68), n = Memory::Read32(row + 0x78);
                for (uint32_t i = 0; ch != 0 && i < n && i < 8; ++i) {
                    const uint32_t c = Memory::Read32(ch + i * 4);
                    if (c == 0) continue;
                    const float was = Memory::ReadFloat32(c + 4);
                    for (uint32_t r = 0; r < 2; ++r) Memory::WriteFloat32(c + 4 + r * 0x18, Memory::ReadFloat32(c + 4 + r * 0x18) / k);
                    // (the value's two numbers keep the value's place in their record 1 (both said 67 on the phone with the value moved to
                    // 49, so the number was drawn 18 to the right of the box and counted as away, hidden): moved with it)
                    const float by = Memory::ReadFloat32(c + 4) - was;
                    const uint32_t nch = Memory::Read32(c + 0x68), nn = Memory::Read32(c + 0x78);
                    for (uint32_t j = 0; nch != 0 && j < nn && j < 4; ++j) {
                        const uint32_t num = Memory::Read32(nch + j * 4);
                        if (num != 0) Memory::WriteFloat32(num + 4 + 0x18, Memory::ReadFloat32(num + 4 + 0x18) + by);
                    }
                }
                int moved = 0;
                ForEachPane(Memory::Read32(row + 0xA8 + 0x14), 0, [&](uint32_t pane, int depth) {
                    if (depth == 2 && PaneName(pane) == "pause_w_null") { Memory::WriteFloat32(pane + 0x2C, Memory::ReadFloat32(pane + 0x2C) + dx); ++moved; }
                });
                RT_LOGF("vs-racers", "class row: 16:9 menus: arrows and box 1/%.3f as far out, the bar moved %+.0f (%d)\n", k, dx, moved);
            }
        }
        {   // the number is drawn only inside its box (dynamic_aspect.cpp's pane drawing): the box's frame (fuchi_black of the value) and
            // every pane of the value's two number controls
            g_armplayClipBoxPane = 0; g_armplayClipCount = 0; g_armplayClipBoxHalf = 0.0f;
            const uint32_t value = gClassRow.text;
            ForEachPane(Memory::Read32(value + 0xA8 + 0x14), 0, [&](uint32_t pane, int) {
                if (g_armplayClipBoxPane == 0 && PaneName(pane) == "black_base") g_armplayClipBoxPane = pane;   // (the box itself: its frame, fuchi_black, isn't drawn through the pane hook)
            });
            const uint32_t nch = Memory::Read32(value + 0x68), nn = Memory::Read32(value + 0x78);
            for (uint32_t j = 0; nch != 0 && j < nn && j < 4; ++j) {
                const uint32_t num = Memory::Read32(nch + j * 4);
                if (num == 0) continue;
                ForEachPane(Memory::Read32(num + 0xA8 + 0x14), 0, [&](uint32_t pane, int) { if (g_armplayClipCount < 48) g_armplayClipPanes[g_armplayClipCount++] = pane; });
            }
            RT_LOGF("vs-racers", "class row value: drawn only inside its box (%08X, %d number panes)\n", g_armplayClipBoxPane, g_armplayClipCount);
        }
        {   // (diagnostics: where the row's panes are drawn, dynamic_aspect.cpp) every pane of the row and its controls, once each
            g_armplayWatchCount = 0;
            std::function<void(uint32_t, const char*, int)> watch = [&](uint32_t c, const char* what, int depth) {
                if (c == 0 || depth > 2) return;
                ForEachPane(Memory::Read32(c + 0xA8 + 0x14), 0, [&](uint32_t pane, int) {
                    if (g_armplayWatchCount < 160) { g_armplayWatchWhat[g_armplayWatchCount] = what; g_armplayWatchDraws[g_armplayWatchCount] = 0; g_armplayWatchPanes[g_armplayWatchCount++] = pane; }
                });
                const uint32_t ch = Memory::Read32(c + 0x68), n = Memory::Read32(c + 0x78);
                static const char* names[] = {"child0", "child1", "child2", "child3"};
                for (uint32_t i = 0; ch != 0 && i < n && i < 4; ++i) watch(Memory::Read32(ch + i * 4), depth == 0 ? names[i] : "number", depth + 1);
            };
            watch(row, "row", 0);
            RT_LOGF("vs-racers", "class row: watching %d panes' drawing\n", g_armplayWatchCount);
        }
        {   // the places to keep: the row, its children (arrows, value), the value's children (the two numbers)
            gClassPlaces.clear();
            HoldPlace(row);
            const uint32_t children = Memory::Read32(row + 0x68), cn = Memory::Read32(row + 0x78);
            for (uint32_t i = 0; children != 0 && i < cn && i < 8; ++i) HoldPlace(Memory::Read32(children + i * 4));
            bool textChild = false;
            for (uint32_t i = 0; children != 0 && i < cn && i < 8; ++i) textChild = textChild || Memory::Read32(children + i * 4) == gClassRow.text;
            if (!textChild) HoldPlace(gClassRow.text);
        }
        if (std::getenv("ARMPLAY_CLASS_LOG_PANES")) {   // (test) every pane of the row and its child controls
            LogPanes("row", row);
            const uint32_t children = Memory::Read32(row + 0x68), cn = Memory::Read32(row + 0x78);
            for (uint32_t i = 0; children != 0 && i < cn && i < 8; ++i) LogPanes("row child", Memory::Read32(children + i * 4));
        }
        // the label's Text::Info, kept: the message is set after the row's frame is gone (the stack one was read later: crash)
        const CpuContext keep = *ctx;
        ctx->gpr[3] = 0x200; gClassRow.info = Call(ctx, kOperatorNew);
        *ctx = keep; ctx->gpr[3] = row;
        RT_LOGF("vs-racers", "class page %08X: racers row %08X (text %08X)\n", page, row, gClassRow.text);
    }
    ctx->gpr[3] = row;
}
REGISTER_NATIVE_WRAPPER_AS(0x8083F7B0, GpClassSelect_CreateControl_8083f7b0, "GpClassSelect_CreateControl_8083f7b0");

// (test) the class page with its row is on screen: for the autopilot (pad.cpp ARMPLAY_TEST_AUTOPILOT_CLASS)
std::atomic<uint32_t> g_classRowFrames{0};
extern "C" uint32_t ArmPlayClassRowFrames() { return g_classRowFrames.load(std::memory_order_relaxed); }
extern "C" void GpClassSelect_AfterControlUpdate_8083f914(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(8083F914)(ctx);
    if (gClassRow.page != page || gClassRow.row == 0) return;
    g_classRowFrames.fetch_add(1, std::memory_order_relaxed);
    ++g_armplayClipStamp;          // (the number's box clip stays on while this runs)
    KeepPlaces();
    {   // (user 2026-12-29, phone video: on a change the number slid out past the right arrow and the next slid in from past it; the
        // VS rows' slide is longer than this narrower box. 2026-12-30 phone video: hiding sliding numbers by where they are left the
        // box empty for a quarter second and still let single frames through, one at the box's left edge)
        // No slide at all: the value has two number controls (children of the value text); on a change the one that was parked
        // (furthest from where the shown one rests) is the new one. It's put where the shown one rests every frame (its slide pane
        // "text_null" set back after the game's animation moved it) and drawn; the other isn't drawn. Before the first change nothing
        // is moved: the one nearest 0 is shown and where it rests is learned. ARMPLAY_CLASS_SLIDE=1: the game's slide
        static const bool slide = [] { const char* v = std::getenv("ARMPLAY_CLASS_SLIDE"); return v && v[0] == '1'; }();
        // (2026-12-30 phone video, 210aebc: putting the new number in place didn't hold, the game's slide moves it again before it's
        // drawn, and for one frame after a change the new one showed at the far side it slides in from: the game turns its flag and
        // scale back on when it starts the slide. So now: a number is see-through (alpha 0 on all its panes, which the slide doesn't
        // touch) unless it's the shown one AND its slide pane "text_null" has stopped where the shown one rests. The new one appears
        // once it has arrived; nothing is drawn while sliding)
        static uint32_t heldFor = 0;
        if (!slide) {
            if (heldFor != gClassRow.text) {
                heldFor = gClassRow.text; gClassNums.clear(); gClassShown = -1;
                const uint32_t children = Memory::Read32(gClassRow.text + 0x68), n = Memory::Read32(gClassRow.text + 0x78);
                for (uint32_t i = 0; children != 0 && i < n && i < 8; ++i) {
                    const uint32_t c = Memory::Read32(children + i * 4);
                    if (c == 0) continue;
                    ClassNum m; m.control = c;
                    ForEachPane(Memory::Read32(c + 0xA8 + 0x14), 0, [&](uint32_t pane, int) { if (m.textNull == 0 && PaneName(pane) == "text_null") m.textNull = pane; });
                    if (m.textNull != 0) ForEachPane(m.textNull, 0, [&](uint32_t pane, int depth) { if (depth == 1) m.kids.emplace_back(pane, Memory::ReadFloat32(pane + 0x2C)); });
                    ForEachPane(Memory::Read32(c + 0xA8 + 0x14), 0, [&](uint32_t pane, int) { m.alpha.emplace_back(pane, Memory::Read8(pane + 0xB8)); });
                    gClassNums.push_back(m);
                }
                float best = 1e9f;
                for (size_t i = 0; i < gClassNums.size(); ++i) if (gClassNums[i].textNull != 0) {
                    const float x = Memory::ReadFloat32(gClassNums[i].textNull + 0x2C);
                    if (std::fabs(x) < std::fabs(best)) { best = x; gClassShown = int(i); }
                }
                gClassRest = gClassShown >= 0 ? best : 0.0f;
                for (size_t i = 0; i < gClassNums.size(); ++i) {
                    std::string kids;
                    for (const auto& [pane, x0] : gClassNums[i].kids) kids += " " + PaneName(pane) + "@" + std::to_string(int(x0));
                    RT_LOGF("vs-racers", "class row value: number %zu = %08X (text +%X), text_null %.1f, under it:%s\n", i, gClassNums[i].control, gClassNums[i].control - gClassRow.text,
                            gClassNums[i].textNull ? Memory::ReadFloat32(gClassNums[i].textNull + 0x2C) : 0.0f, kids.c_str());
                }
                RT_LOGF("vs-racers", "class row value: %zu number controls, shown %d, rest %.1f\n", gClassNums.size(), gClassShown, gClassRest);
                {   // (user 2026-12-30: the numbers should come in from the box's edge; nothing past it. Cutting the text at the box couldn't be
                    // done: the text isn't drawn through any function hooked here, PC) The slide's own animation is shortened: its keyframes
                    // (the layout animation's hermite keys: frame, value, slope) at +-238.9, where a number is parked off the box, become
                    // +-ARMPLAY_CLASS_SLIDE_TO (64: the text's edge at the box's edge), so the game slides it in from the box's edge itself,
                    // with its own timing and fade. Every such key in memory (the VS page's rows share the animation: their slide is shorter too)
                    static const float slideTo = [] { const char* v = std::getenv("ARMPLAY_CLASS_SLIDE_TO"); return v ? float(std::atof(v)) : 64.0f; }();
                    if (slideTo > 0.0f) {
                        int found = 0, patched = 0;
                        // (2026-12-30 PC: matching 240 everywhere changed 74 keys, most of them other menus' animations. Now only near the
                        // slide's own 238.9 keys: the same animation file, within 4 KB of them)
                        uint32_t nearLo = ~0u, nearHi = 0;
                        const auto scan = [&](uint32_t base, size_t len, bool patch240) {
                            uint8_t* mem = Memory::GetPointer(base, len);
                            if (mem == nullptr) return;
                            const auto rdf = [&](size_t o) { uint32_t v = (uint32_t(mem[o]) << 24) | (uint32_t(mem[o + 1]) << 16) | (uint32_t(mem[o + 2]) << 8) | mem[o + 3]; float f; std::memcpy(&f, &v, 4); return f; };
                            for (size_t o = 4; o + 8 <= len; o += 4) {
                                if (mem[o] != 0x43 && mem[o] != 0xC3) continue;          // (238.9: 436EE666, -238.9: C36EE666, -240: C3700000)
                                const float v = rdf(o);
                                const uint32_t at = uint32_t(base + o);
                                const bool is2389 = std::fabs(std::fabs(v) - 238.9f) <= 0.05f;
                                // (238.9: the slide in from the right and out to it; 240: out to the left and, played back, in from it, PC log;
                                // with only the right one shortened the old number went out to the left at full length, user: "from the right looks bad")
                                const bool is240 = patch240 && std::fabs(std::fabs(v) - 240.0f) <= 0.05f && at + 0x1000u >= nearLo && at <= nearHi + 0x1000u;
                                if (!is2389 && !is240) continue;
                                const float frame = rdf(o - 4), slope = rdf(o + 4);
                                if (!(frame >= 0.0f && frame <= 240.0f && std::fabs(frame - std::round(frame)) < 0.01f) || !std::isfinite(slope) || std::fabs(slope) > 1000.0f) continue;
                                if (!patch240) { nearLo = std::min(nearLo, at); nearHi = std::max(nearHi, at); continue; }
                                ++found;
                                if (found <= 12) RT_LOGF("vs-racers", "class row value: slide key at %08X: frame %.0f value %.1f slope %.2f\n", at, frame, v, slope);
                                const float nv = v < 0.0f ? -slideTo : slideTo;
                                uint32_t bits; std::memcpy(&bits, &nv, 4);
                                mem[o] = uint8_t(bits >> 24); mem[o + 1] = uint8_t(bits >> 16); mem[o + 2] = uint8_t(bits >> 8); mem[o + 3] = uint8_t(bits);
                                const float ns = slope * (slideTo / std::fabs(v));
                                std::memcpy(&bits, &ns, 4);
                                mem[o + 4] = uint8_t(bits >> 24); mem[o + 5] = uint8_t(bits >> 16); mem[o + 6] = uint8_t(bits >> 8); mem[o + 7] = uint8_t(bits);
                                ++patched;
                            }
                        };
                        scan(0x80000000u, 24u * 1024u * 1024u, false);          // first where the slide's own keys are,
                        scan(0x90000000u, 64u * 1024u * 1024u, false);
                        if (nearHi != 0) {                                        // then its keys there (238.9 and 240)
                            const uint32_t lo = (nearLo > 0x1000u ? nearLo - 0x1000u : 0u) & ~3u, hi = nearHi + 0x1000u;
                            scan(lo, hi - lo, true);
                        }
                        RT_LOGF("vs-racers", "class row value: the number slide's keys: %d found, %d now at +-%.0f\n", found, patched, slideTo);
                        // the parked numbers (already at 238.9 from before): put where the shortened slide leaves them
                        for (ClassNum& h : gClassNums) if (h.textNull != 0) { const float x = Memory::ReadFloat32(h.textNull + 0x2C); if (std::fabs(std::fabs(x) - 238.9f) < 0.05f || std::fabs(std::fabs(x) - 240.0f) < 0.05f) Memory::WriteFloat32(h.textNull + 0x2C, x < 0 ? -slideTo : slideTo); }
                    }
                }
                {   // (diagnostics 2026-12-30: the number's text isn't drawn through TextBox_LoadMtx 8007C6B0: which function is its LoadMtx?
                    // the slot where a picture's vtable has Pane_LoadMtx, and the text pane's entry there)
                    uint32_t pic = 0;
                    ForEachPane(Memory::Read32(gClassRow.text + 0xA8 + 0x14), 0, [&](uint32_t pane, int) { if (pic == 0 && PaneName(pane) == "black_base") pic = pane; });
                    const uint32_t paneLoad = ::GuestRegion::Translate(0x80079770u);
                    if (pic != 0 && !gClassNums.empty() && !gClassNums[0].kids.empty()) {
                        const uint32_t pv = Memory::Read32(pic), tv = Memory::Read32(gClassNums[0].kids[1 % gClassNums[0].kids.size()].first);
                        for (uint32_t slot = 0; slot < 40; ++slot) {
                            const uint32_t a = Memory::Read32(pv + slot * 4), b = Memory::Read32(tv + slot * 4);
                            if (a == paneLoad || a != b) RT_LOGF("vs-racers", "class row value: vtable slot %u: picture %08X, text %08X%s\n", slot, a, b, a == paneLoad ? " (Pane_LoadMtx)" : "");
                        }
                    }
                }
            }
            // each frame: the shown one held where it rests, the others on their own place and blank
            for (size_t i = 0; i < gClassNums.size(); ++i) ClassNumHold(int(i), true);
            // (user 2026-12-30, phone: with the short slide both numbers sat side by side in the box mid-change, "looks bad" both ways)
            // Each number fades with its distance from the middle: whole at the middle, gone ARMPLAY_CLASS_FADE (40) units out, so the
            // old one fades away as it slides out and the new one fades in as it slides in from the box's edge; one number seen at a time
            {
                static const float fade = [] { const char* v = std::getenv("ARMPLAY_CLASS_FADE"); return v ? float(std::atof(v)) : 40.0f; }();
                for (ClassNum& h : gClassNums) {
                    if (h.textNull == 0 || fade <= 0.0f) continue;
                    const float d = std::fabs(Memory::ReadFloat32(h.textNull + 0x2C) - gClassRest);
                    const float k = std::max(0.0f, std::min(1.0f, 1.0f - d / fade));
                    for (const auto& [pane, a0] : h.alpha) {
                        if (!Memory::IsObjectRam(pane)) continue;
                        const uint8_t a = uint8_t(std::lround(float(a0) * k));
                        Memory::Write8(pane + 0xB8, a);
                        Memory::Write8(pane + 0xB9, a);          // (the alpha it's drawn with, for this frame)
                    }
                }
            }
            {   // (log: both numbers' slide panes and their alpha while either moves, the first 60 frames)
                static int said = 0; static float l0 = 0.0f, l1 = 0.0f;
                if (gClassNums.size() >= 2 && gClassNums[0].textNull && gClassNums[1].textNull) {
                    const float x0 = Memory::ReadFloat32(gClassNums[0].textNull + 0x2C), x1 = Memory::ReadFloat32(gClassNums[1].textNull + 0x2C);
                    if ((std::fabs(x0 - l0) > 0.25f || std::fabs(x1 - l1) > 0.25f) && said < 60) {
                        ++said;
                        const uint32_t r0 = Memory::Read32(gClassNums[0].control + 0xA8 + 0x14), r1 = Memory::Read32(gClassNums[1].control + 0xA8 + 0x14);
                        RT_LOGF("vs-racers", "class row value: slide: number 0 at %.1f (alpha %u/%u, root x %.1f sx %.2f), number 1 at %.1f (alpha %u/%u, root x %.1f sx %.2f), shown %d\n",
                                x0, Memory::Read8(gClassNums[0].textNull + 0xB8), Memory::Read8(gClassNums[0].textNull + 0xB9), Memory::ReadFloat32(r0 + 0x2C), Memory::ReadFloat32(r0 + 0x44),
                                x1, Memory::Read8(gClassNums[1].textNull + 0xB8), Memory::Read8(gClassNums[1].textNull + 0xB9), Memory::ReadFloat32(r1 + 0x2C), Memory::ReadFloat32(r1 + 0x44), gClassShown);
                    }
                    l0 = x0; l1 = x1;
                }
            }
            {   // (log: the shown one's slide pane while it moves, the first 40 frames of it)
                static int said = 0; static float last = 0.0f;
                if (gClassShown >= 0 && gClassNums[size_t(gClassShown)].textNull != 0) {
                    const float x = Memory::ReadFloat32(gClassNums[size_t(gClassShown)].textNull + 0x2C);
                    if (std::fabs(x - last) > 0.25f && said < 40) { ++said; RT_LOGF("vs-racers", "class row value: number %d slide pane at %.1f, drawn at %.1f\n", gClassShown, x, gClassRest + (x - gClassRest) * ClassSlideScale()); }
                    last = x;
                }
            }
        }
    }
    const uint32_t option = Memory::Read32(gClassRow.row + kUpDownOption);
    if (option == gClassRow.option) return;
    const bool first = gClassRow.option == ~0u;
    gClassRow.option = option;
    if (!first) LocalVs::SetDesiredCount(LocalVs::RacerStepValue(int(option)));
    // the value shows through a text handler only: the VS rules page's (built with the section), which the IsRowText check sends
    // to SetRowValue for this text too; then the row's own change sets the text from now on
    if (Memory::Read32(gClassRow.text + kTextHandlerField) == 0 && gVsPage != 0) {
        const uint32_t handler = Memory::Read32(gVsPage + kVsPage.textHandler);
        if (handler != 0) { Memory::Write32(gClassRow.text + kTextHandlerField, handler); RT_LOGF("vs-racers", "class row: VS text handler %08X\n", handler); }
    }
    if (Memory::Read32(gClassRow.text + kTextHandlerField) != 0) {
        // as the row does on a change: its text's option call (vtable +0x14), which calls the handler with the right control
        const uint32_t iface = gClassRow.text + kTextInner;
        const CpuContext keep = *ctx;
        ctx->gpr[1] = keep.gpr[1] - 0x40; Memory::Write32(ctx->gpr[1], keep.gpr[1]);
        ctx->gpr[3] = iface; ctx->gpr[4] = option;
        Call(ctx, Memory::Read32(Memory::Read32(iface) + 0x14));
        *ctx = keep;
        return;
    }
    static const bool label = [] { const char* v = std::getenv("ARMPLAY_CLASS_RACERS_LABEL"); return !v || v[0] != '0'; }();
    RT_LOGF("vs-racers", "class row option %u (label %d)\n", option, int(label));
    // the label itself (text +0x174 is its interface for the UpDown, not a LayoutUIControl: SetMessage there crashed)
    if (label && gClassRow.info != 0) SetRowValue(ctx, gClassRow.text, option, gClassRow.info);
}
REGISTER_NATIVE_WRAPPER_AS(0x8083F914, GpClassSelect_AfterControlUpdate_8083f914, "GpClassSelect_AfterControlUpdate_8083f914");

// The class page's Mirror button (200cc here) is the Racers row now: built as if Mirror were locked.
extern "C" void GpClassSelect_OnInit_8083f4a8(CpuContext* ctx) {
    if (!ClassRacersOn()) { MirrorUnlockScope unlock; MKW_GUEST_NEXT(8083F4A8)(ctx); return; }
    MirrorLockScope lock;
    MKW_GUEST_NEXT(8083F4A8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8083F4A8, GpClassSelect_OnInit_8083f4a8, "GpClassSelect_OnInit_8083f4a8");

extern "C" void GpClassSelect_CreateExternalControl_8083f580(CpuContext* ctx) {
    if (!ClassRacersOn()) { MirrorUnlockScope unlock; MKW_GUEST_NEXT(8083F580)(ctx); return; }
    const uint32_t index = ctx->gpr[4];
    MirrorLockScope lock;
    MKW_GUEST_NEXT(8083F580)(ctx);
    if (index < 3 && ctx->gpr[3] != 0) ShiftTree(ctx->gpr[3], ClassLayoutNow().button[index]);   // (room for the row under them)
}
REGISTER_NATIVE_WRAPPER_AS(0x8083F580, GpClassSelect_CreateExternalControl_8083f580, "GpClassSelect_CreateExternalControl_8083f580");
