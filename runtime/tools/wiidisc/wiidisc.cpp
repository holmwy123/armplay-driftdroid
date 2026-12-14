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

#include <zstd.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

uint64_t ReadBE64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}
uint32_t ReadBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
uint16_t ReadBE16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

// ---------------------------------------------------------------------------------------------
// AES-128 decryption (FIPS-197), CBC mode
// ---------------------------------------------------------------------------------------------

const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9,
    0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f,
    0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07,
    0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3,
    0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58,
    0xcf, 0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3,
    0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec, 0x5f,
    0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
    0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac,
    0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a,
    0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70,
    0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42,
    0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

uint8_t gInvSbox[256];
uint8_t gMul9[256], gMul11[256], gMul13[256], gMul14[256];

uint8_t Xtime(uint8_t x) { return uint8_t((x << 1) ^ ((x >> 7) * 0x1b)); }
uint8_t Mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = Xtime(a);
        b >>= 1;
    }
    return r;
}

struct Aes128 {
    uint8_t roundKey[176];

    explicit Aes128(const uint8_t key[16]) {
        static bool inverted = false;
        if (!inverted) {
            for (int i = 0; i < 256; ++i) {
                gInvSbox[kSbox[i]] = uint8_t(i);
                gMul9[i] = Mul(uint8_t(i), 9);
                gMul11[i] = Mul(uint8_t(i), 11);
                gMul13[i] = Mul(uint8_t(i), 13);
                gMul14[i] = Mul(uint8_t(i), 14);
            }
            inverted = true;
        }
        static const uint8_t rcon[11] = {0x8d, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};
        std::memcpy(roundKey, key, 16);
        for (int i = 4; i < 44; ++i) {
            uint8_t t[4];
            std::memcpy(t, roundKey + (i - 1) * 4, 4);
            if (i % 4 == 0) {
                const uint8_t u = t[0];
                t[0] = uint8_t(kSbox[t[1]] ^ rcon[i / 4]);
                t[1] = kSbox[t[2]];
                t[2] = kSbox[t[3]];
                t[3] = kSbox[u];
            }
            for (int j = 0; j < 4; ++j) roundKey[i * 4 + j] = uint8_t(roundKey[(i - 4) * 4 + j] ^ t[j]);
        }
    }

    void DecryptBlock(uint8_t s[16]) const {
        auto addRoundKey = [&](int round) {
            for (int i = 0; i < 16; ++i) s[i] ^= roundKey[round * 16 + i];
        };
        auto invShiftSub = [&]() {
            uint8_t t[16];
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) t[((c + r) % 4) * 4 + r] = gInvSbox[s[c * 4 + r]];
            std::memcpy(s, t, 16);
        };
        addRoundKey(10);
        for (int round = 9; round >= 1; --round) {
            invShiftSub();
            addRoundKey(round);
            for (int c = 0; c < 4; ++c) {
                uint8_t* col = s + c * 4;
                const uint8_t a = col[0], b = col[1], d = col[2], e = col[3];
                col[0] = uint8_t(gMul14[a] ^ gMul11[b] ^ gMul13[d] ^ gMul9[e]);
                col[1] = uint8_t(gMul9[a] ^ gMul14[b] ^ gMul11[d] ^ gMul13[e]);
                col[2] = uint8_t(gMul13[a] ^ gMul9[b] ^ gMul14[d] ^ gMul11[e]);
                col[3] = uint8_t(gMul11[a] ^ gMul13[b] ^ gMul9[d] ^ gMul14[e]);
            }
        }
        invShiftSub();
        addRoundKey(0);
    }

    void DecryptCbc(const uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t size) const {
#if defined(__aarch64__) && defined(__ARM_FEATURE_AES)
        // ARMv8 AES instructions (every phone ArmPlay runs on): the decryption round keys are
        // InvMixColumns of the encryption ones, in reverse order.
        uint8x16_t rk[11];
        rk[0] = vld1q_u8(roundKey + 160);
        for (int r = 1; r < 10; ++r) rk[r] = vaesimcq_u8(vld1q_u8(roundKey + (10 - r) * 16));
        rk[10] = vld1q_u8(roundKey);
        uint8x16_t prevBlock = vld1q_u8(iv);
        for (size_t off = 0; off + 16 <= size; off += 16) {
            const uint8x16_t c = vld1q_u8(in + off);
            uint8x16_t b = c;
            for (int r = 0; r < 9; ++r) b = vaesimcq_u8(vaesdq_u8(b, rk[r]));
            b = veorq_u8(vaesdq_u8(b, rk[9]), rk[10]);
            vst1q_u8(out + off, veorq_u8(b, prevBlock));
            prevBlock = c;
        }
        return;
#endif
        uint8_t prev[16];
        std::memcpy(prev, iv, 16);
        for (size_t off = 0; off + 16 <= size; off += 16) {
            uint8_t block[16];
            std::memcpy(block, in + off, 16);
            uint8_t cipher[16];
            std::memcpy(cipher, block, 16);
            DecryptBlock(block);
            for (int i = 0; i < 16; ++i) out[off + i] = uint8_t(block[i] ^ prev[i]);
            std::memcpy(prev, cipher, 16);
        }
    }
};

