// mkw100: CPU racers in the base game wear character skins from a Retro Rewind or Character
// Expansion folder (base_skins.cpp).
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

struct CpuContext;

namespace BaseSkins {

// The disc folder the chosen skins are registered under, and the host folder holding them; nullopt
// when skins are off, the folder is missing, or this is a mod product (dvd.cpp, at DVDInit).
struct DiscFolder {
    std::filesystem::path host;
    std::string prefix;  // "/mkw100/skins/"
};
std::optional<DiscFolder> ChosenDiscFolder();

// --race-skins=off|rr|cx: this run only, instead of the setting.
bool ParseArgument(std::string_view arg);

// ArchiveMgr::LoadKartArchive and its second-array twin, before the game's code: r4 racer, r5 kart,
// r6 character, r7 colour, r8 detail level. True when this racer gets a skin (it then keeps the
// full-detail archive: the skins have no low-detail set).
bool OnLoadKartArchive(CpuContext* ctx);
// (armplayBigRacesSkinLod) After OnLoadKartArchive gave a skin: whether the skin has a low-detail archive, so the racer may be
// made low detail (kart_lod.cpp) and load "<kart>-<char>-<n>_4.szs".
bool PendingSkinHasLowDetail();

// The "CPU character skins" choice on the VS settings page.
void DrawSetting();

} // namespace BaseSkins

// dvd.cpp: true when the disc index has this path.
bool MKW100_DvdPathExists(const std::string& dvdPath);
