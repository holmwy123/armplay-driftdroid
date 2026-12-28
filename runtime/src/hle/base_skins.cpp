// mkw100: CPU racers in the base game wear character skins from a Retro Rewind or Character
// Expansion folder, so a big field is not just the same 24 looks over and over.
//
// Retro Rewind keeps a race archive per vehicle, character and skin in its Character folder,
// "<kart>-<char>-<n>.szs" next to the disc's Race/Kart/<kart>-<char>.szs, and maps that folder onto
// /Race/Kart. Character Expansion is a bigger set in the same layout. Here the chosen folder
// (VS settings, "CPU character skins"; [local_vs] cpu_skins = "off" / "retro_rewind" /
// "character_expansion") is added to the disc index under /mkw100/skins/ at DVDInit (dvd.cpp), and
// ArchiveMgr::LoadKartArchive (0x80540E3C) and its second-array twin (0x80540F90) load a CPU racer's
// skin instead of the stock archive: both build the path with snprintf (0x80011938, returning to
// 0x80540EF8 / 0x8054104C) as "Race/Kart/<kart><colour>-<char><detail>", which is rewritten to the
// skin. Only the full-detail archive without a team colour has skins, so team battles and split
// screen keep the stock look, and a skinned CPU keeps the full-detail models (kart_lod.cpp).
//
// The folders: [paths] skins_retro_rewind / skins_character_expansion (a Character folder, a
// RetroRewind6 folder or the folder holding it), else the installer's stages next to this one
// (play-rr, play-rr-cx, or a stage named after them such as play-rr-cx-094). No skin files are shipped. Retro Rewind by default (armplayBigRacesSkinTurns; nothing changes without a folder); the choice applies from the next
// start, as the disc index is built once. Base game product only: the mods have their own skins.
//
// Every character's looks (its skins plus the stock look) are shuffled for each series, and the racers
// of one character take them in turn (armplayBigRacesSkinTurns), so no look repeats until a
// character has more racers than looks; a human keeps the stock look, so its CPUs take the skins first.
// Repeated characters also get different vehicles (local_vs.cpp, boot_race.cpp's varied roster).
// The order changes every series and every run (fixed with ARMPLAY_RACE_FIXED_SEEDS=1, and the same on
// every machine of a netplay room). MKW100_TEST_CPU_SKINS=rr / cx / 0 overrides the setting, and so does --race-skins=rr / cx / off for one run
// (boot_race.cpp, scripts/mkw100/start-race.ps1).
//
// Each skin is a file of its own in memory and has only full-detail models, so past 255 racers no more than 255 of them wear
// one, spread evenly over the field.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "hle/base_skins.h"

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "local_vs.h"
extern "C" void GxNotifyGuestRamDmaWrite(uint32_t addr, uint32_t size);  // gx_objects.cpp
#include "netplay.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "runtime_product.h"

#include <imgui.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <iterator>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);

