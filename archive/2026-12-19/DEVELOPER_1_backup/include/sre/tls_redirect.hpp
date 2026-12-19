#pragma once

// Static-TLS redirection for an executable mapped as a DLL.
//
// The title was built as an EXE, where TLS index 0 is guaranteed: its code
// reaches thread-local storage as `mov r64, gs:[0x58]` then `[r64]`, never
// reading `_tls_index`. Mapped as a DLL it receives another index, so those
// loads read SRE-INTEL's own slot 0 and corrupt the host's CRT state.
//
// This redirects every such load to a thunk yielding the address of the
// thread's TEB TlsSlots entry for `index` (the array TlsGetValue uses) and
// sets the image's `_tls_index` to 0 (which CRT code adds to the array
// pointer). Technique adapted from VODKA (GPL-3.0-or-later), reimplemented in
// C++17.
//
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/pe_loader.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sre {

struct TlsRedirectResult {
    bool ok = false;
    std::uint32_t index = 0;
    std::uint64_t thunks = 0;    // base of the register thunk table
    std::uint64_t patched = 0;   // number of gs:[0x58] loads redirected
    std::string message;
};

// Patches every `mov r64, gs:[0x58]` in the executable sections of the image
// at `image` (mapped at its final address). Allocates a thunk page within
// rel32 reach of the image (leaked for the process lifetime) and zeroes the
// 32-bit index field at `index_field_rva`, as the CRT path expects.
TlsRedirectResult redirect_static_tls(std::uint8_t* image,
                                      std::size_t image_size,
                                      const std::vector<PeSection>& sections,
                                      std::uint32_t index,
                                      std::uint32_t index_field_rva);

} // namespace sre