// Retail common key (index 0), long public (as in Dolphin's source and the runtime's extractor).
constexpr uint8_t kCommonKey[16] = {0xeb, 0xe4, 0x2a, 0x22, 0x5e, 0x85, 0x93, 0xe4,
                                    0x48, 0xd9, 0xc5, 0x45, 0x73, 0x81, 0xaa, 0xf7};

// ---------------------------------------------------------------------------------------------
// Files: one image, or a split one (game.wbfs + game.wbf1 ...) read as one
// ---------------------------------------------------------------------------------------------

class File {
public:
    explicit File(const std::string& path) {
        Add(path);
        const fs::path p(path);
        const std::string ext = p.extension().string();
        if (ext.size() == 5 && (ext == ".wbfs" || ext == ".WBFS")) {
            for (int i = 1; i < 10; ++i) {
                fs::path part = p;
                part.replace_extension(std::string(ext.substr(0, 4)) + std::to_string(i));
                if (!fs::exists(part)) break;
                Add(part.string());
            }
        }
    }
    ~File() {
        for (int fd : fds_) close(fd);
    }
    uint64_t Size() const {
        uint64_t total = 0;
        for (uint64_t s : sizes_) total += s;
        return total;
    }
    void ReadAt(uint64_t offset, void* buffer, size_t size) const {
        auto* out = static_cast<uint8_t*>(buffer);
        while (size > 0) {
            uint64_t o = offset;
            size_t part = 0;
            while (part < fds_.size() && o >= sizes_[part]) o -= sizes_[part++];
            if (part == fds_.size()) throw Error("Unexpected end of the disc image (it may be incomplete).");
            const size_t chunk = size_t(std::min<uint64_t>(size, sizes_[part] - o));
            const ssize_t n = pread(fds_[part], out, chunk, off_t(o));
            if (n <= 0) throw Error("Couldn't read the disc image.");
            out += n;
            offset += uint64_t(n);
            size -= size_t(n);
        }
    }

private:
    void Add(const std::string& path) {
        const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) throw Error("Couldn't open " + path);
        struct stat st{};
        fstat(fd, &st);
        fds_.push_back(fd);
        sizes_.push_back(uint64_t(st.st_size));
    }
    std::vector<int> fds_;
    std::vector<uint64_t> sizes_;
};

// The partition's decrypted data (boot.bin at 0, then the DOL, FST and files at their offsets)
class PartitionData {
public:
    virtual ~PartitionData() = default;
    virtual void ReadAt(uint64_t offset, void* buffer, size_t size) = 0;
    virtual uint64_t Size() const = 0;
};

constexpr uint64_t kBlock = 0x8000;      // one Wii sector, hashes included
constexpr uint64_t kBlockHashes = 0x400;
constexpr uint64_t kBlockData = 0x7c00;  // its data

// ---------------------------------------------------------------------------------------------
// ISO and WBFS: disc bytes, then the encrypted partition
// ---------------------------------------------------------------------------------------------

class Disc {
public:
    virtual ~Disc() = default;
    virtual void ReadAt(uint64_t offset, void* buffer, size_t size) = 0;
};

class IsoDisc : public Disc {
public:
    explicit IsoDisc(const File& f) : f_(f) {}
    void ReadAt(uint64_t offset, void* buffer, size_t size) override { f_.ReadAt(offset, buffer, size); }

private:
    const File& f_;
};

