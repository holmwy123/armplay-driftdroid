#pragma once

// ArmPlay (armplayDiscImage, 2026-12-24): the game's files read straight out of the player's own disc image (.iso, .wbfs, .rvz),
// so the phone keeps no extracted copy of the disc beside it. When paths.dvd_root names a file instead of a DATA folder, dvd.cpp
// mounts it here and every read of "<image>/sys/..." or "<image>/files/..." comes from the image's game partition. The image is
// only ever opened for reading.

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace DiscImage {

/** opens the image at `path` (read only) and reads its file table; false (with `error`) if it can't */
bool Mount(const std::string& path, std::string& error);
bool Mounted();
/** the image's path (what dvd.cpp uses as its root: host paths under it are the image's files) */
const std::string& Root();
/** "<root>/files/x" or "<root>/sys/x" -> "files/x" / "sys/x"; nullopt for anything else */
std::optional<std::string> Relative(const std::string& hostPath);
/** a file's size ("files/..." or one of sys/boot.bin, bi2.bin, apploader.img, main.dol, fst.bin) */
std::optional<uint64_t> Size(const std::string& rel);
/** `length` bytes at `offset` of a file into `out`; false if the file isn't there or the read runs past its end */
bool Read(const std::string& rel, uint64_t offset, uint32_t length, uint8_t* out);
bool ReadAll(const std::string& rel, std::vector<uint8_t>& out);
/** every file under "files/" (path relative to files/, size), in the disc's order */
const std::vector<std::pair<std::string, uint64_t>>& Files();

}  // namespace DiscImage
