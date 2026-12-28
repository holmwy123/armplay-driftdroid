#include "vertex_repack.hpp"

#include "../internal.hpp"
#include "../webgpu/gpu.hpp"

#include <dolphin/gx/GXAurora.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <unordered_map>

#include <xxhash.h>

namespace aurora::gx::vertex_repack {
namespace {
Module Log("aurora::gx::fifo");

std::atomic<int> g_requestedMode{AURORA_VERTEX_REPACK_OFF};

bool is_index_attr(u32 attr) noexcept {
  return attr == GX_VA_PNMTXIDX || (attr >= GX_VA_TEX0MTXIDX && attr <= GX_VA_TEX7MTXIDX);
}
bool is_color_attr(u32 attr) noexcept { return attr == GX_VA_CLR0 || attr == GX_VA_CLR1; }

u32 color_size(u8 type) noexcept {
  switch (type) {
  case GX_RGB565:
  case GX_RGBA4:
    return 2;
  case GX_RGB8:
  case GX_RGBA6:
    return 3;
  default:
    return 4;
  }
}

u32 comp_size(u8 type) noexcept {
  switch (type) {
  case GX_U8:
  case GX_S8:
    return 1;
  case GX_U16:
  case GX_S16:
    return 2;
  default:
    return 4;
  }
}

u32 read16(const u8* p, bool le) noexcept { return le ? (p[0] | (p[1] << 8)) : ((p[0] << 8) | p[1]); }
u32 read32(const u8* p, bool le) noexcept {
  return le ? (u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24))
            : ((u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]));
}

// Same arithmetic as the generated WGSL fetch_{u8,s8,u16,s16,f32}_N helpers.
float decode_component(const u8* p, u8 type, u8 frac, bool le) noexcept {
  const float scale = static_cast<float>(1u << (frac & 31u));
  switch (type) {
  case GX_U8:
    return static_cast<float>(p[0]) / scale;
  case GX_S8:
    return static_cast<float>(static_cast<s8>(p[0])) / scale;
  case GX_U16:
    return static_cast<float>(read16(p, le)) / scale;
  case GX_S16:
    return static_cast<float>(static_cast<s16>(read16(p, le))) / scale;
  default:
    return std::bit_cast<float>(read32(p, le));
  }
}

void write_f32_be(u8* p, float value) noexcept {
  const u32 bits = std::bit_cast<u32>(value);
  p[0] = static_cast<u8>(bits >> 24);
  p[1] = static_cast<u8>(bits >> 16);
  p[2] = static_cast<u8>(bits >> 8);
  p[3] = static_cast<u8>(bits);
}

// Resolves one element of an attribute: a pointer to `bytes` bytes plus their byte order,
// or nullptr when an indexed read would fall outside the array (the packer then leaves zeros).
const u8* element(const AttrConfig& src, u32 attr, const u8* srcBase, u32 indexSlot, u32 bytes,
                  const std::array<AttrArray, MaxVtxAttr>& arrays, bool& le) noexcept {
  if (src.attrType == GX_DIRECT) {
    le = false; // The vertex stream is always big endian.
    return srcBase + indexSlot * bytes;
  }
  const bool index16 = src.attrType == GX_INDEX16;
  const u8* indexPtr = srcBase + indexSlot * (index16 ? 2u : 1u);
  const u32 index = index16 ? read16(indexPtr, false) : indexPtr[0];
  const auto& array = arrays[attr];
  const u64 offset = static_cast<u64>(index) * src.stride;
  if (array.data == nullptr || offset + bytes > array.size) return nullptr;
  le = array.le;
  return static_cast<const u8*>(array.data) + offset;
}

// (ArmPlay armplayBigRacesRepackKeepTypes, 2026-12-27) an experiment: the repack resolves the indices only and keeps each attribute's own
// component type (s16, u8, ...) and fraction, each attribute padded to 4 bytes, instead of turning every component into an f32. If the
// Adreno 8xx bug is in the indexed fetch, this avoids it with a small copy per vertex and a far smaller vertex stream (the phone
// pushed ~15 MB of repacked vertices a frame at 100 racers). Fixed for the process before the first draw ([video] repack_keep_types)
std::atomic<bool> g_keepTypes{false};
bool keep_types() noexcept { return g_keepTypes.load(std::memory_order_relaxed); }

u32 dst_size(const AttrConfig& d, u32 attr) noexcept {
  if (is_index_attr(attr)) return 4;
  if (is_color_attr(attr)) return (color_size(d.compType) + 3u) & ~3u;
  if (keep_types()) return (u32(d.cnt) * comp_size(d.compType) + 3u) & ~3u;
  return 4u * d.cnt;
}