class WbfsDisc : public Disc {
public:
    explicit WbfsDisc(const File& f) : f_(f) {
        uint8_t header[12];
        f_.ReadAt(0, header, sizeof header);
        const uint64_t hdSector = uint64_t(1) << header[8];
        sector_ = uint64_t(1) << header[9];
        if (sector_ < kBlock || sector_ > (uint64_t(1) << 30)) throw Error("This WBFS file has an implausible sector size.");
        constexpr uint64_t kMaxDisc = uint64_t(143432 * 2) * kBlock;
        const uint64_t entries = (kMaxDisc + sector_ - 1) / sector_;
        std::vector<uint8_t> raw(entries * 2);
        f_.ReadAt(hdSector + 0x100, raw.data(), raw.size());
        table_.resize(entries);
        for (uint64_t i = 0; i < entries; ++i) table_[i] = ReadBE16(&raw[i * 2]);
    }
    void ReadAt(uint64_t offset, void* buffer, size_t size) override {
        auto* out = static_cast<uint8_t*>(buffer);
        while (size > 0) {
            const uint64_t index = offset / sector_;
            const uint64_t within = offset % sector_;
            const size_t chunk = size_t(std::min<uint64_t>(size, sector_ - within));
            if (index >= table_.size()) throw Error("Read past the end of the WBFS disc table.");
            if (table_[index] == 0) std::memset(out, 0, chunk);
            else f_.ReadAt(uint64_t(table_[index]) * sector_ + within, out, chunk);
            out += chunk;
            offset += chunk;
            size -= chunk;
        }
    }

private:
    const File& f_;
    uint64_t sector_ = 0;
    std::vector<uint16_t> table_;
};

uint64_t FindDataPartition(const std::function<void(uint64_t, void*, size_t)>& read) {
    uint8_t table[32];
    read(0x40000, table, sizeof table);
    for (int group = 0; group < 4; ++group) {
        const uint32_t count = ReadBE32(&table[group * 8]);
        const uint64_t at = uint64_t(ReadBE32(&table[group * 8 + 4])) << 2;
        if (count == 0 || count > 64) continue;
        std::vector<uint8_t> entries(count * 8);
        read(at, entries.data(), entries.size());
        for (uint32_t i = 0; i < count; ++i)
            if (ReadBE32(&entries[i * 8 + 4]) == 0) return uint64_t(ReadBE32(&entries[i * 8])) << 2;
    }
    throw Error("No game partition found: this doesn't look like a Wii game disc.");
}

class EncryptedPartition : public PartitionData {
public:
    explicit EncryptedPartition(Disc& disc) : disc_(disc) {
        const uint64_t part = FindDataPartition([&](uint64_t o, void* b, size_t s) { disc_.ReadAt(o, b, s); });
        uint8_t ticket[0x2a4];
        disc_.ReadAt(part, ticket, sizeof ticket);
        if (ticket[0x1f1] != 0) throw Error("This disc uses a Korean or vWii key, which isn't supported.");
        uint8_t iv[16] = {};
        std::memcpy(iv, &ticket[0x1dc], 8);
        uint8_t titleKey[16];
        Aes128(kCommonKey).DecryptCbc(iv, &ticket[0x1bf], titleKey, 16);
        key_ = std::make_unique<Aes128>(titleKey);
        uint8_t header[0x1c];
        disc_.ReadAt(part + 0x2a4, header, sizeof header);
        dataOffset_ = part + (uint64_t(ReadBE32(&header[0x14])) << 2);
        size_ = (uint64_t(ReadBE32(&header[0x18])) << 2) / kBlock * kBlockData;
    }
    uint64_t Size() const override { return size_; }
    void ReadAt(uint64_t offset, void* buffer, size_t size) override {
        auto* out = static_cast<uint8_t*>(buffer);
        while (size > 0) {
            const uint64_t block = offset / kBlockData;
            const uint64_t within = offset % kBlockData;
            const size_t chunk = size_t(std::min<uint64_t>(size, kBlockData - within));
            if (!loaded_ || *loaded_ != block) {
                std::vector<uint8_t> raw(kBlock);
                disc_.ReadAt(dataOffset_ + block * kBlock, raw.data(), raw.size());
                key_->DecryptCbc(raw.data() + 0x3d0, raw.data() + kBlockHashes, plain_.data(), kBlockData);
                loaded_ = block;
            }
            std::memcpy(out, plain_.data() + within, chunk);
            out += chunk;
            offset += chunk;
            size -= chunk;
        }
    }

private:
    Disc& disc_;
    std::unique_ptr<Aes128> key_;
    uint64_t dataOffset_ = 0;
    uint64_t size_ = 0;
    std::optional<uint64_t> loaded_;
    std::array<uint8_t, kBlockData> plain_{};
};

