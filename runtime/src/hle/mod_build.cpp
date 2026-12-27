// mkw100: see mod_build.h. Keep the digests in step with projects/mkwii/mkw100/mod-builds.txt.

#include "guest_abi/guest_region.h"          // (armplayBigRacesRegions: MKW100's PAL addresses, translated)
#include "hle/mod_build.h"

#include "guest_abi/rr_versions.h"

#include "memory.h"
#include "recomp_mod_loader.h"
#include "runtime_log.h"

#include <atomic>
#include <cstdint>

namespace {

const uint32_t kKamekCodeSha1 = ::GuestRegion::Translate(0x800017B0u);// 20 bytes, written by the mod loader at boot

struct KnownBuild { ModBuild::Kind kind; uint8_t sha1[20]; const char* name; };
constexpr KnownBuild kKnownBuilds[] = {
    {ModBuild::Kind::ItemFever,
     {0xCC, 0x8A, 0x2C, 0xD8, 0x87, 0x25, 0x79, 0x82, 0x4E, 0x32, 0xBD, 0x11, 0xF5, 0x5D, 0xA6, 0x37, 0xA2, 0x39, 0xC9, 0xC3},
     "Item Fever 1.1.2"},
    {ModBuild::Kind::FormulaKart,
     // The converted image (fkw_to_kamek.py blanks the code it only copies into the game and
     // rewrites bl-over-data, seeds indirect entries, moves ItemAmounts to the shadow window), from
     // FormulaKartWiiP.bin SHA-1 ea5f4b57966ff7366487047ce78edd4def4853d7. fkw_to_kamek.py prints
     // this as "code sha1".
     {0x9F, 0x9A, 0xE3, 0x9A, 0xC1, 0xD2, 0x6A, 0x6F, 0xB6, 0x2E, 0x0C, 0x1F, 0xD6, 0x49, 0x47, 0x4C, 0xCD, 0x72, 0x72, 0xD4},
     "Formula Kart Wii (FormulaKartWiiP.bin)"},
    {ModBuild::Kind::SplitScreen8,
     // MKWii 8P Splitscreen 1.2.0's "Mario Kart Wii" module (payload/mkw/Code.pul, SHA-256 68c01d03...).
     {0xBD, 0x6F, 0x6A, 0x10, 0xA2, 0xC0, 0x7F, 0x3B, 0xD6, 0x0D, 0xE9, 0xCC, 0x03, 0x9A, 0x68, 0x12, 0xB8, 0xB6, 0xB7, 0xFF},
     "MKWii 8P Splitscreen 1.2.0"},
    {ModBuild::Kind::InsaneKart,
     {0x69, 0x8F, 0xAA, 0xE1, 0x02, 0x38, 0xD4, 0xD0, 0x87, 0xFA, 0xA2, 0x38, 0xEA, 0x11, 0xC7, 0x73, 0x66, 0xAC, 0x4A, 0x04},
     "Insane Kart Wii 3.4.1"},
};

// The combined Retro Rewind + Item Fever module carries this marker and its two source digests
// (combine_pul.py writes them; its own digest changes with every change of the combining plan).
constexpr uint32_t kCombinedMarker = 0x818BFF00;  // below Item Fever's code (RR 6.14.3 runs past 0x818AFF00)
constexpr char kCombinedMagic[16] = "MKW100 RR+IF v1";

// Retro Rewind's builds are guest_abi/rr_versions.inc's. A build counts only when it is the one this
// exe was translated from: its addresses (rr_versions.h) are the exe's.
bool IsThisExesRetroRewind(const uint8_t* sha1) {
    const RrVersions::Build build = RrVersions::FromDigest(sha1);
    return build != RrVersions::Build::None && build == RrVersions::Current();
}

bool CombinedFromKnownBuilds() {
    if (!Memory::Contains(kCombinedMarker, 56)) return false;
    for (uint32_t i = 0; i < 16; ++i)
        if (Memory::Read8(kCombinedMarker + i) != uint8_t(kCombinedMagic[i])) return false;
    uint8_t part[2][20];
    for (uint32_t p = 0; p < 2; ++p)
        for (uint32_t i = 0; i < 20; ++i) part[p][i] = Memory::Read8(kCombinedMarker + 16 + p * 20 + i);
    if (!IsThisExesRetroRewind(part[0])) return false;
    for (const KnownBuild& b : kKnownBuilds) {
        if (b.kind != ModBuild::Kind::ItemFever) continue;
        bool same = true;
        for (uint32_t i = 0; i < 20; ++i) same &= part[1][i] == b.sha1[i];
        if (same) return true;
    }
    return false;
}

std::atomic<int> g_kind{-1};  // decided once the digest is present

} // namespace

namespace ModBuild {

Kind Current() {
    if (const int k = g_kind.load(std::memory_order_acquire); k >= 0) return Kind(k);
    if (false) {  // (ArmPlay big races: no Gecko-codes builds yet; MKW100: RecompMod::HasGeckoCodes())
        g_kind.store(int(Kind::GeckoCodes), std::memory_order_release);
        return Kind::GeckoCodes;
    }
    // Settings load (LocalVs::MaxRacers) runs before guest memory is mapped.
    if (!Memory::Contains(kKamekCodeSha1, 20)) return Kind::None;
    uint8_t digest[20];
    bool any = false;
    for (uint32_t i = 0; i < 20; ++i) any |= (digest[i] = Memory::Read8(kKamekCodeSha1 + i)) != 0;
    if (!any) return Kind::None;  // base game, or not loaded yet: decide later
    Kind kind = Kind::Unknown;
    const char* name = nullptr;
    for (const KnownBuild& b : kKnownBuilds) {
        bool same = true;
        for (uint32_t i = 0; i < 20; ++i) same &= digest[i] == b.sha1[i];
        if (same) { kind = b.kind; name = b.name; break; }
    }
    const RrVersions::Build rr = RrVersions::FromDigest(digest);
    if (kind == Kind::Unknown && rr != RrVersions::Build::None) {
        if (IsThisExesRetroRewind(digest)) {
            kind = Kind::RetroRewind;
            name = RrVersions::Name(rr);
        } else {
            RT_LOGF("mod-build", "WARNING: this exe was built for %s, but the Code.pul is %s; rebuild "
                    "MKW100 for it\n", RrVersions::Name(RrVersions::Current()), RrVersions::Name(rr));
        }
    }
    if (kind == Kind::Unknown && CombinedFromKnownBuilds()) {
        kind = Kind::RetroRewindItemFever;
        switch (RrVersions::Current()) {
        case RrVersions::Build::V6143:
            name = "Retro Rewind + Item Fever items (combined from Retro Rewind 6.14.3 and Item Fever 1.1.2)";
            break;
        case RrVersions::Build::V6140:
            name = "Retro Rewind + Item Fever items (combined from Retro Rewind 6.14.0 and Item Fever 1.1.2)";
            break;
        default:
            name = "Retro Rewind + Item Fever items (combined from Retro Rewind 6.13.5 and Item Fever 1.1.2)";
            break;
        }
    }
    if (kind == Kind::Unknown) {
        RT_LOGF("mod-build", "WARNING: this Code.pul is not a build MKW100's pack fixes were measured on "
                "(mod-builds.txt); they are off and races are capped at 12 racers\n");
    } else {
        RT_LOGF("mod-build", "%s: MKW100 pack fixes on\n", name);
    }
    g_kind.store(int(kind), std::memory_order_release);
    return kind;
}

} // namespace ModBuild