namespace BaseSkins {
namespace {

namespace fs = std::filesystem;

const uint32_t kNameTables = ::GuestRegion::Translate(0x808B3960u);// LoadKartArchive's r29
const uint32_t kCharacterNames = kNameTables + 304;   // const char*[character]: "mr", "bpc", ...
const uint32_t kKartNames = kNameTables + 496;        // const char*[kart < 36]: "sdf_kart", ...
constexpr uint32_t kKarts = 36;
constexpr uint32_t kCharacters = 24;                      // Miis have no skins
constexpr uint32_t kNoColour = 2;
constexpr uint32_t kFullDetail = 0;
const uint32_t kRacedata = ::GuestRegion::Translate(0x809BD728u);// RaceConfig::spInstance
constexpr uint32_t kRacerCount = 0x24;
constexpr uint32_t kPlayerType = 0x38;                    // 1: CPU
constexpr uint32_t kPlayerCharacter = 0x34;
constexpr uint32_t kCpuType = 1;
const uint32_t kPathReturn = ::GuestRegion::Translate(0x80540EF8u);// snprintf in LoadKartArchive
const uint32_t kPathReturn2 = ::GuestRegion::Translate(0x8054104Cu);// and in its twin
constexpr uint32_t kMaxSkin = 100;
constexpr uint32_t kMostSkinnedDefault = 255;
// ARMPLAY_SKINNED_MOST=N: at most N skinned racers (tests of the memory skins take).
uint32_t MostSkinned() {
    static const uint32_t most = [] {
        const char* v = std::getenv("ARMPLAY_SKINNED_MOST");
        const long n = v ? std::strtol(v, nullptr, 10) : 0;
        return n > 0 ? uint32_t(n) : kMostSkinnedDefault;
    }();
    return most;
}
constexpr const char* kDiscPrefix = "/mkw100/skins/";

enum Source : int { kOff = 0, kRetroRewind = 1, kCharacterExpansion = 2 };
constexpr std::array<const char*, 3> kKeys{{"off", "retro_rewind", "character_expansion"}};
constexpr std::array<const char*, 3> kNames{{"Off", "Retro Rewind", "Character Expansion"}};
constexpr std::array<const char*, 3> kStages{{"", "play-rr", "play-rr-cx"}};

int ParseSource(const std::string& value) {
    for (int i = 0; i < int(kKeys.size()); ++i) {
        if (value == kKeys[i]) return i;
    }
    return kOff;
}

int ConfiguredSource() {
    return ParseSource(RuntimeConfigFile::Get().localVsCpuSkins.value_or("retro_rewind"));
}

// The source the disc index was built with: the setting at start, or MKW100_TEST_CPU_SKINS.
int g_thisRun = -1;  // --race-skins
int BootSource() {
    static const int source = [] {
        if (g_thisRun >= 0) return g_thisRun;
        if (const char* v = std::getenv("MKW100_TEST_CPU_SKINS")) {
            const std::string s = v;
            return s == "rr" ? int(kRetroRewind) : s == "cx" ? int(kCharacterExpansion) : int(kOff);
        }
        return ConfiguredSource();
    }();
    return source;
}

std::atomic<int> g_chosen{-1};  // the settings page's choice (BootSource until changed)

// A Character folder: the folder itself, its RetroRewind6/Character or its Character.
fs::path CharacterFolder(const fs::path& base) {
    std::error_code ec;
    for (const fs::path& candidate : {base / "RetroRewind6" / "Character", base / "Character", base}) {
        if (fs::is_directory(candidate, ec) && candidate.filename() == "Character") return candidate;
    }
    return fs::is_directory(base, ec) ? base : fs::path{};
}

fs::path SourceFolder(int source) {
    if (source <= kOff || source >= int(kKeys.size())) return {};
    const auto& config = RuntimeConfigFile::Get();
    const std::optional<std::string>& configured =
        source == kRetroRewind ? config.skinsRetroRewind : config.skinsCharacterExpansion;
    if (configured && !configured->empty()) {
        return CharacterFolder(RuntimeConfigFile::ResolveRelativeToConfig(*configured));
    }
#if defined(__ANDROID__)
    // (armplayBigRacesPhoneSkins, 2026-12-27) on the phone: the converted skins ArmPlay puts in the app's folder (Skins100/Character),
    // never Retro Rewind's own download (its skins aren't converted: other skeletons, no low-detail models)
    if (source == kRetroRewind) return CharacterFolder(RuntimeConfigFile::ApplicationDataDirectory() / "Skins100");
    return {};
#endif
    const auto exe = RuntimeConfigFile::ExecutableDirectory();
    if (!exe) return {};
    // The installer's stage next to this one, or one named after it ("play-rr-cx-094").
    const fs::path stages = exe->parent_path();
    const auto stageFolder = [](const fs::path& stage) {
        const fs::path folder = CharacterFolder(stage);
        return folder.filename() == "Character" ? folder : fs::path{};
    };
    fs::path folder = stageFolder(stages / kStages[source]);
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(stages, fs::directory_options::skip_permission_denied, ec)) {
        if (!folder.empty()) break;
        const std::string name = entry.path().filename().string();
        if (name.rfind(std::string(kStages[source]) + "-", 0) == 0) folder = stageFolder(entry.path());
    }
    return folder;
}

// Skins in a folder ("<kart>-<char>-<n>.szs"), counted once per source for the settings page.
uint32_t CountSkins(int source) {
    static std::mutex mutex;
    static std::map<int, uint32_t> counts;
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = counts.find(source);
    if (found != counts.end()) return found->second;
    uint32_t count = 0;
    const fs::path folder = SourceFolder(source);
    std::error_code ec;
    if (!folder.empty()) {
        for (const auto& entry : fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, ec)) {
            if (entry.path().extension() == ".szs") ++count;
        }
    }
    counts[source] = count;
    return count;
}