// ---------------------------------------------------------------------------------------------
// RVZ
// ---------------------------------------------------------------------------------------------

// Dolphin's junk-data generator (LaggedFibonacciGenerator.cpp, CC0): RVZ stores the disc's junk
// padding as seeds for it.
class Lfg {
public:
    static constexpr size_t kSeedWords = 17;
    void SetSeed(const uint8_t* seed) {
        position_ = 0;
        for (size_t i = 0; i < kSeedWords; ++i) buffer_[i] = ReadBE32(seed + i * 4);
        for (size_t i = kSeedWords; i < kK; ++i)
            buffer_[i] = (buffer_[i - 17] << 23) ^ (buffer_[i - 16] >> 9) ^ buffer_[i - 1];
        for (uint32_t& x : buffer_) x = Swap((x & 0xFF00FFFF) | ((x >> 2) & 0x00FF0000));
        for (int i = 0; i < 4; ++i) Step();
    }
    void Forward(size_t count) {
        position_ += count;
        while (position_ >= kK * 4) {
            Step();
            position_ -= kK * 4;
        }
    }
    void GetBytes(size_t count, uint8_t* out) {
        while (count > 0) {
            const size_t length = std::min(count, kK * 4 - position_);
            std::memcpy(out, reinterpret_cast<const uint8_t*>(buffer_.data()) + position_, length);
            position_ += length;
            count -= length;
            out += length;
            if (position_ == kK * 4) {
                Step();
                position_ = 0;
            }
        }
    }

private:
    static constexpr size_t kK = 521;
    static constexpr size_t kJ = 32;
    static uint32_t Swap(uint32_t x) { return __builtin_bswap32(x); }
    void Step() {
        for (size_t i = 0; i < kJ; ++i) buffer_[i] ^= buffer_[i + kK - kJ];
        for (size_t i = kJ; i < kK; ++i) buffer_[i] ^= buffer_[i - kJ];
    }
    std::array<uint32_t, kK> buffer_{};
    size_t position_ = 0;
};

class Rvz {
public:
    explicit Rvz(const File& f) : f_(f) {
        uint8_t h1[0x48];
        f_.ReadAt(0, h1, sizeof h1);
        if (std::memcmp(h1, "RVZ\x01", 4) != 0) throw Error("Not an RVZ file.");
        const uint32_t h2Size = ReadBE32(h1 + 0x0c);
        if (h2Size < 0xdc || h2Size > 0x1000) throw Error("This RVZ file's header looks damaged.");
        std::vector<uint8_t> h2(std::max<uint32_t>(h2Size, 0xdc + 8));
        f_.ReadAt(sizeof h1, h2.data(), h2Size);
        compression_ = ReadBE32(&h2[0x04]);
        if (compression_ != 0 && compression_ != 5)
            throw Error("This RVZ file uses " + std::string(compression_ == 2 ? "bzip2" : "LZMA") +
                        " compression, which ArmPlay can't read: convert it again in Dolphin with zstandard (the default).");
        chunk_ = ReadBE32(&h2[0x0c]);
        if (chunk_ < kBlock || (chunk_ & (chunk_ - 1)) != 0) throw Error("This RVZ file's chunk size isn't supported.");
        std::memcpy(discHeader_.data(), &h2[0x10], discHeader_.size());

        const uint32_t partCount = ReadBE32(&h2[0x90]);
        const uint32_t partEntrySize = ReadBE32(&h2[0x94]);
        const uint64_t partAt = ReadBE64(&h2[0x98]);
        if (partCount > 64 || partEntrySize < 48) throw Error("This RVZ file's partition table looks damaged.");
        std::vector<uint8_t> parts(uint64_t(partCount) * partEntrySize);
        f_.ReadAt(partAt, parts.data(), parts.size());
        for (uint32_t i = 0; i < partCount; ++i) {
            const uint8_t* p = &parts[uint64_t(i) * partEntrySize];
            Partition part;
            for (int j = 0; j < 2; ++j) {
                const uint8_t* d = p + 16 + j * 16;
                part.data[j] = {ReadBE32(d), ReadBE32(d + 4), ReadBE32(d + 8), ReadBE32(d + 12)};
            }
            partitions_.push_back(part);
        }

        const uint32_t rawCount = ReadBE32(&h2[0xb4]);
        const uint64_t rawAt = ReadBE64(&h2[0xb8]);
        const uint32_t rawSize = ReadBE32(&h2[0xc0]);
        const std::vector<uint8_t> rawTable = ReadTable(rawAt, rawSize, uint64_t(rawCount) * 24);
        for (uint32_t i = 0; i < rawCount; ++i) {
            const uint8_t* r = &rawTable[uint64_t(i) * 24];
            raws_.push_back({ReadBE64(r), ReadBE64(r + 8), ReadBE32(r + 16), ReadBE32(r + 20)});
        }

        const uint32_t groupCount = ReadBE32(&h2[0xc4]);
        const uint64_t groupAt = ReadBE64(&h2[0xc8]);
        const uint32_t groupSize = ReadBE32(&h2[0xd0]);
        const std::vector<uint8_t> groupTable = ReadTable(groupAt, groupSize, uint64_t(groupCount) * 12);
        for (uint32_t i = 0; i < groupCount; ++i) {
            const uint8_t* g = &groupTable[uint64_t(i) * 12];
            groups_.push_back({ReadBE32(g), ReadBE32(g + 4), ReadBE32(g + 8)});
        }
    }

