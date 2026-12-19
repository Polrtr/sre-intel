#pragma once

// Xbox DirectStorage HLE (XCRDAPI.dll!DStorageGetFactory).
//
// The title imports DStorageGetFactory from XCRDAPI.dll and asks for the
// console factory interface measured at its single call site:
//   RVA 0x1D8E4D0: DStorageGetFactory(riid, &factory)
//   riid bytes at RVA 0x62FC7D8 = {62959D11-D45F-4884-A0A3-F7862EA243AE}
//   then factory->vtable[8](0x02000000)   (SetStagingBufferSize, 32 MiB)
//
// The PC DirectStorage runtime (dstorage.dll) is neither present on this
// machine nor able to answer the console IID, so the console ABI is served by
// this HLE instead. Calls are logged to sre-dstorage.log; unsupported methods
// fail with E_NOTIMPL rather than a fake success.

#include <cstddef>
#include <cstdint>

namespace sre {

// Console DirectStorage factory IID measured from the title (16 bytes, the
// in-memory GUID layout: Data1/2/3 little-endian, Data4 as written).
extern const std::uint8_t k_dstorage_factory_iid[16];

// Console IDStorageFileX IID, measured from the factory's OpenFile call.
extern const std::uint8_t k_dstorage_file_iid[16];

// Console IDStorageStatusArrayX IID, measured from CreateStatusArray.
extern const std::uint8_t k_dstorage_status_array_iid[16];

// Console IDStorageQueueX1 IID, measured from CreateQueue1 (slot 10).
extern const std::uint8_t k_dstorage_queue_iid[16];

// COM notes: the factory is a process-lifetime singleton. Release() never
// destroys it: the last Release leaves one permanent reference and returns 1
// (not the COM-ideal 0), so the return value is not an ownership signal.
// QueryInterface(nullptr) follows the Microsoft convention (E_NOINTERFACE);
// methods that take an IID reject null with E_INVALIDARG.

// Registers the XCRDAPI.dll exports (DStorageGetFactory) in the HLE registry.
void register_dstorage_module();

// Live state of the DirectStorage HLE, for diagnostics and tests. The staging
// buffer is the real 32 MiB reservation made by SetStagingBufferSize.
struct DStorageDiagnostics {
    std::uint32_t staging_buffer_size = 0;
    std::uint64_t staging_buffer_address = 0;
    std::size_t live_files = 0;
    std::size_t live_status_arrays = 0;
    std::size_t live_queues = 0;
};

DStorageDiagnostics dstorage_diagnostics();

} // namespace sre
