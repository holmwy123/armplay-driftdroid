// ArmPlay (armplayBigRacesRankLook, 2026-12-26, user: "rework the 13 and higher to look way more like the originals ... keep their
// special colors, but make them semi-transparent and give it more of the same font"): the position counter's pictures for 13th and up
// are built from the game's own 1st-12th pictures, read from this disc's race HUD archive (Scene/UI/Race_<lang>.szs,
// tt_position_no_st_64x64_NN.tpl) when the first one is needed. Each picture is cut into its digits and its "th" (the bright, coloured
// parts are found as separate shapes; every other pixel, the black outline and the dark 3D side, goes with the nearest shape), and a
// place is put together from those pieces the way the game's own 10th-12th are laid out: the same slanted, see-through, striped
// digits with their outline and the game's "th". The colour by how far up the field the place is (MKW100's idea: gold, silver,
// bronze, green, blue, red) is a tint over the pieces' own shading, so the stripes and the see-through parts stay. Nothing of the
// game is shipped: it is all read from the player's own disc. Without the archive, or if a picture doesn't cut as expected,
// rank_compose.cpp's own drawing is used, as before.

#include "rank_game_look.h"

#include "runtime_log.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

bool ArmPlay_DvdReadWhole(const std::string& dvdPath, std::vector<uint8_t>& out);  // storage/dvd.cpp

namespace {

constexpr int kW = 180, kH = 128;  // the game's position pictures

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // RGBA, straight alpha
    uint8_t* at(int x, int y) { return &px[(size_t(y) * w + x) * 4]; }
    const uint8_t* at(int x, int y) const { return &px[(size_t(y) * w + x) * 4]; }
};

uint32_t Be32(const std::vector<uint8_t>& d, size_t o) { return o + 4 <= d.size() ? (uint32_t(d[o]) << 24) | (uint32_t(d[o + 1]) << 16) | (uint32_t(d[o + 2]) << 8) | d[o + 3] : 0; }
uint16_t Be16(const std::vector<uint8_t>& d, size_t o) { return o + 2 <= d.size() ? uint16_t((d[o] << 8) | d[o + 1]) : 0; }

bool Yaz0(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
    if (in.size() < 16 || in[0] != 'Y' || in[1] != 'a' || in[2] != 'z' || in[3] != '0') { out = in; return true; }
    const uint32_t n = Be32(in, 4);
    out.clear();
    out.reserve(n);
    size_t i = 16;
    while (out.size() < n && i < in.size()) {
        const uint8_t code = in[i++];
        for (int b = 0; b < 8 && out.size() < n; ++b) {
            if (code & (0x80 >> b)) {
                if (i >= in.size()) return false;
                out.push_back(in[i++]);
            } else {
                if (i + 1 >= in.size()) return false;
                const uint8_t b1 = in[i], b2 = in[i + 1];
                i += 2;
                const size_t dist = (size_t(b1 & 0xF) << 8 | b2) + 1;
                size_t len = b1 >> 4;
                if (len == 0) { if (i >= in.size()) return false; len = size_t(in[i++]) + 0x12; } else len += 2;
                if (dist > out.size()) return false;
                for (size_t k = 0; k < len; ++k) out.push_back(out[out.size() - dist]);
            }
        }
    }
    return out.size() == n;
}

// The U8 archive's files whose name ends with `suffix` (names without folders)
std::map<std::string, std::vector<uint8_t>> U8Files(const std::vector<uint8_t>& d, const std::string& suffix) {
    std::map<std::string, std::vector<uint8_t>> out;
    if (Be32(d, 0) != 0x55AA382D) return out;
    const uint32_t root = Be32(d, 4);
    const uint32_t count = Be32(d, root + 8);
    const size_t strings = root + size_t(count) * 12;
    for (uint32_t i = 1; i < count; ++i) {
        const size_t e = root + size_t(i) * 12;
        if (e + 12 > d.size() || d[e] != 0) continue;
        const uint32_t nameOff = (uint32_t(d[e + 1]) << 16) | (uint32_t(d[e + 2]) << 8) | d[e + 3];
        const uint32_t off = Be32(d, e + 4), size = Be32(d, e + 8);
        std::string name;
        for (size_t k = strings + nameOff; k < d.size() && d[k]; ++k) name.push_back(char(d[k]));
        if (name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0 && off + size <= d.size())
            out[name] = std::vector<uint8_t>(d.begin() + off, d.begin() + off + size);
    }
    return out;
}

void Rgb5a3(uint16_t v, uint8_t* p) {
    if (v & 0x8000) { p[0] = uint8_t(((v >> 10) & 31) * 255 / 31); p[1] = uint8_t(((v >> 5) & 31) * 255 / 31); p[2] = uint8_t((v & 31) * 255 / 31); p[3] = 255; }
    else { p[3] = uint8_t(((v >> 12) & 7) * 255 / 7); p[0] = uint8_t(((v >> 8) & 15) * 17); p[1] = uint8_t(((v >> 4) & 15) * 17); p[2] = uint8_t((v & 15) * 17); }
}