    const std::array<uint8_t, 0x80>& DiscHeader() const { return discHeader_; }

    // Bytes of the disc outside the partitions' data (headers, partition table, tickets)
    void ReadRaw(uint64_t offset, void* buffer, size_t size) {
        auto* out = static_cast<uint8_t*>(buffer);
        while (size > 0) {
            if (offset < discHeader_.size()) {
                const size_t n = std::min<size_t>(size, discHeader_.size() - offset);
                std::memcpy(out, discHeader_.data() + offset, n);
                out += n;
                offset += n;
                size -= n;
                continue;
            }
            const Raw* raw = nullptr;
            for (const Raw& r : raws_)
                if (offset >= r.offset && offset < r.offset + r.size) raw = &r;
            if (raw == nullptr) throw Error("This RVZ file has no data at disc offset " + std::to_string(offset) + ".");
            const uint64_t skipped = raw->offset % kBlock;
            const uint64_t start = raw->offset - skipped;
            const uint64_t total = raw->size + skipped;
            const uint64_t g = (offset - start) / chunk_;
            const uint64_t groupStart = g * chunk_;
            const uint64_t groupBytes = std::min<uint64_t>(chunk_, total - groupStart);
            const std::vector<uint8_t>& data = Group(raw->group + uint32_t(g), groupBytes, 0, groupStart);
            const uint64_t within = offset - start - groupStart;
            const size_t n = size_t(std::min<uint64_t>(size, std::min<uint64_t>(groupBytes, raw->offset + raw->size - start - groupStart) - within));
            std::memcpy(out, data.data() + within, n);
            out += n;
            offset += n;
            size -= n;
        }
    }

    struct DataRange {
        uint32_t firstSector, sectors, group, groups;
    };
    struct Partition {
        DataRange data[2];
    };
    const Partition* FindPartition(uint64_t dataStart) const {
        for (const Partition& p : partitions_)
            if (uint64_t(p.data[0].firstSector) * kBlock == dataStart) return &p;
        return nullptr;
    }

    // The partition's decrypted data, as Dolphin's ReadWiiDecrypted
    void ReadDecrypted(const Partition& part, uint64_t offset, void* buffer, size_t size) {
        auto* out = static_cast<uint8_t*>(buffer);
        const uint64_t chunk = uint64_t(chunk_) * kBlockData / kBlock;
        const uint32_t exceptionLists = std::max<uint32_t>(1, uint32_t(chunk / (kBlockData * 64)));
        for (const DataRange& d : part.data) {
            if (size == 0) return;
            const uint64_t dataOffset = uint64_t(d.firstSector - part.data[0].firstSector) * kBlockData;
            const uint64_t dataSize = uint64_t(d.sectors) * kBlockData;
            while (size > 0 && offset >= dataOffset && offset < dataOffset + dataSize) {
                const uint64_t g = (offset - dataOffset) / chunk;
                const uint64_t groupStart = g * chunk;
                const uint64_t groupBytes = std::min<uint64_t>(chunk, dataSize - groupStart);
                const std::vector<uint8_t>& data = Group(d.group + uint32_t(g), groupBytes, exceptionLists, groupStart);
                const uint64_t within = offset - dataOffset - groupStart;
                const size_t n = size_t(std::min<uint64_t>(size, groupBytes - within));
                std::memcpy(out, data.data() + within, n);
                out += n;
                offset += n;
                size -= n;
            }
        }
        if (size > 0) throw Error("Read past the end of the game partition in the RVZ file.");
    }

private:
    struct Raw {
        uint64_t offset, size;
        uint32_t group, groups;
    };
    struct GroupEntry {
        uint32_t offset4, size, packed;
    };

