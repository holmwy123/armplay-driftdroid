// (ArmPlay big races, armplayBigRacesHudSort, 2026-12-27: ported unchanged from MKW100)
// mkw100: the draw-order sort of a control with many children, without the n^2 comparisons.
//
// ControlGroup::Draw (0x805C2948) selection-sorts its children by z (UIControl +0x7C, lowest first)
// every time it draws, then calls each child's Draw. With a minimap head per racer that is the one
// part of the HUD that grows with the square of the racer count: 2.4 ms a frame at 1024 racers.
//
// From kDrawOrderFew up this does the same in O(n log n), or O(n) when they are in order already.
// The result is the game's own order, equal z included: a selection sort swaps, so children with
// the same z can change places, and those swaps are followed exactly.
//
// Tests: MKW100_TEST_OLD_LOOPS=1 keeps the game's loop; MKW100_TEST_VERIFY_LOOPS=1 compares each order
// with a plain selection sort.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kDrawOrderChildren = 0x4;      // ControlGroup: UIControl**
constexpr uint32_t kDrawOrderCount = 0x10;   // s32
constexpr uint32_t kDrawOrderZ = 0x7C;       // UIControl: float
constexpr uint32_t kDrawOrderVtableDraw = 0x14;
constexpr uint32_t kDrawOrderFew = 16;    // below: the game's own loop
constexpr uint32_t kDrawOrderMax = 0x10000;

struct DrawOrderChild { uint32_t control; float z; };

std::vector<DrawOrderChild> g_drawOrderChildren;
std::vector<int> g_drawOrderLowest;  // tournament tree over the places: the first place with the lowest z

int DrawOrder_Lower(int left, int right) {  // `left` is the earlier place and keeps a tie
    if (left < 0) return right;
    if (right < 0) return left;
    return g_drawOrderChildren[right].z < g_drawOrderChildren[left].z ? right : left;
}

// The order the game's selection sort leaves: for each place in turn, the first child with the
// lowest z from there on changes places with it.
void DrawOrder_Select() {
    const int n = int(g_drawOrderChildren.size());
    const int leaves = int(std::bit_ceil(unsigned(n)));
    g_drawOrderLowest.assign(size_t(leaves) * 2, -1);
    for (int i = 0; i < n; ++i) g_drawOrderLowest[leaves + i] = i;
    for (int i = leaves - 1; i >= 1; --i) g_drawOrderLowest[i] = DrawOrder_Lower(g_drawOrderLowest[2 * i], g_drawOrderLowest[2 * i + 1]);
    const auto update = [&](int place) {
        for (int i = (leaves + place) / 2; i >= 1; i /= 2) g_drawOrderLowest[i] = DrawOrder_Lower(g_drawOrderLowest[2 * i], g_drawOrderLowest[2 * i + 1]);
    };
    for (int i = 0; i < n - 1; ++i) {
        const int lowest = g_drawOrderLowest[1];
        g_drawOrderLowest[leaves + i] = -1;  // place i is done
        if (lowest != i) {
            std::swap(g_drawOrderChildren[i], g_drawOrderChildren[lowest]);
            update(lowest);
        }
        update(i);
    }
}

void DrawOrder_Verify(std::vector<DrawOrderChild> before) {
    static uint64_t checked = 0, wrong = 0;
    const size_t n = before.size();
    for (size_t i = 0; i + 1 < n; ++i) {
        size_t lowest = i;
        for (size_t j = i + 1; j < n; ++j) {
            if (before[j].z < before[lowest].z) lowest = j;
        }
        std::swap(before[i], before[lowest]);
    }
    bool same = true;
    for (size_t i = 0; i < n; ++i) same = same && before[i].control == g_drawOrderChildren[i].control;
    ++checked;
    wrong += !same;
    if (!same || checked == 1 || checked % 1000 == 0) {
        RT_LOGF("draw-order", "%llu sorts checked (%zu children in this one), %llu wrong\n",
                (unsigned long long)checked, n, (unsigned long long)wrong);
    }
}

}  // namespace

extern "C" void ChildDrawOrder_ControlGroupDraw_805c2948(CpuContext* ctx) {
    static const bool old = std::getenv("MKW100_TEST_OLD_LOOPS") != nullptr;
    static const bool verify = std::getenv("MKW100_TEST_VERIFY_LOOPS") != nullptr;
    const uint32_t group = ctx->gpr[3], pass = ctx->gpr[4];
    const uint32_t count = Memory::Read32(group + kDrawOrderCount);
    if (old || count < kDrawOrderFew || count > kDrawOrderMax) { MKW_GUEST_NEXT(805C2948)(ctx); return; }

    const uint32_t array = Memory::Read32(group + kDrawOrderChildren);
    g_drawOrderChildren.resize(count);
    bool ordered = true;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t control = Memory::Read32(array + 4 * i);
        const float z = Memory::ReadFloat32(control + kDrawOrderZ);
        if (std::isnan(z)) { MKW_GUEST_NEXT(805C2948)(ctx); return; }  // compares false either way: leave it to the game
        g_drawOrderChildren[i] = {control, z};
        ordered = ordered && (i == 0 || !(z < g_drawOrderChildren[i - 1].z));
    }
    if (!ordered || verify) {
        std::vector<DrawOrderChild> before;
        if (verify) before = g_drawOrderChildren;
        if (!ordered) {
            DrawOrder_Select();
            for (uint32_t i = 0; i < count; ++i) Memory::Write32(array + 4 * i, g_drawOrderChildren[i].control);
        }
        if (verify) DrawOrder_Verify(std::move(before));
    }

    // A child's Draw can draw a group of its own: nothing of ours is used from here on.
    for (uint32_t i = 0; int32_t(i) < int32_t(Memory::Read32(group + kDrawOrderCount)); ++i) {
        const uint32_t control = Memory::Read32(Memory::Read32(group + kDrawOrderChildren) + 4 * i);
        ctx->gpr[3] = control;
        ctx->gpr[4] = pass;
        InvokeIndirectCpu(Memory::Read32(Memory::Read32(control) + kDrawOrderVtableDraw), ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805C2948, ChildDrawOrder_ControlGroupDraw_805c2948, "ChildDrawOrder_ControlGroupDraw_805c2948");
