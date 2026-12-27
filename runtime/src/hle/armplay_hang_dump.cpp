// armplayHangDump: with ARMPLAY_HANG_DUMP=1, a host thread writes where the guest is (the active
// translated function, registers and stack backchain of the persistent CPU context) to the log every
// 20 s from 40 s after start, six times at most, so a load that never finishes (a black screen with
// nothing in the log) shows what it is waiting on. Reads the context without stopping the guest, so
// the registers can be a mix of two moments; the backchain is what matters. Off by default.

#include "abi_bridge.h"
#include "recomp_mod_loader.h"
#include "system_bridge.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {

struct HangDump {
    HangDump() {
        const char* on = std::getenv("ARMPLAY_HANG_DUMP");
        if (!on || on[0] != '1') return;
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(40));
            for (int i = 0; i < 6; ++i) {
                std::fprintf(stderr, "[hang-dump] %d s after start: active translated 0x%08X\n", 40 + 20 * i,
                             RecompMod::CurrentTranslatedExecutionAddress());
                SystemBridge::DumpCpuState(std::cerr, &GetPersistentCpuContext());
                std::cerr.flush();
                std::this_thread::sleep_for(std::chrono::seconds(20));
            }
        }).detach();
    }
};
HangDump g_hangDump;

} // namespace