bool g_active = false;  // the disc index has the chosen skins

std::string GuestString(uint32_t address, uint32_t max) {
    std::string text;
    if (address < 0x80000000u) return text;
    for (uint32_t i = 0; i < max; ++i) {
        const char c = char(Memory::Read8(address + i));
        if (c == 0) break;
        text.push_back(c);
    }
    return text;
}

bool IsCpu(uint32_t racer) {
    const uint32_t racedata = Memory::Read32(kRacedata);
    return racedata >= 0x80000000u && racer < WideBytes::Read(racedata + kRacerCount) &&
           Memory::Read32(racedata + MKW100_PlayerSlotOffset(racer) + kPlayerType) == kCpuType;
}

// The skins of one vehicle and character, by number.
const std::vector<uint8_t>& SkinsFor(const std::string& kart, const std::string& character) {
    static std::map<std::string, std::vector<uint8_t>> cache;
    const std::string key = kart + "-" + character;
    const auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    std::vector<uint8_t>& skins = cache[key];
    for (uint32_t n = 1; n <= kMaxSkin; ++n) {
        if (MKW100_DvdPathExists(std::string(kDiscPrefix) + key + "-" + std::to_string(n) + ".szs")) {
            skins.push_back(uint8_t(n));
        }
    }
    return skins;
}

uint32_t SeriesSeed() {
    static const uint32_t process = [] {
        const char* fixed = std::getenv("ARMPLAY_RACE_FIXED_SEEDS");
        return (fixed && fixed[0] == '1') ? 0u : uint32_t(std::random_device{}());
    }();
    const uint32_t series = LocalVs::SeriesId() * 0x27D4EB2Fu;
    return Netplay::Active() ? series : process ^ series;
}

// armplayBigRacesSkinTurns: the look of CPU racer `racer` (0: stock). The racers of its character before
// it take the looks before it in the character's shuffled order.
uint8_t LookFor(uint32_t racer, uint32_t character, const std::vector<uint8_t>& skins) {
    const uint32_t racedata = Memory::Read32(kRacedata);
    const uint32_t racers = WideBytes::Read(racedata + kRacerCount);
    uint32_t turn = 0;
    bool human = false;
    for (uint32_t i = 0; i < racers; ++i) {
        const uint32_t slot = racedata + MKW100_PlayerSlotOffset(i);
        if (Memory::Read32(slot + kPlayerCharacter) != character) continue;
        if (Memory::Read32(slot + kPlayerType) != kCpuType) human = true;
        else if (i < racer) ++turn;
    }
    std::vector<uint8_t> looks = skins;
    std::mt19937 random(SeriesSeed() ^ (character + 1) * 0x85EBCA77u);
    std::shuffle(looks.begin(), looks.end(), random);
    // The stock look goes last when a human wears it, else anywhere.
    looks.insert(looks.begin() + (human ? looks.size() : random() % (looks.size() + 1)), uint8_t(0));
    return looks[turn % looks.size()];
}

uint8_t g_pendingSkin = 0;  // the skin the next archive path of this load gets
bool g_pendingLowDetail = false;  // (armplayBigRacesSkinLod) that skin has a low-detail archive (<kart>-<char>-<n>_4.szs)

