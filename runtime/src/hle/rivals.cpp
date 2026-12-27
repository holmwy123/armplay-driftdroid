// mkw100: see rivals.h.

#include "hle/rivals.h"

#include "local_vs.h"
#include "runtime_config.h"
#include "runtime_log.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr int kRivalAny = -1;
constexpr uint32_t kRivalKinds = 12;      // in one mix
constexpr uint32_t kRivalShare = 10240;   // the biggest

constexpr std::array<const char*, 24> kRivalCharacters{{"Mario", "Baby Peach", "Waluigi", "Bowser", "Baby Daisy", "Dry Bones", "Baby Mario",
    "Luigi", "Toad", "Donkey Kong", "Yoshi", "Wario", "Baby Luigi", "Toadette", "Koopa Troopa", "Daisy", "Peach", "Birdo", "Diddy Kong",
    "King Boo", "Bowser Jr.", "Dry Bowser", "Funky Kong", "Rosalina"}};
// 0 small, 1 medium, 2 large. A vehicle is for the class its id gives divided by 3 as the rest.
constexpr std::array<int, 24> kRivalClass{{1, 0, 2, 2, 0, 0, 0, 1, 0, 2, 1, 2, 0, 0, 0, 1, 1, 1, 1, 2, 1, 2, 2, 2}};
// The American names, and in brackets the PAL ones where they differ.
constexpr std::array<const char*, 36> kRivalVehicles{{"Standard Kart S", "Standard Kart M", "Standard Kart L", "Booster Seat (Baby Booster)", "Classic Dragster (Nostalgia 1)", "Offroader",
    "Mini Beast (Concerto)", "Wild Wing", "Flame Flyer", "Cheep Charger", "Super Blooper (Turbo Blooper)", "Piranha Prowler",
    "Tiny Titan (Rally Romper)", "Daytripper (Royal Racer)", "Jetsetter (Aero Glider)", "Blue Falcon", "Sprinter (B Dasher Mk. 2)",
    "Honeycoupe (Dragonetti)", "Standard Bike S", "Standard Bike M", "Standard Bike L", "Bullet Bike", "Mach Bike",
    "Flame Runner (Bowser Bike)", "Bit Bike (Nanobike)", "Sugarscoot (Bon Bon)", "Wario Bike", "Quacker", "Zip Zip (Rapide)",
    "Shooting Star (Twinkle Star)", "Magikruiser", "Sneakster (Nitrocycle)", "Spear (Torpedo)", "Jet Bubble (Bubble Bike)",
    "Dolphin Dasher", "Phantom"}};

struct RivalKind { int character = kRivalAny, vehicle = kRivalAny; uint32_t share = 1; };
struct RivalMix { std::vector<RivalKind> kinds; bool together = false; };

bool RivalFits(int character, int vehicle) {
    return character == kRivalAny || vehicle == kRivalAny || kRivalClass[size_t(character)] == vehicle % 3;
}

// Nothing if `text` is no mix.
std::optional<RivalMix> RivalsRead(std::string_view text) {
    RivalMix mix;
    const auto number = [](std::string_view part, int most, int& value) {
        const auto [end, ec] = std::from_chars(part.data(), part.data() + part.size(), value);
        return !part.empty() && ec == std::errc{} && end == part.data() + part.size() && value >= 0 && value <= most;
    };
    while (!text.empty()) {
        const std::string_view one = text.substr(0, text.find(','));
        text.remove_prefix(std::min(text.size(), one.size() + 1));
        if (one == "together") { mix.together = true; continue; }
        const size_t first = one.find(':'), second = first == std::string_view::npos ? first : one.find(':', first + 1);
        if (second == std::string_view::npos) return std::nullopt;
        const std::string_view character = one.substr(0, first), vehicle = one.substr(first + 1, second - first - 1);
        RivalKind kind;
        int share = 0;
        if (character != "any" && !number(character, int(kRivalCharacters.size()) - 1, kind.character)) return std::nullopt;
        if (vehicle != "any" && !number(vehicle, int(kRivalVehicles.size()) - 1, kind.vehicle)) return std::nullopt;
        if (!number(one.substr(second + 1), int(kRivalShare), share) || share == 0 || !RivalFits(kind.character, kind.vehicle)) return std::nullopt;
        kind.share = uint32_t(share);
        if (mix.kinds.size() == kRivalKinds) return std::nullopt;
        mix.kinds.push_back(kind);
    }
    return mix;
}

