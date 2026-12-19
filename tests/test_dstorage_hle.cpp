#include "sre/dstorage_hle.hpp"
#include "sre/larp_hle.hpp"

#include <cstdint>
#include <iostream>

#ifdef _WIN32
#include <windows.h>

#include <cstring>
#include <string>
#endif

using namespace sre;

// DirectStorage HLE tests: the measured console IIDs, COM vtable correctness,
// the real 32 MiB staging buffer, synchronous queue execution (memory and file
// sources), status arrays, honest E_NOTIMPL for unsupported requests and safe
// rejection of stale COM pointers.

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

const std::uint8_t k_unknown_iid[16] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
                                       0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                                       0x77, 0x88, 0x99, 0x00};

using GetFactoryFn = std::int32_t (*)(const void*, void**);
using QueryInterfaceFn = std::int32_t (*)(void*, const void*, void**);
using RefFn = std::uint32_t (*)(void*);

const std::int32_t k_e_notimpl = static_cast<std::int32_t>(0x80004001u);
const std::int32_t k_e_nointerface = static_cast<std::int32_t>(0x80004002u);
const std::int32_t k_e_fail = static_cast<std::int32_t>(0x80004005u);
const std::int32_t k_e_invalidarg = static_cast<std::int32_t>(0x80070057u);
const std::int32_t k_e_index_bound = static_cast<std::int32_t>(0x89240015u);
const std::int32_t k_e_invalid_file_handle =
    static_cast<std::int32_t>(0x89240017u);

std::uint64_t hle(const char* name) {
    return HleRegistry::instance().lookup("XCRDAPI.dll", name);
}

// Console ABI request: 72 bytes, offsets from the public GDK reference.
struct RawRequest {
    std::uint8_t bytes[72] = {};

    void u64(std::size_t at, std::uint64_t value) {
        std::memcpy(bytes + at, &value, 8);
    }
    void u32(std::size_t at, std::uint32_t value) {
        std::memcpy(bytes + at, &value, 4);
    }
    void u16(std::size_t at, std::uint16_t value) {
        std::memcpy(bytes + at, &value, 2);
    }
};

struct QueueDesc {
    std::uint8_t bytes[32] = {};

    explicit QueueDesc(const char* name, std::uint16_t capacity) {
        std::uint32_t source = 0; // DSTORAGE_REQUEST_SOURCE_FILE
        std::int32_t priority = 0;
        std::memcpy(bytes, &source, 4);
        std::memcpy(bytes + 8, &capacity, 2);
        std::memcpy(bytes + 10, &priority, 4);
        std::memcpy(bytes + 16, &name, 8);
    }
};