// armplayBigRacesSkinMapIcons: the skin each racer got at its last archive load (0: stock) and its character, for the minimap
std::array<uint8_t, 256> g_racerSkin{};
std::array<uint8_t, 256> g_racerCharacter{};

// Retro Rewind's minimap icons of its skins (Character/Map/<char>-<n>.tpl: 32x32 RGB5A3, the game's own icons' size and format),
// copied into guest memory once each (the extra RAM's last MiB, Memory::kSkinIconsCachedBase: GX reads textures by physical address,
// and a region of our own at 0xF0800000 had none, so the icons drew as noise; user 2026-12-27): the icon's guest address, or 0
constexpr uint32_t kIconMemory = Memory::kSkinIconsCachedBase, kIconMemorySize = uint32_t(Memory::kSkinIconsSize), kIconBytes = 32 * 32 * 2;
uint32_t SkinMapIcon(uint32_t character, uint8_t skin) {
    static std::map<uint32_t, uint32_t> icons;
    static uint32_t used = 0;
    const uint32_t key = character << 8 | skin;
    if (const auto found = icons.find(key); found != icons.end()) return found->second;
    uint32_t& at = icons[key];
    const std::string name = GuestString(Memory::Read32(kCharacterNames + character * 4), 16);
    const fs::path folder = SourceFolder(BootSource());
    if (name.empty() || folder.empty() || used + kIconBytes > kIconMemorySize) return at = 0;
    std::ifstream file(folder / "Map" / (name + "-" + std::to_string(skin) + ".tpl"), std::ios::binary);
    const std::vector<uint8_t> tpl((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto be32 = [&](size_t o) { return o + 4 <= tpl.size() ? uint32_t(tpl[o]) << 24 | uint32_t(tpl[o + 1]) << 16 | uint32_t(tpl[o + 2]) << 8 | tpl[o + 3] : 0u; };
    const auto be16 = [&](size_t o) { return o + 2 <= tpl.size() ? uint32_t(tpl[o]) << 8 | tpl[o + 1] : 0u; };
    if (tpl.size() < 0x40 || be32(0) != 0x0020AF30u) return at = 0;
    const uint32_t header = be32(be32(8));                               // the first image's header
    if (be16(header) != 32 || be16(header + 2) != 32 || be32(header + 4) != 5) return at = 0;   // 32x32 RGB5A3 only
    const uint32_t data = be32(header + 8);
    if (data + kIconBytes > tpl.size()) return at = 0;
    at = kIconMemory + used;
    used += kIconBytes;
    for (uint32_t i = 0; i < kIconBytes; ++i) Memory::Write8(at + i, tpl[data + i]);
    GxNotifyGuestRamDmaWrite(at, kIconBytes);
    return at;
}

} // namespace
} // namespace BaseSkins

std::optional<BaseSkins::DiscFolder> BaseSkins::ChosenDiscFolder() {
    if (RuntimeProduct::IsRetroRewind()) return std::nullopt;
    const int source = BootSource();
    if (source == kOff) return std::nullopt;
    const fs::path folder = SourceFolder(source);
    if (folder.empty()) {
        RT_LOGF("base-skins", "no %s skins folder found; CPU racers keep the stock look\n", kNames[source]);
        return std::nullopt;
    }
    g_active = true;
    RT_LOGF("base-skins", "CPU racers wear %s skins from %s\n", kNames[source], folder.string().c_str());
    return DiscFolder{folder, kDiscPrefix};
}

bool BaseSkins::ParseArgument(std::string_view arg) {
    constexpr std::string_view kStart = "--race-skins=";
    if (!arg.starts_with(kStart)) return false;
    const std::string_view value = arg.substr(kStart.size());
    if (value != "off" && value != "rr" && value != "cx") throw std::invalid_argument("--race-skins expects off, rr or cx");
    g_thisRun = value == "rr" ? int(kRetroRewind) : value == "cx" ? int(kCharacterExpansion) : int(kOff);
    return true;
}