// A one-image TPL in RGB5A3 (format 5) or RGBA8 (6)
bool Tpl(const std::vector<uint8_t>& d, Image& im) {
    if (Be32(d, 0) != 0x0020AF30 || Be32(d, 4) < 1) return false;
    const uint32_t table = Be32(d, 8), header = Be32(d, table);
    im.h = Be16(d, header); im.w = Be16(d, header + 2);
    const uint32_t fmt = Be32(d, header + 4), data = Be32(d, header + 8);
    if (im.w <= 0 || im.h <= 0 || im.w > 512 || im.h > 512) return false;
    im.px.assign(size_t(im.w) * im.h * 4, 0);
    size_t p = data;
    if (fmt == 5) {
        for (int by = 0; by < im.h; by += 4) for (int bx = 0; bx < im.w; bx += 4) for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x, p += 2) {
            if (p + 2 > d.size()) return false;
            if (by + y < im.h && bx + x < im.w) Rgb5a3(Be16(d, p), im.at(bx + x, by + y));
        }
        return true;
    }
    if (fmt == 6) {
        for (int by = 0; by < im.h; by += 4) for (int bx = 0; bx < im.w; bx += 4) {
            if (p + 64 > d.size()) return false;
            for (int k = 0; k < 16; ++k) {
                const int x = bx + (k & 3), y = by + (k >> 2);
                if (x < im.w && y < im.h) { uint8_t* q = im.at(x, y); q[3] = d[p + 2 * k]; q[0] = d[p + 2 * k + 1]; q[1] = d[p + 32 + 2 * k]; q[2] = d[p + 32 + 2 * k + 1]; }
            }
            p += 64;
        }
        return true;
    }
    return false;
}

// 8-neighbour distance (in steps, up to `cap`) from every pixel to the nearest `true` one
std::vector<uint8_t> StepsTo(const std::vector<uint8_t>& mask, int w, int h, int cap) {
    std::vector<uint8_t> d(mask.size(), uint8_t(cap + 1));
    std::deque<int> q;
    for (size_t i = 0; i < mask.size(); ++i) if (mask[i]) { d[i] = 0; q.push_back(int(i)); }
    while (!q.empty()) {
        const int i = q.front(); q.pop_front();
        if (d[i] >= cap) continue;
        const int cx = i % w, cy = i / w;
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
            const int x = cx + dx, y = cy + dy;
            if (x < 0 || y < 0 || x >= w || y >= h) continue;
            uint8_t& o = d[size_t(y) * w + x];
            if (o > d[i] + 1) { o = uint8_t(d[i] + 1); q.push_back(y * w + x); }
        }
    }
    return d;
}