int active_mode() noexcept {
  static const int mode = [] {
    const int requested = g_requestedMode.load(std::memory_order_relaxed);
    const int adreno = webgpu::g_adapterAdrenoModel;
    // 1 = PNMTXIDX-direct (skinned character) draws; 2 = every triangle draw.
    // The automatic modes act on Adreno 8xx, the family the stretched geometry is confirmed on, and
    // on the Adreno 750, where characters go missing instead: there the character repack is paired
    // with the constant matrix lookup (see AuroraAdapterWantsConstantMatrixIndexing).
    const bool automatic = requested == AURORA_VERTEX_REPACK_AUTO_CHARACTERS || requested == AURORA_VERTEX_REPACK_AUTO_ALL;
    int result = AURORA_VERTEX_REPACK_OFF;
    if (automatic) {
      if (adreno >= 800 && adreno < 1000 && g_fetchVariant.load(std::memory_order_relaxed) < 0) {
        // (armplayBigRacesFetchVariant, 2026-12-27) the shader's byte loads written the branchless way (fetch variant 1) draw right on
        // the Adreno 8xx phone (Xiaomi 17 Pro Max) with no CPU repack at all: 25-27 -> 59-60 fps at 100 racers with the pack in view
        result = AURORA_VERTEX_REPACK_OFF;
      } else if (adreno >= 800 && adreno < 1000) {
        result = requested == AURORA_VERTEX_REPACK_AUTO_ALL ? AURORA_VERTEX_REPACK_ALL : AURORA_VERTEX_REPACK_CHARACTERS;
      } else if (adreno == 750) {
        result = AURORA_VERTEX_REPACK_CHARACTERS;
      }
    } else if (requested == AURORA_VERTEX_REPACK_CHARACTERS || requested == AURORA_VERTEX_REPACK_ALL) {
      result = requested;
    }
    Log.info("vertex repack mode={} source={} adreno={}",
             result == AURORA_VERTEX_REPACK_ALL ? "all_draws" : (result == AURORA_VERTEX_REPACK_CHARACTERS ? "characters" : "off"),
             automatic ? "auto" : "config", adreno);
    return result;
  }();
  return mode;
}
} // namespace

int fetch_variant() noexcept {
  static const int variant = [] {
    const int configured = g_fetchVariant.load(std::memory_order_relaxed);
    if (configured >= 0) return configured & 7;
    const int requested = g_requestedMode.load(std::memory_order_relaxed);
    const int adreno = webgpu::g_adapterAdrenoModel;
    const bool automatic = requested == AURORA_VERTEX_REPACK_AUTO_CHARACTERS || requested == AURORA_VERTEX_REPACK_AUTO_ALL;
    const int v = automatic && adreno >= 800 && adreno < 1000 ? 1 : 0;
    Log.info("shader fetch variant {} (automatic, adreno={})", v, adreno);
    return v;
  }();
  return variant;
}

void set_requested_mode(int mode) noexcept { g_requestedMode.store(mode, std::memory_order_relaxed); }

bool enabled() noexcept { return active_mode() >= AURORA_VERTEX_REPACK_CHARACTERS; }
bool all_draws() noexcept { return active_mode() == AURORA_VERTEX_REPACK_ALL; }

u8 repacked_layout(std::array<AttrConfig, MaxVtxAttr>& attrs) noexcept {
  u32 offset = 0;
  for (u32 attr = GX_VA_PNMTXIDX; attr <= GX_VA_TEX7; ++attr) {
    auto& d = attrs[attr];
    if (d.attrType == GX_NONE) continue;
    d.attrType = GX_DIRECT;
    d.stride = 0;
    d.le = false;
    d.nrmIndexCount = 1;
    if (!is_index_attr(attr) && !is_color_attr(attr) && !keep_types()) {
      d.compType = GX_F32;
      d.frac = 0;
    }
    d.offset = static_cast<u8>(offset);
    offset += dst_size(d, attr);
  }
  return static_cast<u8>(offset);
}