void test_registration_and_factory() {
    register_dstorage_module();
    const std::uint64_t addr = hle("DStorageGetFactory");
    expect(addr != 0, "DStorageGetFactory is registered for XCRDAPI.dll");
    if (addr == 0) return;
    auto get_factory = reinterpret_cast<GetFactoryFn>(addr);

    void* factory = nullptr;
    expect(get_factory(k_dstorage_factory_iid, &factory) == 0,
           "measured factory IID returns S_OK");
    expect(factory != nullptr, "factory pointer is not null");
    if (!factory) return;

    auto* vtable = *reinterpret_cast<std::uint64_t**>(factory);

    void* same = nullptr;
    expect(reinterpret_cast<QueryInterfaceFn>(vtable[0])(
               factory, k_dstorage_factory_iid, &same) == 0 &&
               same == factory,
           "QueryInterface(factory IID) returns the same object");
    same = nullptr;
    expect(reinterpret_cast<QueryInterfaceFn>(vtable[0])(
               factory, k_unknown_iid, &same) == k_e_nointerface &&
               same == nullptr,
           "QueryInterface(unknown) -> E_NOINTERFACE and null out");
    expect(reinterpret_cast<QueryInterfaceFn>(vtable[0])(
               factory, k_dstorage_factory_iid, nullptr) == k_e_invalidarg,
           "QueryInterface(null out) -> E_INVALIDARG");

    const std::uint32_t after_add = reinterpret_cast<RefFn>(vtable[1])(factory);
    const std::uint32_t after_release =
        reinterpret_cast<RefFn>(vtable[2])(factory);
    expect(after_release + 1 == after_add, "AddRef/Release are balanced");

    // Measured slot 8: SetStagingBufferSize(0x2000000) reserves the real
    // 32 MiB staging buffer.
    using StagingFn = std::int32_t (*)(void*, std::uint32_t);
    expect(reinterpret_cast<StagingFn>(vtable[8])(factory, 0x2000000u) == 0,
           "slot 8 SetStagingBufferSize(32 MiB) -> S_OK");
    const DStorageDiagnostics diagnostics = dstorage_diagnostics();
    expect(diagnostics.staging_buffer_size == 0x2000000u,
           "staging buffer size recorded");
    expect(diagnostics.staging_buffer_address != 0,
           "staging buffer really reserved");

    // Slot 7: SetDebugFlags returns void; slot 6: SetCpuAffinity HRESULT.
    using DebugFn = void (*)(void*, std::uint32_t);
    reinterpret_cast<DebugFn>(vtable[7])(factory, 1);
    using AffinityFn = std::int32_t (*)(void*, std::uint64_t);
    expect(reinterpret_cast<AffinityFn>(vtable[6])(factory, 0xFF) == 0,
           "slot 6 SetCpuAffinity -> S_OK");
    // Slot 9: GetStats is honest about the unknown layout (writes nothing).
    using StatsFn = void (*)(void*, void*);
    std::uint8_t stats[64] = {};
    reinterpret_cast<StatsFn>(vtable[9])(factory, stats);
    bool stats_untouched = true;
    for (std::uint8_t byte : stats) stats_untouched = stats_untouched && byte == 0;
    expect(stats_untouched, "GetStats leaves the caller buffer untouched");

    reinterpret_cast<RefFn>(vtable[2])(factory);
}

#ifdef _WIN32
std::wstring make_temp_file(const char* payload, std::size_t size) {
    wchar_t temp_dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp_dir);
    const std::wstring path =
        std::wstring(temp_dir) + L"sre-dstorage-test.bin";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, payload, static_cast<DWORD>(size), &written, nullptr);
        CloseHandle(h);
    }
    return path;
}

void test_open_file() {
    auto get_factory = reinterpret_cast<GetFactoryFn>(hle("DStorageGetFactory"));
    if (!get_factory) return;
    void* factory = nullptr;
    if (get_factory(k_dstorage_factory_iid, &factory) != 0 || !factory) {
        expect(false, "factory available for the OpenFile test");
        return;
    }
    auto* vtable = *reinterpret_cast<std::uint64_t**>(factory);

    const std::wstring path = make_temp_file("dstorage", 9);
    using OpenFileFn = std::int32_t (*)(void*, const wchar_t*, const void*,
                                       void**);
    void* file = nullptr;
    expect(reinterpret_cast<OpenFileFn>(vtable[4])(
               factory, path.c_str(), k_dstorage_file_iid, &file) == 0 &&
               file != nullptr,
           "OpenFile returns an IDStorageFileX");
    expect(dstorage_diagnostics().live_files == 1,
           "one live file object registered");
    if (file) {
        auto* file_vtable = *reinterpret_cast<std::uint64_t**>(file);
        auto handle =
            reinterpret_cast<HANDLE (*)(void*)>(file_vtable[4])(file);
        expect(handle != nullptr && handle != INVALID_HANDLE_VALUE,
               "GetHandle returns the Win32 handle");
        char buffer[16] = {};
        DWORD read = 0;
        if (handle && handle != INVALID_HANDLE_VALUE) {
            SetFilePointer(handle, 0, nullptr, FILE_BEGIN);
            ReadFile(handle, buffer, sizeof(buffer), &read, nullptr);
        }
        expect(read == 9 && std::memcmp(buffer, "dstorage", 9) == 0,
               "the handle reads the file content");
        reinterpret_cast<void (*)(void*)>(file_vtable[3])(file); // Close
        reinterpret_cast<RefFn>(file_vtable[2])(file);           // Release
        expect(dstorage_diagnostics().live_files == 0,
               "released file object is unregistered");
    }

    void* bad = reinterpret_cast<void*>(1);
    expect(reinterpret_cast<OpenFileFn>(vtable[4])(
               factory, path.c_str(), k_unknown_iid, &bad) == k_e_nointerface &&
               bad == nullptr,
           "OpenFile(unknown IID) -> E_NOINTERFACE and null out");

    DeleteFileW(path.c_str());
    reinterpret_cast<RefFn>(vtable[2])(factory);
}