// The picture's pieces, left to right: each a full-height strip. A piece is its coloured face (a bright shape), the black outline
// round it (4 px) and its dark 3D side (the outline moved down 8 px and right 3 px). Where the game drew the next character over a
// piece's outline or side (the "th" over the 0 of 10th), that part is drawn again in the game's black and grey, so every digit is
// whole wherever it is put (user 2026-12-27: corners were cut off). The suffix letters keep only their own outline and side.
std::vector<Image> Pieces(const Image& im, bool shapeOnly = false) {
    const int w = im.w, h = im.h;
    const size_t n = size_t(w) * h;
    std::vector<int> label(n, 0);
    std::vector<int> sizes{0};
    std::vector<int> minX{0};
    auto bright = [&](int x, int y) { const uint8_t* p = im.at(x, y); return std::max({p[0], p[1], p[2]}) > 110 && p[3] > 30; };
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        if (label[size_t(y) * w + x] || !bright(x, y)) continue;
        const int id = int(sizes.size());
        sizes.push_back(0); minX.push_back(x);
        std::deque<std::pair<int, int>> q{{x, y}};
        label[size_t(y) * w + x] = id;
        while (!q.empty()) {
            auto [cx, cy] = q.front(); q.pop_front();
            ++sizes[id]; minX[id] = std::min(minX[id], cx);
            const int nx[4] = {cx + 1, cx - 1, cx, cx}, ny[4] = {cy, cy, cy + 1, cy - 1};
            for (int k = 0; k < 4; ++k) {
                if (nx[k] < 0 || ny[k] < 0 || nx[k] >= w || ny[k] >= h) continue;
                int& l = label[size_t(ny[k]) * w + nx[k]];
                if (!l && bright(nx[k], ny[k])) { l = id; q.push_back({nx[k], ny[k]}); }
            }
        }
    }
    std::vector<int> keep;
    for (int id = 1; id < int(sizes.size()); ++id) if (sizes[id] > 80) keep.push_back(id); else for (int& l : label) if (l == id) l = 0;
    std::sort(keep.begin(), keep.end(), [&](int a, int b) { return minX[a] < minX[b]; });
    const size_t count = keep.size();
    // each piece's face, outline ring and whole shape (ring and side)
    std::vector<std::vector<uint8_t>> face(count), ring(count), shape(count), toFace(count);
    for (size_t k = 0; k < count; ++k) {
        face[k].assign(n, 0);
        for (size_t i = 0; i < n; ++i) face[k][i] = label[i] == keep[k];
        toFace[k] = StepsTo(face[k], w, h, 8);
        ring[k].assign(n, 0);
        for (size_t i = 0; i < n; ++i) ring[k][i] = toFace[k][i] <= 4;
        shape[k] = ring[k];
        for (int t = 1; t <= 8; ++t) {
            const int dx = (3 * t + 4) / 8, dy = t;
            for (int y = dy; y < h; ++y) for (int x = dx; x < w; ++x)
                if (ring[k][size_t(y - dy) * w + (x - dx)]) shape[k][size_t(y) * w + x] = 1;
        }
    }
    // who owns each visible pixel: the nearest face; then the 3D sides, the outlines and the faces, each later piece over an earlier one
    std::vector<int> owner(label);
    {
        std::deque<int> q;
        for (size_t i = 0; i < n; ++i) if (owner[i]) q.push_back(int(i));
        while (!q.empty()) {
            const int i = q.front(); q.pop_front();
            const int cx = i % w, cy = i / w;
            for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
                const int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= w || y >= h) continue;
                int& o = owner[size_t(y) * w + x];
                if (!o) { o = owner[i]; q.push_back(y * w + x); }
            }
        }
    }
    auto visible = [&](size_t i) { return im.px[i * 4 + 3] != 0; };
    for (size_t i = 0; i < n; ++i) if (!visible(i)) owner[i] = 0;
    for (size_t k = 0; k < count; ++k) for (size_t i = 0; i < n; ++i) if (shape[k][i] && visible(i)) owner[i] = keep[k];
    for (size_t k = 0; k < count; ++k) for (size_t i = 0; i < n; ++i) if (ring[k][i] && visible(i)) owner[i] = keep[k];
    for (size_t k = 0; k < count; ++k) for (size_t i = 0; i < n; ++i) if (face[k][i]) owner[i] = keep[k];
    std::vector<Image> out;
    for (size_t k = 0; k < count; ++k) {
        const bool letter = count >= 2 && k + 2 >= count;          // the suffix's two letters are the last two pieces
        std::vector<uint8_t> inside(n, 0);
        for (size_t i = 0; i < n; ++i) inside[i] = !shape[k][i];
        const std::vector<uint8_t> toOutside = StepsTo(inside, w, h, 3);
        Image full;
        full.w = w; full.h = h;
        full.px.assign(n * 4, 0);
        for (size_t i = 0; i < n; ++i) {
            if (owner[i] == keep[k] && (!(letter || shapeOnly) || shape[k][i])) {
                std::copy_n(&im.px[i * 4], 4, &full.px[i * 4]);
            } else if (shape[k][i] && visible(i)) {          // covered by another character in the game's picture: drawn again
                const bool black = toOutside[i] <= 2 || toFace[k][i] <= 4;
                const uint8_t c[4] = {uint8_t(black ? 3 : 60), uint8_t(black ? 3 : 60), uint8_t(black ? 2 : 58), 255};
                std::copy_n(c, 4, &full.px[i * 4]);
            }
        }
        int x0 = w, x1 = -1;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) if (full.at(x, y)[3]) { x0 = std::min(x0, x); x1 = std::max(x1, x); }
        if (x1 < x0) continue;
        Image piece;
        piece.w = x1 - x0 + 1; piece.h = h;
        piece.px.assign(size_t(piece.w) * h * 4, 0);
        for (int y = 0; y < h; ++y) std::copy_n(full.at(x0, y), size_t(piece.w) * 4, piece.at(0, y));
        out.push_back(std::move(piece));
    }
    return out;
}

std::mutex g_mutex;
int g_state = 0;  // 0 not tried, 1 ready, -1 not available

// A piece's coloured fill, row by row (for spacing by shape, as the game spaces its own: about 5 px between the fills)
struct Fill {
    std::vector<int> left, right;  // per row, -1 when the row has none
    int bottom = 0;
};
Fill FillOf(const Image& im) {
    Fill f;
    f.left.assign(im.h, -1); f.right.assign(im.h, -1);
    for (int y = 0; y < im.h; ++y) for (int x = 0; x < im.w; ++x) {
        const uint8_t* p = im.at(x, y);
        if (std::max({p[0], p[1], p[2]}) > 110 && p[3] > 30) { if (f.left[y] < 0) f.left[y] = x; f.right[y] = x; f.bottom = std::max(f.bottom, y); }
    }
    return f;
}
std::map<char, Fill> g_fill;
int g_baseline = 0;          // the digits' fills all end on this row (the median of the game's own)
float g_scale2 = 1, g_scale3 = 1;  // one size for every two-digit place and one for every three-digit place (user 2026-12-27: consistent sizes)
std::map<char, Image> g_glyph;  // '0'..'9'; suffix letters: 't' 'h' (4th), 's' 'T' (1st's s and t), 'n' 'd' (2nd), 'r' 'D' (3rd)