bool BaseSkins::PendingSkinHasLowDetail() { return g_pendingSkin != 0 && g_pendingLowDetail; }

bool BaseSkins::OnLoadKartArchive(CpuContext* ctx) {
    g_pendingSkin = 0;
    g_pendingLowDetail = false;
    if (ctx->gpr[4] < g_racerSkin.size() && ctx->gpr[8] == kFullDetail) g_racerSkin[ctx->gpr[4]] = 0;
    if (!g_active || ctx->gpr[7] != kNoColour || ctx->gpr[8] != kFullDetail) return false;
    const uint32_t racer = ctx->gpr[4], kart = ctx->gpr[5], character = ctx->gpr[6];
    if (kart >= kKarts || character >= kCharacters || !IsCpu(racer)) return false;
    if (const uint32_t racers = WideBytes::Read(Memory::Read32(kRacedata) + kRacerCount); racers > MostSkinned() + 1) {
        const auto before = [&](uint32_t r) { return uint64_t(r) * MostSkinned() / racers; };
        if (racer == 0 || before(racer) == before(racer - 1)) return false;
    }
    const std::string kartName = GuestString(Memory::Read32(kKartNames + kart * 4), 32);
    const std::string characterName = GuestString(Memory::Read32(kCharacterNames + character * 4), 16);
    if (kartName.empty() || characterName.empty()) return false;
    const std::vector<uint8_t>& skins = SkinsFor(kartName, characterName);
    if (skins.empty()) return false;
    g_pendingSkin = LookFor(racer, character, skins);
    g_pendingLowDetail = g_pendingSkin != 0 &&
        MKW100_DvdPathExists(std::string(kDiscPrefix) + kartName + "-" + characterName + "-" + std::to_string(g_pendingSkin) + "_4.szs");
    if (racer < g_racerSkin.size()) { g_racerSkin[racer] = g_pendingSkin; g_racerCharacter[racer] = uint8_t(character); }
    return g_pendingSkin != 0;
}

// snprintf(buffer, size, format, ...): the archive path of a skinned racer.
extern "C" void BaseSkins_Snprintf_80011938(CpuContext* ctx) {
    const uint32_t from = ctx->lr, buffer = ctx->gpr[3], size = ctx->gpr[4];
    MKW_GUEST_NEXT(80011938)(ctx);
    if (BaseSkins::g_pendingSkin == 0 || (from != BaseSkins::kPathReturn && from != BaseSkins::kPathReturn2)) return;
    const uint8_t skin = BaseSkins::g_pendingSkin;
    BaseSkins::g_pendingSkin = 0;
    std::string path = BaseSkins::GuestString(buffer, size);
    static const std::string kStock = "Race/Kart/";
    if (path.compare(0, kStock.size(), kStock) != 0) return;
    std::string name = path.substr(kStock.size()), extension;
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".szs") == 0) {
        extension = ".szs";
        name.resize(name.size() - 4);
    }
    // (armplayBigRacesSkinLod) the low-detail archive, "<kart>-<char>_4": the skin's is "<kart>-<char>-<n>_4"
    if (name.size() > 2 && name.compare(name.size() - 2, 2, "_4") == 0) {
        name.resize(name.size() - 2);
        extension = "_4" + extension;
    }
    const std::string skinned = std::string(BaseSkins::kDiscPrefix + 1) + name + "-" + std::to_string(skin) + extension;
    if (skinned.size() + 1 > size) return;
    for (size_t i = 0; i < skinned.size(); ++i) Memory::Write8(buffer + uint32_t(i), uint8_t(skinned[i]));
    Memory::Write8(buffer + uint32_t(skinned.size()), 0);
    ctx->gpr[3] = uint32_t(skinned.size());
    static uint32_t logged = 0;
    if (logged++ == 0) RT_LOGF("base-skins", "first skinned CPU: %s -> %s\n", path.c_str(), skinned.c_str());
}
REGISTER_NATIVE_WRAPPER_AS(0x80011938, BaseSkins_Snprintf_80011938, "BaseSkins_Snprintf_80011938");