// (armplayFastRepack) the original loop, used only for a layout repacked_layout() didn't make
static void repack_with_layout_old(const std::array<AttrConfig, MaxVtxAttr>& src, u32 srcStride,
                        const std::array<AttrConfig, MaxVtxAttr>& dst, u32 dstStride, const u8* vertices,
                        u16 count, const std::array<AttrArray, MaxVtxAttr>& arrays, std::vector<u8>& out) {
  // Walk one attribute at a time so absent attributes and the decode format are resolved once per
  // draw instead of once per vertex (all-draws mode cost; KartPad ac118be0).
  for (u32 attr = GX_VA_PNMTXIDX; attr <= GX_VA_TEX7; ++attr) {
    const auto& s = src[attr];
    if (s.attrType == GX_NONE) continue;
    for (u32 v = 0; v < count; ++v) {
      const u8* srcBase = vertices + static_cast<size_t>(v) * srcStride + s.offset;
      u8* dstBase = out.data() + static_cast<size_t>(v) * dstStride + dst[attr].offset;
      if (is_index_attr(attr)) {
        dstBase[0] = srcBase[0]; // Matrix-index attributes are always direct bytes.
        continue;
      }
      bool le = false;
      if (is_color_attr(attr)) {
        const u32 bytes = color_size(s.compType);
        const u8* p = element(s, attr, srcBase, 0, bytes, arrays, le);
        if (p == nullptr) continue;
        // Packed 16/24-bit colors are decoded with the attribute's byte order; the
        // repacked stream is big endian, so reverse little-endian sources.
        const bool packed = s.compType == GX_RGB565 || s.compType == GX_RGBA4 || s.compType == GX_RGBA6;
        for (u32 b = 0; b < bytes; ++b) dstBase[b] = (packed && le) ? p[bytes - 1 - b] : p[b];
        continue;
      }
      const u32 csize = comp_size(s.compType);
      // Indexed GX_NRM_NBT3 stores one index per 3-component group; everything else is one element.
      const bool nbt3 = attr == GX_VA_NRM && s.cnt == 9 && s.nrmIndexCount == 3 && s.attrType != GX_DIRECT;
      const u32 groups = nbt3 ? 3u : 1u;
      const u32 perGroup = s.cnt / groups;
      for (u32 g = 0; g < groups; ++g) {
        const u8* p = nbt3 ? element(s, attr, srcBase, g, perGroup * csize, arrays, le)
                           : (g == 0 ? element(s, attr, srcBase, 0, perGroup * csize, arrays, le) : nullptr);
        if (p == nullptr) continue;
        for (u32 c = 0; c < perGroup; ++c) {
          write_f32_be(dstBase + 4u * (g * perGroup + c), decode_component(p + c * csize, s.compType, s.frac, le));
        }
      }
    }
  }
}