struct Rgb { float r, g, b; };
Rgb TierColour(uint32_t place, uint32_t racers) {
    const float f = racers ? float(place) / float(racers) : 1.0f;
    if (f <= 0.1f) return {255 / 255.f, 200 / 255.f, 40 / 255.f};   // gold
    if (f <= 0.2f) return {200 / 255.f, 210 / 255.f, 225 / 255.f};  // silver
    if (f <= 0.3f) return {215 / 255.f, 130 / 255.f, 70 / 255.f};   // bronze
    if (f <= 0.5f) return {70 / 255.f, 215 / 255.f, 80 / 255.f};    // green
    if (f <= 0.8f) return {60 / 255.f, 170 / 255.f, 255 / 255.f};   // blue
    return {255 / 255.f, 70 / 255.f, 70 / 255.f};                   // red
}

// The tint (Tint below): the black outline and the white rim along it stay, the striped fill takes the colour. The rim is
// the bright, grey pixels within 4 px of the outline; the silver shine inside the game's "2nd" is grey too but further in, so it takes
// the colour as well (user 2026-12-27: 22nd, 23rd, 112th were half silver)
// Distance (8 neighbours, up to 5) of each pixel from the outline or the outside.
std::vector<uint8_t> EdgeDistance(const Image& src) {
    const int w = src.w, h = src.h;
    auto lum = [&](const uint8_t* p) { return (0.3f * p[0] + 0.59f * p[1] + 0.11f * p[2]) / 255.f; };
    std::vector<uint8_t> dist(size_t(w) * h, 255);
    std::deque<int> q;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const uint8_t* p = src.at(x, y);
        if (p[3] < 40 || lum(p) < 0.15f) { dist[size_t(y) * w + x] = 0; q.push_back(y * w + x); }
    }
    while (!q.empty()) {
        const int i = q.front(); q.pop_front();
        const int cx = i % w, cy = i / w, d = dist[i];
        if (d >= 5) continue;
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
            const int x = cx + dx, y = cy + dy;
            if (x < 0 || y < 0 || x >= w || y >= h) continue;
            uint8_t& o = dist[size_t(y) * w + x];
            if (o > d + 1) { o = uint8_t(d + 1); q.push_back(y * w + x); }
        }
    }
    return dist;
}

// The rows of a piece's fill (away from its outline), top and bottom; false when it has none.
bool FillRows(const Image& src, const std::vector<uint8_t>& dist, int& top, int& bottom) {
    top = src.h; bottom = -1;
    for (int y = 0; y < src.h; ++y) for (int x = 0; x < src.w; ++x) {
        const uint8_t* p = src.at(x, y);
        const float L = (0.3f * p[0] + 0.59f * p[1] + 0.11f * p[2]) / 255.f;
        if (p[3] >= 40 && L >= 0.2f && dist[size_t(y) * src.w + x] > 4) { top = std::min(top, y); bottom = std::max(bottom, y); }
    }
    return bottom > top;
}

// armplayBigRacesRankEvenTint: one shading for every piece. The pieces come from places the game paints differently (the 2 and the
// "nd" from silver 2nd with its shine, the 3 and "rd" from bronze 3rd, "st" from gold 1st, the rest from the striped 4th-12th), and
// tinted from their own shading the same colour came out yellow with a fade on one character and orange on the next (user
// 2026-12-27, twice). Every piece's fill now takes the stripes of the game's 4th, row by row over its own height, so all characters
// of a place look alike; the black outline and the white rim along it stay each piece's own.
// (armplayBigRacesRankSmoothStripes, 2026-12-27; user: the made-up places looked pixelated) the 4th's fill shading row by row at its own
// full height, not in 48 bins: binned, every bin was one flat band and the next a step, so the stripes came out as blocky steps.
// A piece of another height reads it with linear interpolation between rows
const std::vector<float>* Stripes() {
    static std::vector<float> rows;
    static bool made = false, ok = false;
    if (made) return ok ? &rows : nullptr;
    made = true;
    const auto four = g_glyph.find('4');
    if (four == g_glyph.end()) return nullptr;
    const Image& g = four->second;
    const std::vector<uint8_t> dist = EdgeDistance(g);
    int top = 0, bottom = 0;
    if (!FillRows(g, dist, top, bottom)) return nullptr;
    const int count = bottom - top + 1;
    std::vector<double> sum(size_t(count), 0.0);
    std::vector<int> n(size_t(count), 0);
    for (int y = top; y <= bottom; ++y) for (int x = 0; x < g.w; ++x) {
        const uint8_t* p = g.at(x, y);
        const float L = (0.3f * p[0] + 0.59f * p[1] + 0.11f * p[2]) / 255.f;
        if (p[3] < 40 || L < 0.2f || dist[size_t(y) * g.w + x] <= 4) continue;
        sum[size_t(y - top)] += L; ++n[size_t(y - top)];
    }
    rows.assign(size_t(count), 0.f);
    double all = 0; int used = 0;
    for (int i = 0; i < count; ++i) if (n[size_t(i)]) { rows[size_t(i)] = float(sum[size_t(i)] / n[size_t(i)]); all += rows[size_t(i)]; ++used; }
    if (!used) return nullptr;
    for (int i = 0; i < count; ++i) if (!n[size_t(i)]) rows[size_t(i)] = i ? rows[size_t(i) - 1] : float(all / used);
    constexpr float kFillLuminance = 0.62f;
    const float k = kFillLuminance / float(all / used);
    for (float& r : rows) r = std::clamp(r * k, 0.f, 1.f);
    ok = true;
    return &rows;
}
// the shading at row y of a piece whose fill runs from top to bottom
float StripeAt(const std::vector<float>& rows, int y, int top, int bottom) {
    const float f = std::clamp(float(y - top) / float(std::max(1, bottom - top)), 0.f, 1.f) * float(rows.size() - 1);
    const size_t i = size_t(f);
    const float t = f - float(i);
    return i + 1 < rows.size() ? rows[i] * (1 - t) + rows[i + 1] * t : rows.back();
}