void test_status_array() {
    auto get_factory = reinterpret_cast<GetFactoryFn>(hle("DStorageGetFactory"));
    if (!get_factory) return;
    void* factory = nullptr;
    if (get_factory(k_dstorage_factory_iid, &factory) != 0 || !factory) return;
    auto* vtable = *reinterpret_cast<std::uint64_t**>(factory);

    using CreateStatusArrayFn = std::int32_t (*)(void*, std::uint32_t,
                                                const char*, const void*,
                                                void**);
    void* array = nullptr;
    expect(reinterpret_cast<CreateStatusArrayFn>(vtable[5])(
               factory, 2, "fiDeviceDirectStorage",
               k_dstorage_status_array_iid, &array) == 0 &&
               array != nullptr,
           "CreateStatusArray returns an IDStorageStatusArrayX");
    expect(dstorage_diagnostics().live_status_arrays == 1,
           "one live status array registered");
    if (array) {
        auto* array_vtable = *reinterpret_cast<std::uint64_t**>(array);
        using IsCompleteFn = bool (*)(void*, std::uint32_t);
        using GetHResultFn = std::int32_t (*)(void*, std::uint32_t);
        expect(reinterpret_cast<IsCompleteFn>(array_vtable[3])(array, 0),
               "new status entry starts complete");
        expect(reinterpret_cast<IsCompleteFn>(array_vtable[3])(array, 2) ==
                   false,
               "out-of-range IsComplete -> false");
        expect(reinterpret_cast<GetHResultFn>(array_vtable[4])(array, 2) ==
                   k_e_index_bound,
               "out-of-range GetHResult -> E_DSTORAGE_INDEX_BOUND");
        reinterpret_cast<RefFn>(array_vtable[2])(array);
        expect(dstorage_diagnostics().live_status_arrays == 0,
               "released status array is unregistered");
    }
    reinterpret_cast<RefFn>(vtable[2])(factory);
}