void repack_with_layout(const std::array<AttrConfig, MaxVtxAttr>& src, u32 srcStride,
                        const std::array<AttrConfig, MaxVtxAttr>& dst, u32 dstStride, const u8* vertices,
                        u16 count, const std::array<AttrArray, MaxVtxAttr>& arrays, std::vector<u8>& out) {
  // Already-repacked layouts (every attribute direct, same type, count and offset) decode to the
  // same bytes, so copy them. Common in all-draws mode, where it saves a per-component decode.
  bool identical = srcStride == dstStride;
  for (u32 attr = GX_VA_PNMTXIDX; identical && attr <= GX_VA_TEX7; ++attr) {
    const auto& s = src[attr];
    const auto& d = dst[attr];
    if (s.attrType == GX_NONE) continue;
    identical = s.attrType == GX_DIRECT && d.attrType == GX_DIRECT && s.compType == d.compType &&
                s.cnt == d.cnt && s.offset == d.offset && (s.compType == GX_F32 || is_color_attr(attr));
  }
  if (identical) {
    out.assign(vertices, vertices + static_cast<size_t>(count) * dstStride);
    return;
  }
  // (ArmPlay armplayFastRepack, 2026-12-25: this function was ~40% of the Xiaomi's game thread in a race. The same bytes come out,
  // faster: (1) no zero-fill of the whole buffer first (every byte of the repacked layout is written below, zeros where the old code
  // left them: it is only ever called with repacked_layout()'s contiguous layout); (2) F32 components are copied (big endian in,
  // big endian out: the same bytes) or byte-swapped, not decoded and encoded again; (3) the fixed-point scale is a power of two, so
  // multiplying by its reciprocal gives the exact same float as dividing; (4) the decode type is chosen once per attribute, not per
  // component. The old code is kept below for reference, unused)
  out.resize(static_cast<size_t>(count) * dstStride);
  for (u32 attr = GX_VA_PNMTXIDX; attr <= GX_VA_TEX7; ++attr) {
    const auto& s = src[attr];
    if (s.attrType == GX_NONE) continue;
    const u32 dsz = dst_size(dst[attr], attr);
    const u32 doff = dst[attr].offset;
    if (is_index_attr(attr)) {
      for (u32 v = 0; v < count; ++v) {
        u8* d = out.data() + static_cast<size_t>(v) * dstStride + doff;
        d[0] = vertices[static_cast<size_t>(v) * srcStride + s.offset];
        std::memset(d + 1, 0, dsz - 1);
      }
      continue;
    }
    if (is_color_attr(attr)) {
      const u32 bytes = color_size(s.compType);
      const bool packed = s.compType == GX_RGB565 || s.compType == GX_RGBA4 || s.compType == GX_RGBA6;
      for (u32 v = 0; v < count; ++v) {
        const u8* srcBase = vertices + static_cast<size_t>(v) * srcStride + s.offset;
        u8* d = out.data() + static_cast<size_t>(v) * dstStride + doff;
        bool le = false;
        const u8* p = element(s, attr, srcBase, 0, bytes, arrays, le);
        if (p == nullptr) { std::memset(d, 0, dsz); continue; }
        if (packed && le) for (u32 b = 0; b < bytes; ++b) d[b] = p[bytes - 1 - b];
        else std::memcpy(d, p, bytes);
        if (dsz > bytes) std::memset(d + bytes, 0, dsz - bytes);
      }
      continue;
    }
    const u32 csize = comp_size(s.compType);
    const bool nbt3 = attr == GX_VA_NRM && s.cnt == 9 && s.nrmIndexCount == 3 && s.attrType != GX_DIRECT;
    const u32 groups = nbt3 ? 3u : 1u;
    const u32 perGroup = s.cnt / groups;
    const float inv = 1.0f / static_cast<float>(1u << (s.frac & 31u));
    const u8 type = s.compType;
    // (armplayFastRepack2) what element() works out for every vertex, worked out once for the attribute
    const u32 gbytes = perGroup * csize;
    const bool direct = s.attrType == GX_DIRECT;
    const bool index16 = s.attrType == GX_INDEX16;
    const u8* arrData = static_cast<const u8*>(arrays[attr].data);
    const u64 arrSize = arrays[attr].size;
    const u32 arrStride = s.stride;
    const bool arrLe = arrays[attr].le;
    for (u32 v = 0; v < count; ++v) {
      const u8* srcBase = vertices + static_cast<size_t>(v) * srcStride + s.offset;
      u8* dstBase = out.data() + static_cast<size_t>(v) * dstStride + doff;
      for (u32 g = 0; g < groups; ++g) {
        u8* d = dstBase + 4u * g * perGroup;
        bool le = false;
        const u8* p;
        if (direct) p = srcBase + g * gbytes;
        else {
          const u32 index = index16 ? ((u32(srcBase[2 * g]) << 8) | srcBase[2 * g + 1]) : srcBase[g];
          const u64 offset = static_cast<u64>(index) * arrStride;
          p = (arrData == nullptr || offset + gbytes > arrSize) ? nullptr : arrData + offset;
          le = arrLe;
        }
        if (p == nullptr) { std::memset(d, 0, 4u * perGroup); continue; }
        switch (type) {
        case GX_U8: for (u32 c = 0; c < perGroup; ++c) write_f32_be(d + 4u * c, static_cast<float>(p[c]) * inv); break;
        case GX_S8: for (u32 c = 0; c < perGroup; ++c) write_f32_be(d + 4u * c, static_cast<float>(static_cast<s8>(p[c])) * inv); break;
        case GX_U16: for (u32 c = 0; c < perGroup; ++c) write_f32_be(d + 4u * c, static_cast<float>(read16(p + 2u * c, le)) * inv); break;
        case GX_S16: for (u32 c = 0; c < perGroup; ++c) write_f32_be(d + 4u * c, static_cast<float>(static_cast<s16>(read16(p + 2u * c, le))) * inv); break;
        default:
          if (!le) std::memcpy(d, p, 4u * perGroup);
          else for (u32 c = 0; c < perGroup; ++c) { d[4 * c] = p[4 * c + 3]; d[4 * c + 1] = p[4 * c + 2]; d[4 * c + 2] = p[4 * c + 1]; d[4 * c + 3] = p[4 * c]; }
          break;
        }
      }
    }
  }
  // the bytes the attributes above don't cover (none with repacked_layout(); kept safe for any other layout): zero
  {
    u32 covered = 0;
    for (u32 attr = GX_VA_PNMTXIDX; attr <= GX_VA_TEX7; ++attr) if (src[attr].attrType != GX_NONE) covered += dst_size(dst[attr], attr);
    if (covered != dstStride) { std::fill(out.begin(), out.end(), u8{0}); repack_with_layout_old(src, srcStride, dst, dstStride, vertices, count, arrays, out); }
  }
}

// (ArmPlay armplayBigRacesRepackOps, 2026-12-27) the per-attribute work of repack_with_layout's fast path, worked out once per layout:
// most of the phone's 100-racer draws are strips of ~6 vertices, and walking all 26 attributes, sizes and kinds again for each of
// them cost as much as the vertices. Run vertex by vertex over just the attributes present; the bytes written are repack_with_layout's
// (same element lookup, bounds, zeros and conversions)
struct RepackOp {
  u8 kind = 0;          // 0 a matrix index, 1 a colour, 2 components
  u8 attr = 0, type = 0, perGroup = 0, groups = 1, csize = 0, colorBytes = 0;
  bool direct = false, index16 = false, packed = false;
  u32 srcOff = 0, dstOff = 0, dsz = 0, gbytes = 0, stride = 0;
  float inv = 1.0f;
};
struct RepackOps {
  bool ok = false;            // the layout is one the ops cover (repacked_layout()'s contiguous one)
  bool keepTypes = false;     // (armplayBigRacesRepackKeepTypes)
  bool identicalLayout = false;
  u32 n = 0;
  std::array<RepackOp, MaxVtxAttr> op{};
};