Image Tint(const Image& src, Rgb c) {
    Image im = src;
    const int w = im.w, h = im.h;
    const std::vector<uint8_t> dist = EdgeDistance(src);
    const std::vector<float>* stripes = Stripes();
    int top = 0, bottom = 0;
    const bool rows = stripes && FillRows(src, dist, top, bottom);
    for (int y = 0; y < h; ++y) {
        const float rowShade = rows ? StripeAt(*stripes, y, top, bottom) : 0.f;
        for (int x = 0; x < w; ++x) {
            uint8_t* p = im.at(x, y);
            const float r = p[0] / 255.f, g = p[1] / 255.f, b = p[2] / 255.f;
            const float mx = std::max({r, g, b}), mn = std::min({r, g, b});
            const float sat = mx > 0 ? (mx - mn) / std::max(mx, 1e-6f) : 0.f;
            const float L = 0.3f * r + 0.59f * g + 0.11f * b;
            const float shade = rows ? rowShade : L;
            const float t = std::clamp(shade * 1.25f, 0.f, 1.f);
            const float k = std::clamp(0.35f + t, 0.f, 1.3f), hi = std::clamp(t - 0.8f, 0.f, 1.f) * 0.8f;
            const float nr = std::clamp(c.r * k + hi, 0.f, 1.f), ng = std::clamp(c.g * k + hi, 0.f, 1.f), nb = std::clamp(c.b * k + hi, 0.f, 1.f);
            const float nearEdge = std::clamp((5.5f - float(dist[size_t(y) * w + x])) / 2.f, 0.f, 1.f);          // (armplayBigRacesRankSmoothStripes: eased over 2 px, not a step)
            const float rim = nearEdge * std::clamp((L - 0.75f) / 0.08f, 0.f, 1.f) * std::clamp((0.35f - sat) / 0.15f, 0.f, 1.f);
            const float wgt = std::clamp((L - 0.12f) / 0.08f, 0.f, 1.f) * (1.f - rim);
            p[0] = uint8_t(std::lround((r * (1 - wgt) + nr * wgt) * 255));
            p[1] = uint8_t(std::lround((g * (1 - wgt) + ng * wgt) * 255));
            p[2] = uint8_t(std::lround((b * (1 - wgt) + nb * wgt) * 255));
        }
    }
    return im;
}

const char* SuffixFor(uint32_t place) {
    // as English has it: 21st, 22nd, 23rd, but 11th-13th, 111th-113th (the game's own letters from 1st, 2nd, 3rd, 4th)
    const uint32_t last2 = place % 100, last = place % 10;
    return (last2 >= 11 && last2 <= 13) ? "th" : last == 1 ? "sT" : last == 2 ? "nd" : last == 3 ? "rD" : "th";
}

struct Placed { char ch; int x, dy; };
// Where each character of `place` goes: the digits' fills on one bottom line, each character as close to the one before as the game
// puts its own (5 px between fills, 4 before the suffix); `width` the whole width, from x = 0
std::vector<Placed> Layout(uint32_t place, int& width) {
    std::string text = std::to_string(place);
    const size_t digits = text.size();
    text += SuffixFor(place);
    std::vector<Placed> out;
    for (size_t k = 0; k < text.size(); ++k) {
        const char ch = text[k];
        const int dy = k < digits ? g_baseline - g_fill[ch].bottom : 0;
        int x = 0;
        if (k > 0) {
            const Placed& prev = out.back();
            const Fill& a = g_fill[prev.ch];
            const Fill& b = g_fill[ch];
            const int want = k == digits ? 4 : 5;
            int need = INT32_MIN;
            for (int y = 0; y < kH; ++y) {
                const int ya = y - prev.dy, yb = y - dy;
                if (ya < 0 || ya >= kH || yb < 0 || yb >= kH || a.right[ya] < 0 || b.left[yb] < 0) continue;
                need = std::max(need, prev.x + a.right[ya] + want - b.left[yb]);
            }
            x = need == INT32_MIN ? prev.x + g_glyph[prev.ch].w : need;
        }
        out.push_back({ch, x, dy});
    }
    int lo = 0, hi = 0;
    for (const Placed& p : out) { lo = std::min(lo, p.x); hi = std::max(hi, p.x + g_glyph[p.ch].w); }
    for (Placed& p : out) p.x -= lo;
    width = hi - lo;
    return out;
}