void test_queue_memory_request() {
    auto get_factory = reinterpret_cast<GetFactoryFn>(hle("DStorageGetFactory"));
    if (!get_factory) return;
    void* factory = nullptr;
    if (get_factory(k_dstorage_factory_iid, &factory) != 0 || !factory) return;
    auto* vtable = *reinterpret_cast<std::uint64_t**>(factory);

    QueueDesc desc("sre-test-queue", 8);
    using CreateQueue1Fn = std::int32_t (*)(void*, const void*, const void*,
                                           void**);
    void* queue = nullptr;
    expect(reinterpret_cast<CreateQueue1Fn>(vtable[10])(
               factory, desc.bytes, k_dstorage_queue_iid, &queue) == 0 &&
               queue != nullptr,
           "CreateQueue1 (slot 10) returns an IDStorageQueueX");
    if (!queue) {
        reinterpret_cast<RefFn>(vtable[2])(factory);
        return;
    }
    auto* queue_vtable = *reinterpret_cast<std::uint64_t**>(queue);

    // The memory and compressed requests need a memory-source queue:
    // DSTORAGE_QUEUE_DESC SourceType is checked against the request.
    QueueDesc mem_desc("sre-test-queue-mem", 8);
    const std::uint32_t memory_source = 1; // DSTORAGE_REQUEST_SOURCE_MEMORY
    std::memcpy(mem_desc.bytes, &memory_source, 4);
    void* mem_queue = nullptr;
    expect(reinterpret_cast<CreateQueue1Fn>(vtable[10])(
               factory, mem_desc.bytes, k_dstorage_queue_iid, &mem_queue) == 0 &&
               mem_queue != nullptr,
           "CreateQueue1 (memory source type) returns an IDStorageQueueX");
    if (!mem_queue) {
        reinterpret_cast<RefFn>(vtable[2])(factory);
        return;
    }
    auto* mem_queue_vtable = *reinterpret_cast<std::uint64_t**>(mem_queue);

    void* array = nullptr;
    using CreateStatusArrayFn = std::int32_t (*)(void*, std::uint32_t,
                                                const char*, const void*,
                                                void**);
    reinterpret_cast<CreateStatusArrayFn>(vtable[5])(
        factory, 1, "sre-queue-status", k_dstorage_status_array_iid, &array);

    std::uint8_t source[16] = {1, 2, 3, 4, 5, 6, 7, 8,
                              9, 10, 11, 12, 13, 14, 15, 16};
    std::uint8_t destination[16] = {};
    RawRequest request;
    request.u64(0, 1ull << 22); // SourceType = memory
    request.u64(8, reinterpret_cast<std::uint64_t>(destination));
    request.u32(24, sizeof(destination));
    request.u64(32, reinterpret_cast<std::uint64_t>(source));
    request.u32(48, sizeof(source));

    using EnqueueRequestFn = void (*)(void*, const void*);
    using EnqueueStatusFn = void (*)(void*, void*, std::uint32_t);
    using SubmitFn = void (*)(void*);
    using IsCompleteFn = bool (*)(void*, std::uint32_t);
    using GetHResultFn = std::int32_t (*)(void*, std::uint32_t);

    auto* array_vtable = array ? *reinterpret_cast<std::uint64_t**>(array)
                               : nullptr;
    reinterpret_cast<EnqueueRequestFn>(mem_queue_vtable[3])(mem_queue,
                                                             request.bytes);
    if (array) {
        reinterpret_cast<EnqueueStatusFn>(mem_queue_vtable[4])(mem_queue,
                                                                array, 0);
        expect(!reinterpret_cast<IsCompleteFn>(array_vtable[3])(array, 0),
               "status entry is pending after EnqueueStatus");
    }
    reinterpret_cast<SubmitFn>(mem_queue_vtable[6])(mem_queue);
    expect(std::memcmp(source, destination, sizeof(source)) == 0,
           "memory request copied the source into the destination");
    if (array) {
        expect(reinterpret_cast<IsCompleteFn>(array_vtable[3])(array, 0),
               "status entry is complete after Submit");
        expect(reinterpret_cast<GetHResultFn>(array_vtable[4])(array, 0) == 0,
               "status entry reports S_OK");
        reinterpret_cast<RefFn>(array_vtable[2])(array);
    }

    // Unsupported decompression must fail through the status entry.
    array = nullptr;
    reinterpret_cast<CreateStatusArrayFn>(vtable[5])(
        factory, 1, "sre-queue-status2", k_dstorage_status_array_iid, &array);
    RawRequest compressed;
    compressed.u64(0, (1ull << 22) | 1ull); // memory source + ZlibDecompress
    compressed.u64(8, reinterpret_cast<std::uint64_t>(destination));
    compressed.u32(24, sizeof(destination));
    compressed.u64(32, reinterpret_cast<std::uint64_t>(source));
    compressed.u32(48, sizeof(source));
    reinterpret_cast<EnqueueRequestFn>(mem_queue_vtable[3])(
        mem_queue, compressed.bytes);
    if (array) {
        array_vtable = *reinterpret_cast<std::uint64_t**>(array);
        reinterpret_cast<EnqueueStatusFn>(mem_queue_vtable[4])(mem_queue,
                                                                array, 0);
        reinterpret_cast<SubmitFn>(mem_queue_vtable[6])(mem_queue);
        expect(reinterpret_cast<GetHResultFn>(array_vtable[4])(array, 0) ==
                   k_e_notimpl,
               "zlib request reports E_NOTIMPL, never fake success");
        reinterpret_cast<RefFn>(array_vtable[2])(array);
    }

    // Stale file pointer: released before the request runs -> E_FAIL, no AV.
    using OpenFileFn = std::int32_t (*)(void*, const wchar_t*, const void*,
                                       void**);
    const std::wstring path = make_temp_file("stale", 5);
    void* file = nullptr;
    reinterpret_cast<OpenFileFn>(vtable[4])(factory, path.c_str(),
                                            k_dstorage_file_iid, &file);
    void* stale = file;
    if (file) {
        auto* file_vtable = *reinterpret_cast<std::uint64_t**>(file);
        reinterpret_cast<RefFn>(file_vtable[2])(file);
    }
    array = nullptr;
    reinterpret_cast<CreateStatusArrayFn>(vtable[5])(
        factory, 1, "sre-queue-status3", k_dstorage_status_array_iid, &array);
    RawRequest file_request;
    file_request.u64(0, 0); // file source
    file_request.u64(8, reinterpret_cast<std::uint64_t>(destination));
    file_request.u32(24, sizeof(destination));
    file_request.u64(32, reinterpret_cast<std::uint64_t>(stale));
    file_request.u32(48, 4);
    reinterpret_cast<EnqueueRequestFn>(queue_vtable[3])(queue,
                                                        file_request.bytes);
    if (array) {
        array_vtable = *reinterpret_cast<std::uint64_t**>(array);
        reinterpret_cast<EnqueueStatusFn>(queue_vtable[4])(queue, array, 0);
        reinterpret_cast<SubmitFn>(queue_vtable[6])(queue);
        expect(reinterpret_cast<GetHResultFn>(array_vtable[4])(array, 0) ==
                   k_e_invalid_file_handle,
               "stale file pointer is rejected with E_DSTORAGE_INVALID_FILE_"
               "HANDLE");
        reinterpret_cast<RefFn>(array_vtable[2])(array);
    }
    DeleteFileW(path.c_str());

    // File-sourced request on a live IDStorageFileX reads real bytes.
    const std::wstring live_path = make_temp_file("0123456789", 10);
    file = nullptr;
    reinterpret_cast<OpenFileFn>(vtable[4])(factory, live_path.c_str(),
                                            k_dstorage_file_iid, &file);
    if (file) {
        std::uint8_t read_buffer[10] = {};
        RawRequest read_request;
        read_request.u64(0, 0); // file source
        read_request.u64(8, reinterpret_cast<std::uint64_t>(read_buffer));
        read_request.u32(24, sizeof(read_buffer));
        read_request.u64(32, reinterpret_cast<std::uint64_t>(file));
        read_request.u64(40, 0); // file offset
        read_request.u32(48, sizeof(read_buffer));
        reinterpret_cast<EnqueueRequestFn>(queue_vtable[3])(
            queue, read_request.bytes);
        reinterpret_cast<SubmitFn>(queue_vtable[6])(queue);
        expect(std::memcmp(read_buffer, "0123456789", 10) == 0,
               "file request read the real file content");
        auto* file_vtable = *reinterpret_cast<std::uint64_t**>(file);
        reinterpret_cast<void (*)(void*)>(file_vtable[3])(file);
        reinterpret_cast<RefFn>(file_vtable[2])(file);
    }
    DeleteFileW(live_path.c_str());

    // Queue lifecycle: Close then Release unregisters the objects.
    reinterpret_cast<void (*)(void*)>(queue_vtable[8])(queue);
    reinterpret_cast<RefFn>(queue_vtable[2])(queue);
    reinterpret_cast<void (*)(void*)>(mem_queue_vtable[8])(mem_queue);
    reinterpret_cast<RefFn>(mem_queue_vtable[2])(mem_queue);
    expect(dstorage_diagnostics().live_queues == 0,
           "released queues are unregistered");
    reinterpret_cast<RefFn>(vtable[2])(factory);
}