    std::vector<uint8_t> Unzstd(const std::vector<uint8_t>& in, size_t expected) {
        std::vector<uint8_t> out(std::max<size_t>(expected, 1));
        ZSTD_DStream* ds = ZSTD_createDStream();
        ZSTD_initDStream(ds);
        ZSTD_inBuffer ib{in.data(), in.size(), 0};
        size_t written = 0;
        for (;;) {
            if (written == out.size()) out.resize(out.size() * 2);
            ZSTD_outBuffer ob{out.data() + written, out.size() - written, 0};
            const size_t r = ZSTD_decompressStream(ds, &ob, &ib);
            written += ob.pos;
            if (ZSTD_isError(r)) {
                ZSTD_freeDStream(ds);
                throw Error("This RVZ file is damaged (zstd: " + std::string(ZSTD_getErrorName(r)) + ").");
            }
            if (r == 0 && ib.pos == ib.size) break;
            if (ob.pos == 0 && ib.pos == ib.size) break;
        }
        ZSTD_freeDStream(ds);
        out.resize(written);
        return out;
    }

    std::vector<uint8_t> ReadTable(uint64_t at, uint32_t storedSize, uint64_t size) {
        std::vector<uint8_t> stored(storedSize);
        f_.ReadAt(at, stored.data(), stored.size());
        if (compression_ == 0) {
            stored.resize(size);
            return stored;
        }
        std::vector<uint8_t> out = Unzstd(stored, size);
        if (out.size() < size) throw Error("This RVZ file's tables look damaged.");
        return out;
    }

    // One group's data (after its hash exception lists), `bytes` long
    const std::vector<uint8_t>& Group(uint32_t index, uint64_t bytes, uint32_t exceptionLists, uint64_t dataOffset) {
        if (cachedIndex_ == index && cached_.size() == bytes) return cached_;
        if (index >= groups_.size()) throw Error("This RVZ file's group table is too short.");
        const GroupEntry& e = groups_[index];
        const bool compressed = (e.size & 0x80000000u) != 0;
        const uint32_t stored = e.size & 0x7fffffffu;
        cached_.assign(bytes, 0);
        cachedIndex_ = index;
        if (stored == 0) return cached_;

        std::vector<uint8_t> raw(stored);
        f_.ReadAt(uint64_t(e.offset4) << 2, raw.data(), raw.size());
        std::vector<uint8_t> data = compressed && compression_ == 5 ? Unzstd(raw, bytes + 0x1000) : std::move(raw);

        // Hash exception lists come first (in the compressed stream when compressed; otherwise
        // stored as they are, padded to 4 bytes after the last one). Extraction needs none of them.
        size_t pos = 0;
        for (uint32_t list = 0; list < exceptionLists; ++list) {
            if (pos + 2 > data.size()) throw Error("This RVZ file's hash data looks damaged.");
            pos += 2 + size_t(ReadBE16(&data[pos])) * 22;
        }
        if (exceptionLists > 0 && !compressed) pos = (pos + 3) & ~size_t(3);
        if (pos > data.size()) throw Error("This RVZ file's hash data looks damaged.");

        if (e.packed == 0) {
            const size_t n = std::min<size_t>(bytes, data.size() - pos);
            std::memcpy(cached_.data(), data.data() + pos, n);
            return cached_;
        }
        // RVZ packing: runs of stored bytes, and runs of junk given by a seed
        size_t outPos = 0;
        uint64_t offset = dataOffset;
        while (outPos < bytes) {
            if (pos + 4 > data.size()) throw Error("This RVZ file's packed data looks damaged.");
            const uint32_t word = ReadBE32(&data[pos]);
            pos += 4;
            const size_t run = size_t(std::min<uint64_t>(word & 0x7fffffffu, bytes - outPos));
            if (word & 0x80000000u) {
                if (pos + Lfg::kSeedWords * 4 > data.size()) throw Error("This RVZ file's packed data looks damaged.");
                Lfg lfg;
                lfg.SetSeed(&data[pos]);
                pos += Lfg::kSeedWords * 4;
                lfg.Forward(size_t(offset % kBlock));
                lfg.GetBytes(run, cached_.data() + outPos);
            } else {
                if (pos + run > data.size()) throw Error("This RVZ file's packed data looks damaged.");
                std::memcpy(cached_.data() + outPos, &data[pos], run);
                pos += run;
            }
            outPos += run;
            offset += run;
        }
        return cached_;
    }