static void build_repack_ops(const std::array<AttrConfig, MaxVtxAttr>& src, const std::array<AttrConfig, MaxVtxAttr>& dst,
                             u32 dstStride, RepackOps& r) {
  r = {};
  bool identical = true;
  u32 covered = 0;
  for (u32 attr = GX_VA_PNMTXIDX; attr <= GX_VA_TEX7; ++attr) {
    const auto& s = src[attr];
    const auto& d = dst[attr];
    if (s.attrType == GX_NONE) continue;
    identical = identical && s.attrType == GX_DIRECT && d.attrType == GX_DIRECT && s.compType == d.compType && s.cnt == d.cnt &&
                s.offset == d.offset && (s.compType == GX_F32 || is_color_attr(attr));
    RepackOp o;
    o.attr = static_cast<u8>(attr);
    o.srcOff = s.offset;
    o.dstOff = d.offset;
    o.dsz = dst_size(d, attr);
    covered += o.dsz;
    o.direct = s.attrType == GX_DIRECT;
    o.index16 = s.attrType == GX_INDEX16;
    o.stride = s.stride;
    if (is_index_attr(attr)) {
      o.kind = 0;
    } else if (is_color_attr(attr)) {
      o.kind = 1;
      o.colorBytes = static_cast<u8>(color_size(s.compType));
      o.packed = s.compType == GX_RGB565 || s.compType == GX_RGBA4 || s.compType == GX_RGBA6;
    } else {
      o.kind = 2;
      o.type = s.compType;
      o.csize = static_cast<u8>(comp_size(s.compType));
      const bool nbt3 = attr == GX_VA_NRM && s.cnt == 9 && s.nrmIndexCount == 3 && s.attrType != GX_DIRECT;
      o.groups = nbt3 ? 3 : 1;
      o.perGroup = static_cast<u8>(s.cnt / o.groups);
      o.gbytes = u32(o.perGroup) * o.csize;
      o.inv = 1.0f / static_cast<float>(1u << (s.frac & 31u));
    }
    r.op[r.n++] = o;
  }
  r.identicalLayout = identical;
  r.ok = covered == dstStride;
  r.keepTypes = keep_types();
}