bool LoadLocked() {
    static const char* const kLangs[] = {"U", "E", "M", "Q", "F", "G", "I", "S", "J", "K", "D", "P", "R"};
    std::vector<uint8_t> raw, archive;
    std::string used;
    for (const char* l : kLangs) {
        const std::string path = std::string("/Scene/UI/Race_") + l + ".szs";
        if (ArmPlay_DvdReadWhole(path, raw)) { used = path; break; }
    }
    if (used.empty()) { RT_LOGF("rank-look", "no race HUD archive on the disc: the drawn icons stay\n"); return false; }
    if (!Yaz0(raw, archive)) { RT_LOGF("rank-look", "%s did not unpack\n", used.c_str()); return false; }
    const auto files = U8Files(archive, ".tpl");
    auto picture = [&](int n, Image& im) {
        char name[48];
        std::snprintf(name, sizeof(name), "tt_position_no_st_64x64_%02d.tpl", n);
        const auto it = files.find(name);
        return it != files.end() && Tpl(it->second, im) && im.w == kW && im.h == kH;
    };
    std::array<std::vector<Image>, 13> pieces;
    for (int n = 1; n <= 12; ++n) {
        Image im;
        if (!picture(n, im)) { RT_LOGF("rank-look", "%s: no picture for place %d: the drawn icons stay\n", used.c_str(), n); return false; }
        pieces[n] = Pieces(im);
    }
    if (const char* dump = std::getenv("ARMPLAY_RANK_DUMP")) {   // (test) each place's pieces as raw RGBA, "<w>x<h>" in the name
        for (int n = 1; n <= 12; ++n) {
            RT_LOGF("rank-look", "place %d: %zu pieces\n", n, pieces[n].size());
            for (size_t i = 0; i < pieces[n].size(); ++i) {
                const Image& p = pieces[n][i];
                char name[256];
                std::snprintf(name, sizeof(name), "%s/piece%02d_%zu_%dx%d.rgba", dump, n, i, p.w, p.h);
                if (FILE* f = std::fopen(name, "wb")) { std::fwrite(p.px.data(), 1, p.px.size(), f); std::fclose(f); }
            }
            Image whole;
            if (picture(n, whole)) {
                char name[256];
                std::snprintf(name, sizeof(name), "%s/place%02d_%dx%d.rgba", dump, n, whole.w, whole.h);
                if (FILE* f = std::fopen(name, "wb")) { std::fwrite(whole.px.data(), 1, whole.px.size(), f); std::fclose(f); }
            }
        }
    }
    // the cuts as the game's pictures have them: a digit (two for 10th-12th, which overlap in 12th), then the suffix's two letters
    const bool ok = pieces[1].size() == 3 && pieces[2].size() == 3 && pieces[3].size() == 3 && pieces[4].size() == 3 && pieces[10].size() == 4 && pieces[11].size() == 4;
    for (int n = 5; n <= 9 && ok; ++n) if (pieces[n].size() != 3) { RT_LOGF("rank-look", "place %d cut into %zu pieces: the drawn icons stay\n", n, pieces[n].size()); return false; }
    if (!ok) { RT_LOGF("rank-look", "the pictures did not cut as expected: the drawn icons stay\n"); return false; }
    g_glyph['1'] = pieces[11][0];
    g_glyph['0'] = pieces[10][1];
    // (armplayBigRacesRank2From12th, user 2026-12-28: "the 2 just looks off" in 250th) the 2 from 12th, striped like the other digits
    // and whole there (it is drawn over the 1); silver 2nd's 2 has the shine and lost its lower right corner to the "n" in the cut
    // In 12th the 1 and the 2 touch, so they cut as one piece: the 1's face (11th's first 1, found where it matches best) is taken out
    // of the picture and the rest cut again, each piece only its own shape (no outline left over from the 1)
    bool two12 = false;
    if (Image twelve; picture(12, twelve)) {
        const Image& one = pieces[11][0];
        auto bright = [](const Image& im, int x, int y) { const uint8_t* p = im.at(x, y); return std::max({p[0], p[1], p[2]}) > 110 && p[3] > 30; };
        int best = INT32_MIN, bx = 0, by = 0;
        for (int dy = -6; dy <= 6; ++dy) for (int dx = 0; dx + one.w <= twelve.w && dx <= 80; ++dx) {
            int score = 0;
            for (int y = 0; y < one.h; ++y) {
                const int ty = y + dy;
                if (ty < 0 || ty >= twelve.h) continue;
                for (int x = 0; x < one.w; ++x) if (bright(one, x, y)) score += bright(twelve, x + dx, ty) ? 1 : -1;
            }
            if (score > best) { best = score; bx = dx; by = dy; }
        }
        for (int y = 0; y < one.h; ++y) for (int x = 0; x < one.w; ++x) {
            const int ty = y + by, tx = x + bx;
            if (ty >= 0 && ty < twelve.h && bright(one, x, y) && bright(twelve, tx, ty)) twelve.at(tx, ty)[3] = 0;
        }
        std::vector<Image> cut = Pieces(twelve, true);
        if (cut.size() == 3) {
            // the 1 is drawn over the 2's left side in 12th: that side comes from 2nd's 2 (the same shape at the same size, whole on its
            // left; its lower right corner was under the "n"), found where its face matches best, warmed to the 12th's colours so the
            // tint treats it the same (the silver's white rim would stay white)
            Image two = cut[0];
            const Image& silver = pieces[2][0];
            int sBest = INT32_MIN, sx = 0, sy = 0;
            for (int dy = -6; dy <= 6; ++dy) for (int dx = -20; dx <= 20; ++dx) {
                int score = 0;
                for (int y = 0; y < silver.h; ++y) for (int x = 0; x < silver.w; ++x) {
                    const int tx = x + dx, ty = y + dy;
                    if (!bright(silver, x, y) || tx < 0 || ty < 0 || tx >= two.w || ty >= two.h) continue;
                    score += bright(two, tx, ty) ? 1 : -1;
                }
                if (score > sBest) { sBest = score; sx = dx; sy = dy; }
            }
            const int seam = two.w * 46 / 100;
            for (int y = 0; y < two.h; ++y) for (int x = 0; x < seam; ++x) {
                uint8_t* o = two.at(x, y);
                const int fx = x - sx, fy = y - sy;
                if (fx < 0 || fy < 0 || fx >= silver.w || fy >= silver.h) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
                const uint8_t* p = silver.at(fx, fy);
                o[0] = p[0]; o[1] = uint8_t(p[1] * 0.85f); o[2] = uint8_t(p[2] * 0.45f); o[3] = p[3];
            }
            RT_LOGF("rank-look", "the 2: 12th's, its left from 2nd's (at %d,%d, match %d)\n", sx, sy, sBest);
            cut[0] = std::move(two);
            g_glyph['2'] = cut[0]; two12 = true;
        }
        RT_LOGF("rank-look", "12th without its 1 (at %d,%d, match %d): %zu pieces\n", bx, by, best, cut.size());
        if (const char* dump = std::getenv("ARMPLAY_RANK_DUMP"); dump && two12) {
            char name[256];
            std::snprintf(name, sizeof(name), "%s/two12_%dx%d.rgba", dump, cut[0].w, cut[0].h);
            if (FILE* f = std::fopen(name, "wb")) { std::fwrite(cut[0].px.data(), 1, cut[0].px.size(), f); std::fclose(f); }
        }
    }
    if (!two12) g_glyph['2'] = pieces[2][0];
    RT_LOGF("rank-look", "the 2 from %s\n", two12 ? "12th" : "2nd");
    g_glyph['3'] = pieces[3][0];
    for (int n = 4; n <= 9; ++n) g_glyph[char('0' + n)] = pieces[n][0];
    g_glyph['t'] = pieces[4][1];
    g_glyph['h'] = pieces[4][2];
    g_glyph['s'] = pieces[1][1];
    g_glyph['T'] = pieces[1][2];
    g_glyph['n'] = pieces[2][1];
    g_glyph['d'] = pieces[2][2];
    g_glyph['r'] = pieces[3][1];
    g_glyph['D'] = pieces[3][2];
    for (const auto& [ch, im] : g_glyph) g_fill[ch] = FillOf(im);
    std::vector<int> bottoms;
    for (char ch = '0'; ch <= '9'; ++ch) bottoms.push_back(g_fill[ch].bottom);
    std::sort(bottoms.begin(), bottoms.end());
    g_baseline = bottoms[bottoms.size() / 2];
    int widest2 = 1, widest3 = 1, w = 0;
    for (uint32_t n = 13; n <= 99; ++n) { Layout(n, w); widest2 = std::max(widest2, w); }
    for (uint32_t n = 100; n <= 255; ++n) { Layout(n, w); widest3 = std::max(widest3, w); }
    g_scale2 = std::min(1.0f, float(kW - 6) / float(widest2));
    g_scale3 = std::min(1.0f, float(kW - 6) / float(widest3));
    RT_LOGF("rank-look", "position icons past 12th are put together from the game's own pictures (%s); two-digit places at %.0f%%, three-digit at %.0f%% of the game's size\n",
            used.c_str(), g_scale2 * 100, g_scale3 * 100);
    return true;
}

} // namespace