    const File& f_;
    uint32_t compression_ = 0;
    uint32_t chunk_ = 0;
    std::array<uint8_t, 0x80> discHeader_{};
    std::vector<Partition> partitions_;
    std::vector<Raw> raws_;
    std::vector<GroupEntry> groups_;
    std::vector<uint8_t> cached_;
    uint32_t cachedIndex_ = 0xffffffffu;
};

class RvzPartition : public PartitionData {
public:
    explicit RvzPartition(Rvz& rvz) : rvz_(rvz) {
        const uint64_t part = FindDataPartition([&](uint64_t o, void* b, size_t s) { rvz_.ReadRaw(o, b, s); });
        uint8_t header[0x1c];
        rvz_.ReadRaw(part + 0x2a4, header, sizeof header);
        const uint64_t dataStart = part + (uint64_t(ReadBE32(&header[0x14])) << 2);
        size_ = (uint64_t(ReadBE32(&header[0x18])) << 2) / kBlock * kBlockData;
        part_ = rvz_.FindPartition(dataStart);
        if (part_ == nullptr) throw Error("The game partition isn't where the RVZ file's tables say.");
    }
    uint64_t Size() const override { return size_; }
    void ReadAt(uint64_t offset, void* buffer, size_t size) override { rvz_.ReadDecrypted(*part_, offset, buffer, size); }

private:
    Rvz& rvz_;
    const Rvz::Partition* part_ = nullptr;
    uint64_t size_ = 0;
};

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

uint32_t DolSize(PartitionData& data, uint64_t at) {
    uint8_t h[0x100];
    data.ReadAt(at, h, sizeof h);
    uint32_t end = sizeof h;
    for (int i = 0; i < 18; ++i)
        if (ReadBE32(&h[i * 4]) != 0) end = std::max(end, ReadBE32(&h[i * 4]) + ReadBE32(&h[0x90 + i * 4]));
    return end;
}

uint32_t ApploaderSize(PartitionData& data, uint64_t at) {
    uint8_t h[0x20];
    data.ReadAt(at, h, sizeof h);
    return 0x20 + ReadBE32(&h[0x14]) + ReadBE32(&h[0x18]);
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

struct Opened {
    std::string format;
    std::array<uint8_t, 0x80> header{};
    std::unique_ptr<Disc> disc;
    std::unique_ptr<Rvz> rvz;
    std::unique_ptr<PartitionData> data;
};

Opened Open(const File& f, bool partition) {
    Opened o;
    uint8_t magic[4];
    f.ReadAt(0, magic, 4);
    if (std::memcmp(magic, "RVZ\x01", 4) == 0) {
        o.format = "rvz";
        o.rvz = std::make_unique<Rvz>(f);
        o.header = o.rvz->DiscHeader();
        if (partition) o.data = std::make_unique<RvzPartition>(*o.rvz);
        return o;
    }
    if (std::memcmp(magic, "WIA\x01", 4) == 0) throw Error("WIA files aren't supported: convert it to RVZ or ISO in Dolphin.");
    if (std::memcmp(magic, "WBFS", 4) == 0) {
        o.format = "wbfs";
        o.disc = std::make_unique<WbfsDisc>(f);
    } else {
        o.format = "iso";
        o.disc = std::make_unique<IsoDisc>(f);
    }
    o.disc->ReadAt(0, o.header.data(), o.header.size());
    if (ReadBE32(&o.header[0x18]) != 0x5D1C9EA3u) throw Error("This isn't a Wii disc image (or the file is damaged).");
    if (partition) o.data = std::make_unique<EncryptedPartition>(*o.disc);
    return o;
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
