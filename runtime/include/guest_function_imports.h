#pragma once

// Base translations the runtime calls directly, named by PAL identity and resolved through the
// function registry on first use.
//   MKW_GUEST_FUNC(801A0620)(ctx);

#include "isa/ppc_isa_context.h"
#include "guest_abi/guest_region.h"

namespace GuestFunctions {
using Entry = void (*)(CpuContext*);

// The base translation at a guest address, also where a native or mod overrides it.
Entry BaseTranslation(uint32_t address);
} // namespace GuestFunctions

#define MKW_GUEST_FUNC(pal)                                                                        \
    (*[] {                                                                                         \
        static const ::GuestFunctions::Entry entry = ::GuestFunctions::BaseTranslation(MKW_GADDR(pal)); \
        return entry;                                                                              \
    }())

// (armplayBigRacesWrappers, from MKW100) what a REGISTER_NATIVE_WRAPPER_AS native calls through to: the game's own translation
// (no mod overlays in big races)
#define MKW_GUEST_NEXT(pal) MKW_GUEST_FUNC(pal)