namespace RankGameLook {

bool Ready() {
    std::lock_guard lock(g_mutex);
    if (g_state == 0) g_state = LoadLocked() ? 1 : -1;
    return g_state == 1;
}

// The composed place at the game's own size, as wide as it needs (`width`), 128 high (for a wider picture box: armplayBigRacesRankWide)
std::vector<uint8_t> RgbaWide(uint32_t place, uint32_t racers, int& width) {
    width = 0;
    if (!Ready() || place == 0) return {};
    std::vector<uint8_t> canvasPx;
    int canvasW = 0;
    {
        const Rgb colour = TierColour(place, racers);
        int w = 0;
        const std::vector<Placed> placed = Layout(place, w);
        canvasW = w + 8;
        canvasPx.assign(size_t(canvasW) * kH * 4, 0);
        for (const Placed& pl : placed) {
            const Image p = Tint(g_glyph[pl.ch], colour);
            for (int y = 0; y < kH; ++y) {
                const int sy = y - pl.dy;
                if (sy < 0 || sy >= kH) continue;
                for (int px = 0; px < p.w; ++px) {
                    const uint8_t* s = p.at(px, sy);
                    if (!s[3]) continue;
                    uint8_t* d = &canvasPx[(size_t(y) * canvasW + 4 + pl.x + px) * 4];
                    const float a = s[3] / 255.f;
                    for (int k = 0; k < 3; ++k) d[k] = uint8_t(std::lround(s[k] * a + d[k] * (1 - a)));
                    d[3] = std::max(d[3], s[3]);
                }
            }
        }
    }
    width = canvasW;
    return canvasPx;
}

std::vector<uint8_t> Rgba(uint32_t place, uint32_t racers) {
    if (!Ready() || place == 0) return {};
    const Rgb colour = TierColour(place, racers);
    int width = 0;
    const std::vector<Placed> placed = Layout(place, width);
    Image canvas;
    canvas.w = width + 8; canvas.h = kH;
    canvas.px.assign(size_t(canvas.w) * kH * 4, 0);
    for (const Placed& pl : placed) {          // later characters over earlier ones, as in the game's own 10th-12th
        const Image p = Tint(g_glyph[pl.ch], colour);
        for (int y = 0; y < kH; ++y) {
            const int sy = y - pl.dy;
            if (sy < 0 || sy >= kH) continue;
            for (int px = 0; px < p.w; ++px) {
                const uint8_t* s = p.at(px, sy);
                if (!s[3]) continue;
                uint8_t* d = canvas.at(4 + pl.x + px, y);
                const float a = s[3] / 255.f;
                for (int k = 0; k < 3; ++k) d[k] = uint8_t(std::lround(s[k] * a + d[k] * (1 - a)));
                d[3] = std::max(d[3], s[3]);
            }
        }
    }
    const size_t digitCount = std::to_string(place).size();
    const float size = std::min(digitCount <= 2 ? g_scale2 : g_scale3, float(kW) / float(canvas.w));
    // into the game's 180x128: centred, on the bottom line, at the size for its number of digits (evenly in both directions: narrowing
    // only the width made the digits thinner than the game's own)
    std::vector<uint8_t> out(size_t(kW) * kH * 4, 0);
    const float scale = 1.0f / size;          // source pixels per output pixel: one size for all two-digit places, one for three
    const int outW = int(std::lround(canvas.w / scale)), outH = int(std::lround(kH / scale));
    const int offX = (kW - outW) / 2, offY = kH - outH;
    for (int oy = 0; oy < outH; ++oy) for (int ox = 0; ox < outW; ++ox) {
        const float x0 = ox * scale, x1 = (ox + 1) * scale, y0 = oy * scale, y1 = (oy + 1) * scale;
        float acc[4] = {}, wsum = 0;
        for (int sy = int(y0); sy < int(std::ceil(y1)) && sy < kH; ++sy) {
            const float wy = std::min(y1, float(sy + 1)) - std::max(y0, float(sy));
            if (wy <= 0) continue;
            for (int sx = int(x0); sx < int(std::ceil(x1)) && sx < canvas.w; ++sx) {
                const float wx = std::min(x1, float(sx + 1)) - std::max(x0, float(sx));
                if (wx <= 0) continue;
                const float wgt = wx * wy;
                const uint8_t* s = canvas.at(sx, sy);
                const float a = s[3] / 255.f;
                for (int k = 0; k < 3; ++k) acc[k] += s[k] * a * wgt;
                acc[3] += s[3] * wgt;
                wsum += wgt;
            }
        }
        const int dx = ox + offX, dy = oy + offY;
        if (dx < 0 || dx >= kW || dy < 0 || dy >= kH || wsum <= 0 || acc[3] <= 0) continue;
        uint8_t* d = &out[(size_t(dy) * kW + dx) * 4];
        const float alpha = acc[3] / wsum;
        for (int k = 0; k < 3; ++k) d[k] = uint8_t(std::clamp(acc[k] / wsum / (alpha / 255.f), 0.f, 255.f));
        d[3] = uint8_t(std::clamp(alpha, 0.f, 255.f));
    }
    return out;
}

} // namespace RankGameLook