static void run_repack_ops(const RepackOps& r, u32 srcStride, u32 dstStride, const u8* vertices, u16 count,
                           const std::array<AttrArray, MaxVtxAttr>& arrays, std::vector<u8>& out) {
  if (r.identicalLayout && srcStride == dstStride) {
    out.assign(vertices, vertices + static_cast<size_t>(count) * dstStride);
    return;
  }
  out.resize(static_cast<size_t>(count) * dstStride);
  struct Arr { const u8* data; u64 size; bool le; };
  std::array<Arr, MaxVtxAttr> arr{};
  for (u32 i = 0; i < r.n; ++i) {
    const auto& a = arrays[r.op[i].attr];
    arr[i] = {static_cast<const u8*>(a.data), a.size, a.le};
  }
  u8* const base = out.data();
  for (u32 v = 0; v < count; ++v) {
    const u8* sv = vertices + static_cast<size_t>(v) * srcStride;
    u8* dv = base + static_cast<size_t>(v) * dstStride;
    for (u32 i = 0; i < r.n; ++i) {
      const RepackOp& o = r.op[i];
      const u8* srcBase = sv + o.srcOff;
      u8* d = dv + o.dstOff;
      if (o.kind == 0) {
        d[0] = srcBase[0];
        std::memset(d + 1, 0, o.dsz - 1);
        continue;
      }
      if (o.kind == 1) {
        const u32 bytes = o.colorBytes;
        const u8* p;
        bool le = false;
        if (o.direct) p = srcBase;
        else {
          const u32 index = o.index16 ? ((u32(srcBase[0]) << 8) | srcBase[1]) : srcBase[0];
          const u64 offset = static_cast<u64>(index) * o.stride;
          p = (arr[i].data == nullptr || offset + bytes > arr[i].size) ? nullptr : arr[i].data + offset;
          le = arr[i].le;
        }
        if (p == nullptr) { std::memset(d, 0, o.dsz); continue; }
        if (o.packed && le) for (u32 b = 0; b < bytes; ++b) d[b] = p[bytes - 1 - b];
        else std::memcpy(d, p, bytes);
        if (o.dsz > bytes) std::memset(d + bytes, 0, o.dsz - bytes);
        continue;
      }
      if (r.keepTypes) {
        // (armplayBigRacesRepackKeepTypes) the components as they are, big endian, the attribute's padding zero
        for (u32 g = 0; g < o.groups; ++g) {
          u8* dg = d + g * o.gbytes;
          bool le = false;
          const u8* p;
          if (o.direct) p = srcBase + g * o.gbytes;
          else {
            const u32 index = o.index16 ? ((u32(srcBase[2 * g]) << 8) | srcBase[2 * g + 1]) : srcBase[g];
            const u64 offset = static_cast<u64>(index) * o.stride;
            p = (arr[i].data == nullptr || offset + o.gbytes > arr[i].size) ? nullptr : arr[i].data + offset;
            le = arr[i].le;
          }
          if (p == nullptr) { std::memset(dg, 0, o.gbytes); continue; }
          if (!le || o.csize == 1) std::memcpy(dg, p, o.gbytes);
          else for (u32 c = 0; c < o.perGroup; ++c) for (u32 b = 0; b < o.csize; ++b) dg[c * o.csize + b] = p[c * o.csize + o.csize - 1 - b];
        }
        const u32 used = o.groups * o.gbytes;
        if (o.dsz > used) std::memset(d + used, 0, o.dsz - used);
        continue;
      }
      for (u32 g = 0; g < o.groups; ++g) {
        u8* dg = d + 4u * g * o.perGroup;
        bool le = false;
        const u8* p;
        if (o.direct) p = srcBase + g * o.gbytes;
        else {
          const u32 index = o.index16 ? ((u32(srcBase[2 * g]) << 8) | srcBase[2 * g + 1]) : srcBase[g];
          const u64 offset = static_cast<u64>(index) * o.stride;
          p = (arr[i].data == nullptr || offset + o.gbytes > arr[i].size) ? nullptr : arr[i].data + offset;
          le = arr[i].le;
        }
        if (p == nullptr) { std::memset(dg, 0, 4u * o.perGroup); continue; }
        const u32 n = o.perGroup;
        const float inv = o.inv;
        // (one 32-bit big-endian store per component, the same bytes as write_f32_be)
        const auto put = [dg](u32 c, float f) { const u32 b = __builtin_bswap32(std::bit_cast<u32>(f)); std::memcpy(dg + 4u * c, &b, 4); };
        const auto r16 = [p, le](u32 c) -> u32 { u16 h; std::memcpy(&h, p + 2u * c, 2); return le ? h : __builtin_bswap16(h); };
        switch (o.type) {
        case GX_U8: for (u32 c = 0; c < n; ++c) put(c, static_cast<float>(p[c]) * inv); break;
        case GX_S8: for (u32 c = 0; c < n; ++c) put(c, static_cast<float>(static_cast<s8>(p[c])) * inv); break;
        case GX_U16: for (u32 c = 0; c < n; ++c) put(c, static_cast<float>(r16(c)) * inv); break;
        case GX_S16: for (u32 c = 0; c < n; ++c) put(c, static_cast<float>(static_cast<s16>(r16(c))) * inv); break;
        default:
          if (!le) std::memcpy(dg, p, 4u * n);
          else for (u32 c = 0; c < n; ++c) { dg[4 * c] = p[4 * c + 3]; dg[4 * c + 1] = p[4 * c + 2]; dg[4 * c + 2] = p[4 * c + 1]; dg[4 * c + 3] = p[4 * c]; }
          break;
        }
      }
    }
  }
}