void BaseSkins::DrawSetting() {
    if (RuntimeProduct::IsRetroRewind()) return;
    if (g_chosen.load() < 0) g_chosen = BootSource();
    int choice = g_chosen.load();
    ImGui::SetNextItemWidth(240);
    if (ImGui::Combo("CPU character skins (needs restart)", &choice, kNames.data(), int(kNames.size()))) {
        g_chosen = choice;
        RuntimeConfigFile::WriteSetting("local_vs", "cpu_skins", RuntimeConfigFile::FormatString(kKeys[choice]));
    }
    if (choice == kOff) {
        ImGui::TextUnformatted("CPUs use the game's 24 looks. Skins come from a Retro Rewind or Character Expansion folder.");
    } else if (const uint32_t count = CountSkins(choice); count == 0) {
        ImGui::Text("No %s folder found: set [paths] %s in Config.toml.", kNames[choice],
                    choice == kRetroRewind ? "skins_retro_rewind" : "skins_character_expansion");
    } else {
        ImGui::Text("%u skin archives. CPUs past 12 with a skin keep full-detail models.", count);
    }
    if (choice != BootSource()) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Close and start the game again: skins load only at start.");
    }
}

// armplayBigRacesSkinMapIcons: LayoutUIControl::SetPaneTexture(this, pane, source pane) (PAL 0x8063E0F0) copies a source pane's
// textures onto a pane. CtrlRace2DMapCharacter::InitSelf (0x807EAECC) uses it for a minimap marker's icon and its two shadows (calls
// returning to 0x807EB18C, 0x807EB19C, 0x807EB1AC), from the character's "cha_NN_name" pane. For a racer wearing a Retro Rewind skin
// with a map icon of its own, the copied texture then points at that icon instead (the same size and format). The marker's racer:
// this +0x1B4. The pane: Layout::FindPaneByName (PAL 0x805E8368) from this +0xA8, as SetPaneTexture finds it; its material
// (vtable +0x68), the material's texture maps (+0x40, 0x1C bytes each, the image first).
extern "C" void BaseSkins_SetPaneTexture_8063e0f0(CpuContext* ctx) {
    const uint32_t from = ctx->lr, control = ctx->gpr[3], paneName = ctx->gpr[4];
    MKW_GUEST_NEXT(8063E0F0)(ctx);
    static const uint32_t sites[] = {MKW_GADDR(807EB18C), MKW_GADDR(807EB19C), MKW_GADDR(807EB1AC)};
    if (!BaseSkins::g_active || (from != sites[0] && from != sites[1] && from != sites[2])) return;
    const uint32_t racer = Memory::Read8(control + 0x1B4);
    const uint8_t skin = BaseSkins::g_racerSkin[racer];
    if (skin == 0) return;
    const uint32_t icon = BaseSkins::SkinMapIcon(BaseSkins::g_racerCharacter[racer], skin);
    if (icon == 0) return;
    const uint32_t r3 = ctx->gpr[3], r4 = ctx->gpr[4], lr = ctx->lr;
    ctx->gpr[3] = control + 0xA8;
    ctx->gpr[4] = paneName;
    InvokeIndirectCpu(MKW_GADDR(805E8368), ctx);
    const uint32_t pane = ctx->gpr[3];
    if (Memory::IsObjectRam(pane)) {
        ctx->gpr[3] = pane;
        InvokeIndirectCpu(Memory::Read32(Memory::Read32(pane) + 0x68), ctx);
        const uint32_t material = ctx->gpr[3];
        const uint32_t maps = Memory::IsObjectRam(material) ? Memory::Read32(material + 0x40) : 0;
        if (Memory::IsObjectRam(maps)) Memory::Write32(maps, icon);
    }
    ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    ctx->lr = lr;
}
REGISTER_NATIVE_WRAPPER_AS(0x8063E0F0, BaseSkins_SetPaneTexture_8063e0f0, "BaseSkins_SetPaneTexture_8063e0f0");
