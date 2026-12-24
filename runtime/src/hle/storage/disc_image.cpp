// ArmPlay (armplayDiscImage, 2026-12-24): see disc_image.h. The readers are wiidisc's own (runtime/tools/wiidisc/wiidisc_core.h:
// ISO and WBFS partitions decrypted block by block, RVZ groups decompressed with zstd), so the game reads exactly the bytes the
// phone's extraction used to write.

#include "disc_image.h"

#include "../../../tools/wiidisc/wiidisc_core.h"

#include <map>
#include <mutex>

namespace DiscImage {
namespace {

struct Entry {
    uint64_t offset = 0;  // in the game partition's data
    uint64_t size = 0;
};

std::mutex g_mutex;
bool g_mounted = false;
std::string g_root;
std::unique_ptr<File> g_file;
Opened g_opened;
std::map<std::string, Entry> g_entries;  // "files/..." and "sys/..."
std::vector<std::pair<std::string, uint64_t>> g_files;

bool ReadFst(PartitionData& data, const uint8_t* boot, std::string& error) {
    const uint64_t fstOffset = uint64_t(ReadBE32(&boot[0x424])) << 2;
    const uint64_t fstSize = uint64_t(ReadBE32(&boot[0x428])) << 2;
    if (fstOffset == 0 || fstSize < 12 || fstSize > (256u << 20)) { error = "The disc's file table looks invalid."; return false; }
    std::vector<uint8_t> fst(fstSize);
    data.ReadAt(fstOffset, fst.data(), fst.size());
    const uint32_t count = ReadBE32(&fst[8]);
    if (uint64_t(count) * 12 > fst.size()) { error = "The disc's file table looks invalid."; return false; }
    const char* names = reinterpret_cast<const char*>(fst.data()) + uint64_t(count) * 12;
    const char* namesEnd = reinterpret_cast<const char*>(fst.data() + fst.size());
    auto name = [&](uint32_t index) {
        const char* n = names + (ReadBE32(&fst[uint64_t(index) * 12]) & 0x00ffffff);
        if (n >= namesEnd) return std::string();
        const void* end = std::memchr(n, 0, size_t(namesEnd - n));
        return std::string(n, end ? static_cast<const char*>(end) - n : 0);
    };
    std::function<bool(uint32_t, uint32_t, const std::string&)> walk = [&](uint32_t index, uint32_t end, const std::string& dir) {
        while (index < end) {
            const uint8_t* e = &fst[uint64_t(index) * 12];
            const std::string n = name(index);
            if (n.empty() || n == "." || n == ".." || n.find('/') != std::string::npos) { error = "The disc's file table has an invalid name."; return false; }
            const std::string path = dir.empty() ? n : dir + "/" + n;
            if (e[0] != 0) {
                const uint32_t next = ReadBE32(e + 8);
                if (next <= index || next > end) { error = "The disc's file table looks invalid."; return false; }
                if (!walk(index + 1, next, path)) return false;
                index = next;
            } else {
                const Entry entry{uint64_t(ReadBE32(e + 4)) << 2, ReadBE32(e + 8)};
                g_entries["files/" + path] = entry;
                g_files.emplace_back(path, entry.size);
                ++index;
            }
        }
        return true;
    };
    if (!walk(1, count, "")) return false;
    g_entries["sys/fst.bin"] = {fstOffset, fstSize};
    return true;
}

}  // namespace

bool Mount(const std::string& path, std::string& error) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_mounted) return g_root == path;
    try {
        auto file = std::make_unique<File>(path);
        Opened opened = Open(*file, true);
        uint8_t boot[0x440];
        opened.data->ReadAt(0, boot, sizeof boot);
        g_entries.clear();
        g_files.clear();
        if (!ReadFst(*opened.data, boot, error)) return false;
        const uint64_t dol = uint64_t(ReadBE32(&boot[0x420])) << 2;
        g_entries["sys/boot.bin"] = {0, sizeof boot};
        g_entries["sys/bi2.bin"] = {0x440, 0x2000};
        g_entries["sys/apploader.img"] = {0x2440, ApploaderSize(*opened.data, 0x2440)};
        g_entries["sys/main.dol"] = {dol, DolSize(*opened.data, dol)};
        g_file = std::move(file);
        g_opened = std::move(opened);
        g_root = path;
        while (!g_root.empty() && (g_root.back() == '/' || g_root.back() == '\\')) g_root.pop_back();
        g_mounted = true;
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool Mounted() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_mounted;
}

const std::string& Root() { return g_root; }

std::optional<std::string> Relative(const std::string& hostPath) {
    if (!g_mounted || hostPath.size() <= g_root.size() + 1 || hostPath.compare(0, g_root.size(), g_root) != 0) return std::nullopt;
    const char sep = hostPath[g_root.size()];
    if (sep != '/' && sep != '\\') return std::nullopt;
    std::string rel = hostPath.substr(g_root.size() + 1);
    for (char& c : rel) if (c == '\\') c = '/';
    if (rel.compare(0, 6, "files/") != 0 && rel.compare(0, 4, "sys/") != 0) return std::nullopt;
    return rel;
}

std::optional<uint64_t> Size(const std::string& rel) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = g_entries.find(rel);
    if (it == g_entries.end()) return std::nullopt;
    return it->second.size;
}

bool Read(const std::string& rel, uint64_t offset, uint32_t length, uint8_t* out) {
    std::lock_guard<std::mutex> lock(g_mutex);  // (the readers keep one block or group decoded: one reader at a time)
    const auto it = g_entries.find(rel);
    if (it == g_entries.end() || offset > it->second.size || length > it->second.size - offset) return false;
    if (length == 0) return true;
    try {
        g_opened.data->ReadAt(it->second.offset + offset, out, length);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool ReadAll(const std::string& rel, std::vector<uint8_t>& out) {
    const auto size = Size(rel);
    if (!size || *size > (512u << 20)) return false;
    out.resize(size_t(*size));
    return Read(rel, 0, uint32_t(*size), out.data());
}

const std::vector<std::pair<std::string, uint64_t>>& Files() { return g_files; }

}  // namespace DiscImage