std::atomic<bool> g_repackOps{true};          // (armplayBigRacesRepackOps) AuroraSetRepackOps
namespace {
// (armplayBigRacesRepackCache) the kept results, at most kRepackCacheBytes in all: past that, all of them go and filling starts again
constexpr size_t kRepackCacheBytes = size_t{48} << 20;
struct RepackCache {
  std::unordered_map<u64, std::vector<u8>> results;
  size_t bytes = 0;
  u64 pendingKey = 0;  // the key of the miss being repacked now (remember_repack)
  bool pending = false;
};
thread_local RepackCache t_repackCache;
}  // namespace
// (armplayBigRacesRepackCache) counts for the speed log: kept results used, repacked, the bytes repacked, times the cache was emptied
std::atomic<uint64_t> g_repackMissDirect{0}, g_repackHits{0}, g_repackMisses{0}, g_repackMissBytes{0}, g_repackClears{0}, g_repackHitBytes{0};
namespace {

// The bytes of one indexed attribute's array the draw's indices reach (its lowest to its highest element), hashed with the array's place.
template <typename Layout>
bool hash_reached(const Layout& k, u32 attr, const u8* vertices, u16 count, u32 srcStride, XXH3_state_t* st) {
  const AttrConfig& s = k.src[attr];
  const bool index16 = s.attrType == GX_INDEX16;
  const bool nbt3 = attr == GX_VA_NRM && s.cnt == 9 && s.nrmIndexCount == 3;
  const u32 groups = nbt3 ? 3u : 1u;
  const u32 elemBytes = is_color_attr(attr) ? color_size(s.compType) : (s.cnt / groups) * comp_size(s.compType);
  u32 lo = 0xFFFFFFFFu, hi = 0;
  for (u32 v = 0; v < count; ++v) {
    const u8* b = vertices + static_cast<size_t>(v) * srcStride + s.offset;
    for (u32 g = 0; g < groups; ++g) {
      const u32 index = index16 ? ((u32(b[2 * g]) << 8) | b[2 * g + 1]) : b[g];
      lo = std::min(lo, index); hi = std::max(hi, index);
    }
  }
  const auto& array = g_gxState.arrays[attr];
  const uintptr_t place = reinterpret_cast<uintptr_t>(array.data);
  // (2026-12-27: hashing each array once a frame, by its place and size, broke the HUD and made shadows flicker on the phone: arrays
  // are rewritten within a frame. Back to the bytes this draw reaches, every draw)
  const u64 meta[4] = {place, array.size, (u64(lo) << 32) | hi, (u64(s.stride) << 8) | (array.le ? 1u : 0u)};
  XXH3_64bits_update(st, meta, sizeof(meta));
  if (array.data == nullptr || count == 0) return true;
  const u64 from = u64(lo) * s.stride;
  u64 to = u64(hi) * s.stride + elemBytes;
  if (from >= array.size) return true;
  to = std::min<u64>(to, array.size);
  XXH3_64bits_update(st, static_cast<const u8*>(array.data) + from, static_cast<size_t>(to - from));
  return true;
}

template <typename Layout>
const std::vector<u8>* cached_repack(const Layout& k, GXVtxFmt fmt, const u8* vertices, u16 count, u32 srcStride) {
  RepackCache& c = t_repackCache;
  c.pending = false;
  thread_local XXH3_state_t* st = XXH3_createState();
  if (st == nullptr) return nullptr;
  XXH3_64bits_reset(st);
  const u64 head[3] = {k.layoutHash, (u64(fmt) << 48) | (u64(k.dstStride) << 32) | (u64(srcStride) << 16) | count, 0x5250434Bu};
  XXH3_64bits_update(st, head, sizeof(head));
  XXH3_64bits_update(st, vertices, static_cast<size_t>(count) * srcStride);
  for (u32 attr = GX_VA_PNMTXIDX; attr <= GX_VA_TEX7; ++attr) {
    const AttrConfig& s = k.src[attr];
    if (s.attrType == GX_NONE || s.attrType == GX_DIRECT || is_index_attr(attr)) continue;
    hash_reached(k, attr, vertices, count, srcStride, st);
  }
  const u64 key = XXH3_64bits_digest(st);
  if (auto it = c.results.find(key); it != c.results.end()) {
    g_repackHits.fetch_add(1, std::memory_order_relaxed);
    g_repackHitBytes.fetch_add(it->second.size(), std::memory_order_relaxed);
    return &it->second;
  }
  g_repackMisses.fetch_add(1, std::memory_order_relaxed);
  if (k.src[GX_VA_POS].attrType == GX_DIRECT) g_repackMissDirect.fetch_add(1, std::memory_order_relaxed);
  c.pendingKey = key;
  c.pending = true;
  return nullptr;
}

void remember_repack(const std::vector<u8>& out) {
  RepackCache& c = t_repackCache;
  if (!c.pending) return;
  c.pending = false;
  g_repackMissBytes.fetch_add(out.size(), std::memory_order_relaxed);
  if (c.bytes + out.size() > kRepackCacheBytes) { c.results.clear(); c.bytes = 0; g_repackClears.fetch_add(1, std::memory_order_relaxed); }
  c.results.emplace(c.pendingKey, out);
  c.bytes += out.size();
}
} // namespace

