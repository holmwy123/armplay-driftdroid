// wiidisc: reads a Wii disc image (.iso, .wbfs, .rvz) and extracts its data partition into the
// DATA folder layout the recompiled game mounts (sys/ and files/), for ArmPlay's on-phone
// recompile. A standalone program in the phone toolkit: it has to run before any game code
// exists. ISO and WBFS reading follows runtime/src/hle/storage/wii_disc_extractor.cpp (the long-
// public Wii disc format); the RVZ reader follows Dolphin's public WIABlob.cpp and
// LaggedFibonacciGenerator.cpp (CC0) format description. RVZ keeps partition data decrypted, so it
// is read directly; ISO and WBFS partitions are decrypted with the long-public retail common key.
//
//   wiidisc info <image>             prints "id=<game id>" and "format=<iso|wbfs|rvz>"
//   wiidisc extract <image> <folder> prints "progress <done> <total>" lines while it works
//   wiidisc hash <image>             prints each file's size and FNV-1a 64 (to compare two images)
//
// Exit code 0 on success; otherwise the reason is the last line on stderr.

#include "wiidisc_core.h"

namespace {

// ---------------------------------------------------------------------------------------------
// Extraction (as the runtime's extractor: files first, the sys/ files that mean "ready" last)
// ---------------------------------------------------------------------------------------------

uint64_t gDone = 0;
bool gHashOnly = false;  // "hash": print each file's size and FNV-1a 64 instead of writing it
uint64_t gTotal = 0;
uint64_t gLastReport = 0;

void Report(bool force = false) {
    if (force || gDone - gLastReport >= (32u << 20)) {
        std::printf("progress %llu %llu\n", (unsigned long long)gDone, (unsigned long long)gTotal);
        std::fflush(stdout);
        gLastReport = gDone;
    }
}

void WriteFile(PartitionData& data, uint64_t offset, uint64_t size, const fs::path& dest) {
    if (gHashOnly) {
        std::vector<uint8_t> buffer(1 << 20);
        uint64_t h = 0xcbf29ce484222325ull;
        const uint64_t total = size;
        while (size > 0) {
            const size_t chunk = size_t(std::min<uint64_t>(size, buffer.size()));
            data.ReadAt(offset, buffer.data(), chunk);
            for (size_t i = 0; i < chunk; ++i) h = (h ^ buffer[i]) * 0x100000001b3ull;
            offset += chunk;
            size -= chunk;
        }
        std::printf("file %s %llu %016llx\n", dest.string().c_str(), (unsigned long long)total, (unsigned long long)h);
        return;
    }
    fs::create_directories(dest.parent_path());
    std::ofstream out(dest, std::ios::binary);
    if (!out) throw Error("Couldn't create " + dest.string());
    std::vector<uint8_t> buffer(1 << 20);
    while (size > 0) {
        const size_t chunk = size_t(std::min<uint64_t>(size, buffer.size()));
        data.ReadAt(offset, buffer.data(), chunk);
        out.write(reinterpret_cast<const char*>(buffer.data()), std::streamsize(chunk));
        offset += chunk;
        size -= chunk;
        gDone += chunk;
        Report();
    }
    if (!out) throw Error("Couldn't write " + dest.string() + " (is the phone's storage full?)");
}

void ExtractFiles(PartitionData& data, const uint8_t* boot, const fs::path& root) {
    const uint64_t fstOffset = uint64_t(ReadBE32(&boot[0x424])) << 2;
    const uint64_t fstSize = uint64_t(ReadBE32(&boot[0x428])) << 2;
    if (fstOffset == 0 || fstSize < 12 || fstSize > (256u << 20)) throw Error("The disc's file table looks invalid.");
    std::vector<uint8_t> fst(fstSize);
    data.ReadAt(fstOffset, fst.data(), fst.size());
    const uint32_t count = ReadBE32(&fst[8]);
    if (uint64_t(count) * 12 > fst.size()) throw Error("The disc's file table looks invalid.");
    const char* names = reinterpret_cast<const char*>(fst.data()) + uint64_t(count) * 12;
    const char* namesEnd = reinterpret_cast<const char*>(fst.data() + fst.size());
    for (uint32_t i = 1; i < count; ++i) {
        const uint8_t* e = &fst[uint64_t(i) * 12];
        if (e[0] == 0) gTotal += ReadBE32(e + 8);
    }
    auto name = [&](uint32_t index) {
        const char* n = names + (ReadBE32(&fst[uint64_t(index) * 12]) & 0x00ffffff);
        if (n >= namesEnd) return std::string();
        const void* end = std::memchr(n, 0, size_t(namesEnd - n));
        return std::string(n, end ? static_cast<const char*>(end) - n : 0);
    };
    std::function<void(uint32_t, uint32_t, const fs::path&)> walk = [&](uint32_t index, uint32_t end, const fs::path& dir) {
        while (index < end) {
            const uint8_t* e = &fst[uint64_t(index) * 12];
            const std::string n = name(index);
            if (n.empty() || n == "." || n == ".." || n.find('/') != std::string::npos)
                throw Error("The disc's file table has an invalid name.");
            if (e[0] != 0) {
                const uint32_t next = ReadBE32(e + 8);
                if (next <= index || next > end) throw Error("The disc's file table looks invalid.");
                walk(index + 1, next, dir / n);
                index = next;
            } else {
                WriteFile(data, uint64_t(ReadBE32(e + 4)) << 2, ReadBE32(e + 8), dir / n);
                ++index;
            }
        }
    };
    walk(1, count, root);
}

void Extract(PartitionData& data, const fs::path& dest) {
    const fs::path sys = dest / "sys";
    if (!gHashOnly) {
        fs::create_directories(sys);
        fs::create_directories(dest / "files");
    }
    uint8_t boot[0x440];
    data.ReadAt(0, boot, sizeof boot);
    gTotal = 0;
    ExtractFiles(data, boot, gHashOnly ? fs::path("files") : dest / "files");
    if (gHashOnly) {
        const uint64_t dol = uint64_t(ReadBE32(&boot[0x420])) << 2;
        WriteFile(data, 0, sizeof boot, "sys/boot.bin");
        WriteFile(data, 0x440, 0x2000, "sys/bi2.bin");
        WriteFile(data, dol, DolSize(data, dol), "sys/main.dol");
        WriteFile(data, 0x2440, ApploaderSize(data, 0x2440), "sys/apploader.img");
        WriteFile(data, uint64_t(ReadBE32(&boot[0x424])) << 2, uint64_t(ReadBE32(&boot[0x428])) << 2, "sys/fst.bin");
        return;
    }
    {
        std::ofstream(sys / "boot.bin", std::ios::binary).write(reinterpret_cast<const char*>(boot), sizeof boot);
    }
    {
        std::vector<uint8_t> bi2(0x2000);
        data.ReadAt(0x440, bi2.data(), bi2.size());
        std::ofstream(sys / "bi2.bin", std::ios::binary).write(reinterpret_cast<const char*>(bi2.data()), std::streamsize(bi2.size()));
    }
    const uint64_t dol = uint64_t(ReadBE32(&boot[0x420])) << 2;
    WriteFile(data, dol, DolSize(data, dol), sys / "main.dol.tmp");
    WriteFile(data, 0x2440, ApploaderSize(data, 0x2440), sys / "apploader.img");
    WriteFile(data, uint64_t(ReadBE32(&boot[0x424])) << 2, uint64_t(ReadBE32(&boot[0x428])) << 2, sys / "fst.bin.tmp");
    fs::rename(sys / "fst.bin.tmp", sys / "fst.bin");
    fs::rename(sys / "main.dol.tmp", sys / "main.dol");
    Report(true);
}

}  // namespace