std::string RivalsWrite(const RivalMix& mix) {
    std::string text;
    const auto id = [](int value) { return value == kRivalAny ? std::string("any") : std::to_string(value); };
    for (const RivalKind& kind : mix.kinds) {
        text += (text.empty() ? "" : ",") + id(kind.character) + ":" + id(kind.vehicle) + ":" + std::to_string(kind.share);
    }
    if (mix.together && !text.empty()) text += ",together";
    return text;
}

RivalMix g_rivalsRun;  // --race-rivals
std::mutex g_rivalsMutex;
RivalMix& RivalsSetting() {  // g_rivalsMutex held
    static RivalMix mix = RivalsRead(RuntimeConfigFile::Get().localVsRivals.value_or("")).value_or(RivalMix{});
    return mix;
}

// How many of `racers` each kind gets: its share, and what rounding leaves over to those it cut the most from.
std::vector<uint32_t> RivalsCount(const RivalMix& mix, uint32_t racers) {
    uint64_t all = 0;
    for (const RivalKind& kind : mix.kinds) all += kind.share;
    std::vector<uint32_t> many(mix.kinds.size(), 0);
    if (all == 0) return many;
    std::vector<std::pair<uint64_t, size_t>> cut;
    uint32_t given = 0;
    for (size_t i = 0; i < many.size(); ++i) {
        const uint64_t exact = uint64_t(mix.kinds[i].share) * racers;
        many[i] = uint32_t(exact / all);
        given += many[i];
        cut.push_back({exact % all, i});
    }
    std::stable_sort(cut.begin(), cut.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t k = 0; given < racers; ++k, ++given) ++many[cut[k % cut.size()].second];
    return many;
}

std::string RivalsName(const RivalKind& kind) {
    if (kind.character == kRivalAny) return kind.vehicle == kRivalAny ? "anybody" : std::string("anybody on ") + kRivalVehicles[size_t(kind.vehicle)];
    return std::string(kRivalCharacters[size_t(kind.character)]) + (kind.vehicle == kRivalAny ? "" : std::string(" on ") + kRivalVehicles[size_t(kind.vehicle)]);
}

std::string RivalsSay(const RivalMix& mix, uint32_t racers) {
    const std::vector<uint32_t> many = RivalsCount(mix, racers);
    std::string text;
    for (size_t i = 0; i < many.size(); ++i) text += (text.empty() ? "" : ", ") + std::to_string(many[i]) + " " + RivalsName(mix.kinds[i]);
    return text;
}

std::vector<Rivals::Pick> RivalsDeal(const RivalMix& mix, uint32_t racers, uint32_t seed) {
    std::vector<Rivals::Pick> picks;
    if (mix.kinds.empty() || racers == 0) return picks;
    const std::vector<uint32_t> many = RivalsCount(mix, racers);
    std::vector<uint32_t> given(many.size(), 0);
    std::vector<std::vector<uint32_t>> who(many.size());  // the characters of each kind, in turn
    std::mt19937 random(seed);
    for (size_t i = 0; i < many.size(); ++i) {
        for (uint32_t c = 0; c < kRivalCharacters.size(); ++c) {
            if ((mix.kinds[i].character == kRivalAny || mix.kinds[i].character == int(c)) && RivalFits(int(c), mix.kinds[i].vehicle)) who[i].push_back(c);
        }
        if (seed != 0) std::shuffle(who[i].begin(), who[i].end(), random);
    }
    const uint32_t shift = seed == 0 ? 0 : random() % 12;
    std::vector<size_t> order;  // the kind of each racer, all over the grid at random
    for (size_t i = 0; i < many.size(); ++i) order.insert(order.end(), many[i], i);
    if (!mix.together) std::shuffle(order.begin(), order.end(), random);
    picks.reserve(racers);
    for (uint32_t k = 0; k < racers; ++k) {
        const size_t kind = order[racers - 1 - k];  // the last slot starts in front
        const uint32_t n = given[kind]++, all = uint32_t(who[kind].size()), character = who[kind][n % all];
        // Every character once, then again on the next vehicle of its class.
        const int vehicle = mix.kinds[kind].vehicle;
        const uint32_t any = uint32_t(kRivalClass[character]) + 3 * ((n * 5 + n / all + shift) % 12);
        picks.push_back({character, vehicle == kRivalAny ? any : uint32_t(vehicle)});
    }
    RT_LOGF("rivals", "%u computer racers: %s%s\n", racers, RivalsSay(mix, racers).c_str(), mix.together && many.size() > 1 ? ", each kind together" : "");
    return picks;
}

} // namespace