// Contract edges agreed with IA 1: documented error codes under misuse and
// no false success.
void test_contract_edges() {
    auto get_factory = reinterpret_cast<GetFactoryFn>(hle("DStorageGetFactory"));
    if (!get_factory) return;
    void* factory = nullptr;
    if (get_factory(k_dstorage_factory_iid, &factory) != 0 || !factory) return;
    auto* vtable = *reinterpret_cast<std::uint64_t**>(factory);

    using OpenFileFn = std::int32_t (*)(void*, const wchar_t*, const void*,
                                       void**);
    using CreateQueueFn = std::int32_t (*)(void*, const void*, const void*,
                                          void**);
    using CreateQueue1Fn = std::int32_t (*)(void*, const void*, const void*,
                                           void**);
    using CreateStatusArrayFn = std::int32_t (*)(void*, std::uint32_t,
                                                const char*, const void*,
                                                void**);
    using EnqueueRequestFn = void (*)(void*, const void*);
    using EnqueueStatusFn = void (*)(void*, void*, std::uint32_t);
    using SubmitFn = void (*)(void*);
    using IsCompleteFn = bool (*)(void*, std::uint32_t);
    using GetHResultFn = std::int32_t (*)(void*, std::uint32_t);
    using GetErrorEventFn = HANDLE (*)(void*);
    using CloseFn = void (*)(void*);
    using StagingFn = std::int32_t (*)(void*, std::uint32_t);

    const std::int32_t e_pending = static_cast<std::int32_t>(0x8000000Au);
    const std::int32_t e_staging_locked =
        static_cast<std::int32_t>(0x8924001Fu);
    const std::int32_t e_dest_size = static_cast<std::int32_t>(0x8924000Fu);

    const std::wstring path = make_temp_file("0123456789", 10);

    QueueDesc desc("sre-edge-queue", 2);
    void* queue = nullptr;
    expect(reinterpret_cast<CreateQueueFn>(vtable[3])(
               factory, desc.bytes, k_dstorage_queue_iid, &queue) == 0 &&
               queue != nullptr,
           "edge queue created");
    if (!queue) return;
    auto* queue_vtable = *reinterpret_cast<std::uint64_t**>(queue);

    void* array = nullptr;
    expect(reinterpret_cast<CreateStatusArrayFn>(vtable[5])(
               factory, 1, "sre-edge-status", k_dstorage_status_array_iid,
               &array) == 0 && array != nullptr,
           "edge status array created");
    if (!array) return;
    auto* array_vtable = *reinterpret_cast<std::uint64_t**>(array);

    void* file = nullptr;
    expect(reinterpret_cast<OpenFileFn>(vtable[4])(
               factory, path.c_str(), k_dstorage_file_iid, &file) == 0 &&
               file != nullptr,
           "edge file opened");
    if (!file) return;

    // 1) A pending status entry reports E_PENDING, not S_OK.
    std::uint8_t destination[16] = {};
    RawRequest request;
    request.u64(0, 0); // file source
    request.u64(8, reinterpret_cast<std::uint64_t>(destination));
    request.u32(24, sizeof(destination));
    request.u64(32, reinterpret_cast<std::uint64_t>(file));
    request.u32(48, 4);
    reinterpret_cast<EnqueueRequestFn>(queue_vtable[3])(queue, request.bytes);
    reinterpret_cast<EnqueueStatusFn>(queue_vtable[4])(queue, array, 0);
    expect(reinterpret_cast<GetHResultFn>(array_vtable[4])(array, 0) ==
               e_pending,
           "pending status GetHResult -> E_PENDING");
    reinterpret_cast<SubmitFn>(queue_vtable[6])(queue);
    expect(reinterpret_cast<IsCompleteFn>(array_vtable[3])(array, 0),
           "status entry completes after Submit");

    // 2) destination_size < source_size -> documented code in the status.
    RawRequest short_request = request;
    short_request.u32(24, 2);
    reinterpret_cast<EnqueueRequestFn>(queue_vtable[3])(queue,
                                                        short_request.bytes);
    reinterpret_cast<EnqueueStatusFn>(queue_vtable[4])(queue, array, 0);
    reinterpret_cast<SubmitFn>(queue_vtable[6])(queue);
    expect(reinterpret_cast<GetHResultFn>(array_vtable[4])(array, 0) ==
               e_dest_size,
           "short destination -> E_DSTORAGE_INVALID_DESTINATION_SIZE");

    // 3) EnqueueRequest on a closed queue records E_DSTORAGE_QUEUE_CLOSED.
    HANDLE error_event =
        reinterpret_cast<GetErrorEventFn>(queue_vtable[9])(queue);
    expect(error_event != nullptr, "queue exposes an error event");
    reinterpret_cast<CloseFn>(queue_vtable[8])(queue);
    if (error_event) ResetEvent(error_event);
    reinterpret_cast<EnqueueRequestFn>(queue_vtable[3])(queue, request.bytes);
    expect(error_event &&
               WaitForSingleObject(error_event, 0) == WAIT_OBJECT_0,
           "closed-queue enqueue signals the error event");
    reinterpret_cast<RefFn>(queue_vtable[2])(queue);
    reinterpret_cast<RefFn>(array_vtable[2])(array);

    // 4) A stale status array pointer is rejected, not dereferenced.
    void* stale = nullptr;
    reinterpret_cast<CreateStatusArrayFn>(vtable[5])(
        factory, 1, "sre-stale-status", k_dstorage_status_array_iid, &stale);
    if (stale) {
        reinterpret_cast<RefFn>(
            (*reinterpret_cast<std::uint64_t**>(stale))[2])(stale);
    }
    QueueDesc desc2("sre-edge-queue2", 2);
    void* queue2 = nullptr;
    reinterpret_cast<CreateQueueFn>(vtable[3])(
        factory, desc2.bytes, k_dstorage_queue_iid, &queue2);
    if (queue2) {
        auto* q2 = *reinterpret_cast<std::uint64_t**>(queue2);
        HANDLE ev2 = reinterpret_cast<GetErrorEventFn>(q2[9])(queue2);
        if (ev2) ResetEvent(ev2);
        reinterpret_cast<EnqueueStatusFn>(q2[4])(queue2, stale, 0);
        expect(ev2 && WaitForSingleObject(ev2, 0) == WAIT_OBJECT_0,
               "stale status array is rejected");
        reinterpret_cast<RefFn>(q2[2])(queue2);
    }

    // 5) Staging is locked by an open file, and by a live queue.
    expect(reinterpret_cast<StagingFn>(vtable[8])(factory, 0x4000000u) ==
               e_staging_locked,
           "staging locked with an open file");
    auto* file_vtable = *reinterpret_cast<std::uint64_t**>(file);
    reinterpret_cast<void (*)(void*)>(file_vtable[3])(file); // Close
    reinterpret_cast<void (*)(void*)>(file_vtable[3])(file); // double Close
    expect(reinterpret_cast<HANDLE (*)(void*)>(file_vtable[4])(file) ==
               nullptr,
           "GetHandle after double Close is null");
    reinterpret_cast<RefFn>(file_vtable[2])(file);
    expect(reinterpret_cast<StagingFn>(vtable[8])(factory, 0x4000000u) == 0,
           "staging change allowed with no live objects");
    QueueDesc desc3("sre-edge-queue3", 2);
    void* queue3 = nullptr;
    reinterpret_cast<CreateQueueFn>(vtable[3])(
        factory, desc3.bytes, k_dstorage_queue_iid, &queue3);
    if (queue3) {
        expect(reinterpret_cast<StagingFn>(vtable[8])(factory, 0x2000000u) ==
                   e_staging_locked,
               "staging locked with a live queue");
        reinterpret_cast<RefFn>(
            (*reinterpret_cast<std::uint64_t**>(queue3))[2])(queue3);
    }
    expect(reinterpret_cast<StagingFn>(vtable[8])(factory, 0x2000000u) == 0,
           "staging restored to 32 MiB");

    // 6) Options bit 0 (AUTO_SUBMIT_DISABLED) disables the auto-submit.
    std::uint8_t desc32[32] = {};
    const std::uint32_t source_type = 1; // memory
    const std::uint16_t capacity = 4;
    const char* name = "sre-auto-queue";
    const std::uint64_t options = 1;
    std::memcpy(desc32, &source_type, 4);
    std::memcpy(desc32 + 8, &capacity, 2);
    std::memcpy(desc32 + 16, &name, 8);
    std::memcpy(desc32 + 24, &options, 8);
    void* auto_queue = nullptr;
    expect(reinterpret_cast<CreateQueue1Fn>(vtable[10])(
               factory, desc32, k_dstorage_queue_iid, &auto_queue) == 0 &&
               auto_queue != nullptr,
           "auto-submit queue created");
    if (auto_queue) {
        auto* aq = *reinterpret_cast<std::uint64_t**>(auto_queue);
        void* auto_array = nullptr;
        reinterpret_cast<CreateStatusArrayFn>(vtable[5])(
            factory, 1, "sre-auto-status", k_dstorage_status_array_iid,
            &auto_array);
        if (auto_array) {
            auto* aa = *reinterpret_cast<std::uint64_t**>(auto_array);
            std::uint8_t src[4] = {1, 2, 3, 4};
            std::uint8_t dst[4] = {};
            RawRequest r;
            r.u64(0, 1ull << 22); // memory source
            r.u64(8, reinterpret_cast<std::uint64_t>(dst));
            r.u32(24, sizeof(dst));
            r.u64(32, reinterpret_cast<std::uint64_t>(src));
            r.u32(48, sizeof(src));
            reinterpret_cast<EnqueueStatusFn>(aq[4])(auto_queue, auto_array,
                                                     0);
            // 3 requests > capacity/2 (2): without the flag this auto-submits.
            for (int i = 0; i < 3; ++i) {
                reinterpret_cast<EnqueueRequestFn>(aq[3])(auto_queue, r.bytes);
            }
            expect(!reinterpret_cast<IsCompleteFn>(aa[3])(auto_array, 0),
                   "Options bit0 disables auto-submit");
            reinterpret_cast<SubmitFn>(aq[6])(auto_queue);
            expect(reinterpret_cast<IsCompleteFn>(aa[3])(auto_array, 0),
                   "status completes on explicit Submit");
            reinterpret_cast<RefFn>(aa[2])(auto_array);
        }
        reinterpret_cast<RefFn>(aq[2])(auto_queue);
    }

    DeleteFileW(path.c_str());
    reinterpret_cast<RefFn>(vtable[2])(factory);
}
#endif

void test_argument_validation() {
    const std::uint64_t addr = hle("DStorageGetFactory");
    if (addr == 0) return;
    auto get_factory = reinterpret_cast<GetFactoryFn>(addr);

    expect(get_factory(k_dstorage_factory_iid, nullptr) == k_e_invalidarg,
           "null out -> E_INVALIDARG");
    void* out = reinterpret_cast<void*>(1);
    expect(get_factory(k_unknown_iid, &out) == k_e_nointerface &&
               out == nullptr,
           "unknown IID -> E_NOINTERFACE and null out");
    expect(get_factory(nullptr, &out) == k_e_invalidarg,
           "null riid -> E_INVALIDARG");
}

} // namespace

int main() {
    test_registration_and_factory();
#ifdef _WIN32
    test_open_file();
    test_status_array();
    test_queue_memory_request();
    test_contract_edges();
#endif
    test_argument_validation();

    if (failures != 0) {
        std::cerr << failures << " DirectStorage HLE test(s) failed\n";
        return 1;
    }
    std::cout << "All DirectStorage HLE tests passed\n";
    return 0;
}