int main(int argc, char** argv) {
    try {
        if (argc >= 2 && std::strcmp(argv[1], "selftest") == 0) {
            // FIPS-197 appendix C.1, decrypted as CBC with a zero IV
            uint8_t key[16], iv[16] = {}, out[16];
            for (int i = 0; i < 16; ++i) key[i] = uint8_t(i);
            const uint8_t cipher[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                                        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
            Aes128(key).DecryptCbc(iv, cipher, out, 16);
            for (int i = 0; i < 16; ++i)
                if (out[i] != uint8_t(i * 0x11)) {
                    std::printf("aes FAILED\n");
                    return 1;
                }
            std::printf("aes ok\n");
            return 0;
        }
        if (argc >= 3 && std::strcmp(argv[1], "info") == 0) {
            File f(argv[2]);
            Opened o = Open(f, false);
            std::printf("id=%.6s\nformat=%s\nsize=%llu\n", reinterpret_cast<const char*>(o.header.data()), o.format.c_str(),
                        (unsigned long long)f.Size());
            return 0;
        }
        if (argc >= 4 && std::strcmp(argv[1], "extract") == 0) {
            File f(argv[2]);
            Opened o = Open(f, true);
            std::printf("id=%.6s\nformat=%s\n", reinterpret_cast<const char*>(o.header.data()), o.format.c_str());
            std::fflush(stdout);
            Extract(*o.data, argv[3]);
            return 0;
        }
        if (argc >= 3 && std::strcmp(argv[1], "hash") == 0) {
            File f(argv[2]);
            Opened o = Open(f, true);
            gHashOnly = true;
            std::printf("id=%.6s\nformat=%s\n", reinterpret_cast<const char*>(o.header.data()), o.format.c_str());
            Extract(*o.data, ".");
            return 0;
        }
        std::fprintf(stderr, "usage: wiidisc info <image> | wiidisc extract <image> <folder>\n");
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