bool Rivals::ParseArgument(std::string_view arg) {
    constexpr std::string_view kStart = "--race-rivals=";
    if (!arg.starts_with(kStart)) return false;
    const std::optional<RivalMix> mix = RivalsRead(arg.substr(kStart.size()));
    if (!mix || mix->kinds.empty()) {
        throw std::invalid_argument("--race-rivals expects <character 0 to 23 or any>:<vehicle 0 to 35 or any>:<share>,... with vehicles that fit, and together");
    }
    g_rivalsRun = *mix;
    return true;
}

std::vector<Rivals::Pick> Rivals::DealForStartedRace(uint32_t racers) { return RivalsDeal(g_rivalsRun, racers, 0); }

std::vector<Rivals::Pick> Rivals::DealForMenuRace(uint32_t racers, uint32_t seed) {
    RivalMix mix;
    {
        std::lock_guard lock(g_rivalsMutex);
        mix = RivalsSetting();
    }
    return RivalsDeal(mix, racers, seed | 1u);
}

void Rivals::DrawSetting() {
    std::lock_guard lock(g_rivalsMutex);
    RivalMix& mix = RivalsSetting();
    bool changed = false, on = !mix.kinds.empty();
    if (ImGui::Checkbox("Choose who the computer racers are", &on)) {
        mix.kinds.assign(on ? 1 : 0, RivalKind{});
        changed = true;
    }
    if (mix.kinds.empty()) {
        if (changed) RuntimeConfigFile::WriteSetting("local_vs", "rivals", RuntimeConfigFile::FormatString(""));
        return;
    }
    size_t gone = mix.kinds.size();
    for (size_t i = 0; i < mix.kinds.size(); ++i) {
        RivalKind& kind = mix.kinds[i];
        ImGui::PushID(int(i) + 1000);
        ImGui::SetNextItemWidth(170);
        if (ImGui::BeginCombo("##character", kind.character == kRivalAny ? "Any character" : kRivalCharacters[size_t(kind.character)])) {
            for (int c = kRivalAny; c < int(kRivalCharacters.size()); ++c) {
                if (!ImGui::Selectable(c == kRivalAny ? "Any character" : kRivalCharacters[size_t(c)], c == kind.character)) continue;
                kind.character = c;
                if (!RivalFits(kind.character, kind.vehicle)) kind.vehicle = kRivalAny;
                changed = true;
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(180);
        if (ImGui::BeginCombo("##vehicle", kind.vehicle == kRivalAny ? "Any vehicle" : kRivalVehicles[size_t(kind.vehicle)])) {
            for (int v = kRivalAny; v < int(kRivalVehicles.size()); ++v) {
                if (!RivalFits(kind.character, v) || !ImGui::Selectable(v == kRivalAny ? "Any vehicle" : kRivalVehicles[size_t(v)], v == kind.vehicle)) continue;
                kind.vehicle = v;
                changed = true;
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110);
        int share = int(kind.share);
        if (ImGui::InputInt("share", &share)) {
            kind.share = uint32_t(std::clamp(share, 1, int(kRivalShare)));
            changed = true;
        }
        if (mix.kinds.size() > 1) {
            ImGui::SameLine();
            if (ImGui::Button("Remove")) gone = i;
        }
        ImGui::PopID();
    }
    if (gone < mix.kinds.size()) {
        mix.kinds.erase(mix.kinds.begin() + ptrdiff_t(gone));
        changed = true;
    }
    if (mix.kinds.size() < kRivalKinds && ImGui::Button("One more kind")) {
        mix.kinds.push_back(RivalKind{});
        changed = true;
    }
    if (mix.kinds.size() > 1) {
        ImGui::SameLine();
        changed |= ImGui::Checkbox("Each kind starts together, the first in front", &mix.together);
    }
    const uint32_t others = uint32_t(std::max(LocalVs::DesiredCount() - 1, 0));
    ImGui::TextWrapped("From the next series on. Against one player: %s.", RivalsSay(mix, others).c_str());
    if (changed) RuntimeConfigFile::WriteSetting("local_vs", "rivals", RuntimeConfigFile::FormatString(RivalsWrite(mix)));
}