const std::vector<u8>& repack(GXVtxFmt fmt, const u8* vertices, u16 count, u32 srcStride) {
  thread_local std::vector<u8> out;
  // (ArmPlay armplayRepackLayoutCache, 2026-12-25: working the two layouts out again for every draw was ~6% of the Xiaomi's game
  // thread. They depend only on the vertex descriptor, this format's attribute formats and the arrays' strides and byte order, so
  // they are kept per format and worked out again only when one of those changed: the same layouts)
  struct Kept {
    bool valid = false;
    std::array<GXAttrType, MaxVtxAttr> desc{};
    VtxFmt vf{};
    std::array<u8, MaxVtxAttr> stride{};
    std::array<bool, MaxVtxAttr> le{};
    std::array<AttrConfig, MaxVtxAttr> src{}, dst{};
    u32 dstStride = 0;
    u64 layoutHash = 0;
    RepackOps ops;          // (armplayBigRacesRepackOps)
  };
  thread_local std::array<Kept, MaxVtxFmt> kept;
  const bool fmtOk = static_cast<u32>(fmt) < MaxVtxFmt;
  if (fmtOk) {
    Kept& k = kept[fmt];
    bool same = k.valid && std::memcmp(k.desc.data(), g_gxState.vtxDesc.data(), sizeof(k.desc)) == 0 &&
                std::memcmp(&k.vf, &g_gxState.vtxFmts[fmt], sizeof(k.vf)) == 0;
    for (u32 i = 0; same && i < MaxVtxAttr; ++i) same = k.stride[i] == g_gxState.arrays[i].stride && k.le[i] == g_gxState.arrays[i].le;
    if (!same) {
      k.desc = g_gxState.vtxDesc;
      k.vf = g_gxState.vtxFmts[fmt];
      for (u32 i = 0; i < MaxVtxAttr; ++i) { k.stride[i] = g_gxState.arrays[i].stride; k.le[i] = g_gxState.arrays[i].le; }
      k.src = {};
      populate_vertex_layout(k.src, fmt);
      k.dst = k.src;
      k.dstStride = repacked_layout(k.dst);
      k.valid = true;
      k.layoutHash = XXH3_64bits(k.src.data(), sizeof(k.src)) ^ (XXH3_64bits(k.dst.data(), sizeof(k.dst)) * 31u);
      build_repack_ops(k.src, k.dst, k.dstStride, k.ops);
    }
    const auto repackNow = [&] {
      if (k.ops.ok && (g_repackOps.load(std::memory_order_relaxed) || k.ops.keepTypes)) run_repack_ops(k.ops, srcStride, k.dstStride, vertices, count, g_gxState.arrays, out);
      else repack_with_layout(k.src, srcStride, k.dst, k.dstStride, vertices, count, g_gxState.arrays, out);
    };
    // (ArmPlay armplayBigRacesRepackCache, 2026-12-27: at 100 racers repacking was ~40% of the phone's game thread, though most draws
    // repack the very same bytes every frame: the karts' models, the course. The result is kept, keyed by everything it is made
    // from: the layout, the draw's vertex stream, and for every indexed attribute its array and the bytes of it the indices reach.
    // Any change to any of those is a new key, so what's drawn is the same; only the decoding is skipped)
    // (only for draws of 48 vertices or more: the phone's draws were ~77,000 a frame at ~6 vertices each, and for those the key cost
    // more than the decoding it saved)
    constexpr u16 kCacheFrom = 48;
    if (count < kCacheFrom) {
      repackNow();
      return out;
    }
    if (const std::vector<u8>* kept2 = cached_repack(k, fmt, vertices, count, srcStride)) return *kept2;
    repackNow();
    remember_repack(out);
    return out;
  }
  std::array<AttrConfig, MaxVtxAttr> src{};
  populate_vertex_layout(src, fmt);
  auto dst = src;
  const u32 dstStride = repacked_layout(dst);
  if (keep_types()) {          // (armplayBigRacesRepackKeepTypes: only the ops write that layout)
    RepackOps r;
    build_repack_ops(src, dst, dstStride, r);
    run_repack_ops(r, srcStride, dstStride, vertices, count, g_gxState.arrays, out);
    return out;
  }
  repack_with_layout(src, srcStride, dst, dstStride, vertices, count, g_gxState.arrays, out);
  return out;
}

void note_pipeline(u64 sourceHash, u64 repackedHash, u32 srcStride, u32 dstStride) noexcept {
  static std::array<u64, 24> seen{};
  static unsigned reports = 0;
  if (reports >= seen.size()) return;
  for (unsigned i = 0; i < reports; ++i) {
    if (seen[i] == sourceHash) return;
  }
  seen[reports++] = sourceHash;
  Log.info("vertex repack active source={:016x} pipeline={:016x} src_stride={} dst_stride={} report={}/24",
           sourceHash, repackedHash, srcStride, dstStride, reports);
}

} // namespace aurora::gx::vertex_repack

// (armplayBigRacesRepackCache) for the runtime's speed log
extern "C" void AuroraTakeRepackCacheStats(uint64_t* hits, uint64_t* misses, uint64_t* hitBytes, uint64_t* missBytes, uint64_t* clears, uint64_t* missDirect) {
  using namespace aurora::gx::vertex_repack;
  *missDirect = g_repackMissDirect.exchange(0);
  *hits = g_repackHits.exchange(0); *misses = g_repackMisses.exchange(0); *hitBytes = g_repackHitBytes.exchange(0);
  *missBytes = g_repackMissBytes.exchange(0); *clears = g_repackClears.exchange(0);
}

// (armplayBigRacesRepackOps) [video] repack_ops = false: the per-attribute loop again
extern "C" void AuroraSetRepackOps(bool enabled) { aurora::gx::vertex_repack::g_repackOps.store(enabled, std::memory_order_relaxed); }

// (armplayBigRacesRepackKeepTypes) [video] repack_keep_types = true; set before the first draw
extern "C" void AuroraSetRepackKeepTypes(bool enabled) { aurora::gx::vertex_repack::g_keepTypes.store(enabled, std::memory_order_relaxed); }
