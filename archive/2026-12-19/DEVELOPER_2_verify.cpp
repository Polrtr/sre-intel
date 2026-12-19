// Independent adversarial verification of the DirectStorage HLE (IA 2).
// Built outside the repository against the current src/dstorage_hle.cpp.
// It does not include the HLE's private structs: it declares the documented
// console ABI itself, so a layout mistake in the HLE shows up as a failure.
#include "sre/dstorage_hle.hpp"
#include "sre/larp_hle.hpp"

#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace sre;

namespace {

int g_fail = 0;
int g_concern = 0;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL: %s\n", msg);                                   \
            ++g_fail;                                                        \
        }                                                                    \
    } while (0)

#define CONCERN(cond, msg)                                                   \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("CONCERN: %s\n", msg);                                \
            ++g_concern;                                                     \
        }                                                                    \
    } while (0)

constexpr std::int32_t k_s_ok = 0;
constexpr std::int32_t k_e_notimpl = static_cast<std::int32_t>(0x80004001u);
constexpr std::int32_t k_e_nointerface = static_cast<std::int32_t>(0x80004002u);
constexpr std::int32_t k_e_invalidarg = static_cast<std::int32_t>(0x80070057u);
constexpr std::int32_t k_e_file_not_found = static_cast<std::int32_t>(0x80070002u);

using GetFactoryFn = std::int32_t (*)(const void*, void**);
using QueryInterfaceFn = std::int32_t (*)(void*, const void*, void**);
using RefFn = std::uint32_t (*)(void*);
using StagingFn = std::int32_t (*)(void*, std::uint32_t);
using OpenFileFn = std::int32_t (*)(void*, const wchar_t*, const void*, void**);
using CreateQueueFn = std::int32_t (*)(void*, const void*, const void*, void**);
using CreateStatusArrayFn =
    std::int32_t (*)(void*, std::uint32_t, const char*, const void*, void**);
using EnqueueRequestFn = void (*)(void*, const void*);
using EnqueueStatusFn = void (*)(void*, void*, std::uint32_t);
using SubmitFn = void (*)(void*);
using IsCompleteFn = bool (*)(void*, std::uint32_t);
using GetHResultFn = std::int32_t (*)(void*, std::uint32_t);

// Documented console DSTORAGE_REQUEST layout (72 bytes) as asserted by the
// HLE itself: +0 options, +8 destination, +24 destination_size, +32 source,
// +40 file_offset, +48 source_size, +56 cancellation_tag, +64 name.
struct Req {
    std::uint64_t options;
    std::uint64_t destination;
    std::uint64_t destination_page_offset;
    std::uint32_t destination_size;
    std::uint32_t pad0;
    std::uint64_t source;
    std::uint64_t file_offset;
    std::uint32_t source_size;
    std::uint32_t intermediate_size;
    std::uint64_t cancellation_tag;
    std::uint64_t name;
};
static_assert(sizeof(Req) == 72, "documented DSTORAGE_REQUEST size");
static_assert(offsetof(Req, destination_size) == 24, "documented offset");
static_assert(offsetof(Req, source) == 32, "documented offset");
static_assert(offsetof(Req, source_size) == 48, "documented offset");

struct QueueDesc {
    std::uint32_t source_type;
    std::uint32_t pad0;
    std::uint16_t capacity;
    std::uint8_t priority;
    std::uint8_t pad1[5];
    const char* name;
    std::uint64_t extra;
};

const std::uint8_t k_iunknown_iid[16] = {0, 0, 0, 0, 0, 0, 0, 0,
                                         0xC0, 0, 0, 0, 0, 0, 0, 0x46};
const std::uint8_t k_unknown_iid[16] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
                                       0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                                       0x77, 0x88, 0x99, 0x00};

// GUID bytes read directly from game_scarlett_master.exe by IA 2.
const std::uint8_t k_factory_from_game[16] = {
    0x11, 0x9D, 0x95, 0x62, 0x5F, 0xD4, 0x84, 0x48,
    0xA0, 0xA3, 0xF7, 0x86, 0x2E, 0xA2, 0x43, 0xAE};
const std::uint8_t k_file_from_game[16] = {
    0x9F, 0x4F, 0x70, 0x43, 0xC6, 0x27, 0x9F, 0x4A,
    0x88, 0x15, 0xD1, 0x65, 0x27, 0x89, 0x4D, 0xF4};
// Status array and queue IIDs read at game RVA 0x62FC7E8 / 0x62FC7F8.
const std::uint8_t k_status_from_game[16] = {
    0x52, 0xD7, 0x66, 0xCD, 0x86, 0x27, 0xF7, 0x44,
    0x90, 0x70, 0xE2, 0xA6, 0xFD, 0xAD, 0x3F, 0x1B};
const std::uint8_t k_queue_from_game[16] = {
    0x0C, 0xCB, 0x02, 0x3C, 0x50, 0xC0, 0x95, 0x41,
    0x99, 0xA1, 0xA1, 0xCE, 0x94, 0xBA, 0x33, 0xC5};

std::uint64_t handle_count() {
    DWORD n = 0;
    GetProcessHandleCount(GetCurrentProcess(), &n);
    return n;
}

std::size_t committed_bytes() {
    PROCESS_MEMORY_COUNTERS pmc{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) return 0;
    return pmc.PagefileUsage;
}

void test_guids_and_factory(GetFactoryFn get_factory) {
    CHECK(std::memcmp(k_dstorage_factory_iid, k_factory_from_game, 16) == 0,
          "factory IID equals the 16 bytes at game RVA 0x62FC7D8");
    CHECK(std::memcmp(k_dstorage_file_iid, k_file_from_game, 16) == 0,
          "file IID equals the 16 bytes at game RVA 0x62FDAC8");
    CHECK(std::memcmp(k_dstorage_status_array_iid, k_status_from_game, 16) ==
              0,
          "status array IID equals the 16 bytes at game RVA 0x62FC7E8");
    CHECK(std::memcmp(k_dstorage_queue_iid, k_queue_from_game, 16) == 0,
          "queue IID equals the 16 bytes at game RVA 0x62FC7F8");

    void* out = reinterpret_cast<void*>(1);
    CHECK(get_factory(nullptr, &out) == k_e_invalidarg,
          "DStorageGetFactory(null riid) -> E_INVALIDARG");
    CHECK(get_factory(k_dstorage_factory_iid, nullptr) == k_e_invalidarg,
          "DStorageGetFactory(null out) -> E_INVALIDARG");
    out = reinterpret_cast<void*>(1);
    CHECK(get_factory(k_unknown_iid, &out) == k_e_nointerface && out == nullptr,
          "DStorageGetFactory(unknown) -> E_NOINTERFACE and null out");

    void* factory = nullptr;
    CHECK(get_factory(k_dstorage_factory_iid, &factory) == k_s_ok &&
              factory != nullptr,
          "DStorageGetFactory(factory IID) -> S_OK, non-null");
    void* unk = nullptr;
    CHECK(get_factory(k_iunknown_iid, &unk) == k_s_ok && unk == factory,
          "DStorageGetFactory(IUnknown) has the same COM identity");

    auto* vt = *reinterpret_cast<std::uint64_t**>(factory);
    for (int i = 0; i < 11; ++i) {
        CHECK(vt[i] != 0, "factory vtable slot is non-null");
    }

    void* qi = nullptr;
    CHECK(reinterpret_cast<QueryInterfaceFn>(vt[0])(
              factory, k_dstorage_factory_iid, &qi) == k_s_ok &&
              qi == factory,
          "factory QI(factory IID) -> same pointer");
    qi = nullptr;
    CHECK(reinterpret_cast<QueryInterfaceFn>(vt[0])(
              factory, k_iunknown_iid, &qi) == k_s_ok &&
              qi == factory,
          "factory QI(IUnknown) -> same pointer");
    qi = reinterpret_cast<void*>(1);
    CHECK(reinterpret_cast<QueryInterfaceFn>(vt[0])(
              factory, k_unknown_iid, &qi) == k_e_nointerface &&
              qi == nullptr,
          "factory QI(unknown) -> E_NOINTERFACE and null out");
    CHECK(reinterpret_cast<QueryInterfaceFn>(vt[0])(
              factory, k_dstorage_factory_iid, nullptr) == k_e_invalidarg,
          "factory QI(null out) -> E_INVALIDARG");
    qi = reinterpret_cast<void*>(1);
    const std::int32_t qi_null_riid = reinterpret_cast<QueryInterfaceFn>(vt[0])(
        factory, nullptr, &qi);
    std::printf("INFO: factory QI(null riid) = 0x%08x out=%p\n",
                static_cast<unsigned>(qi_null_riid), qi);
    CHECK(qi_null_riid == k_e_nointerface,
          "factory QI(null riid) -> E_NOINTERFACE (Microsoft COM convention)");

    // Drain every reference held so far; a conformant COM object returns 0
    // on the last Release. This singleton deliberately keeps one reference.
    std::uint32_t drained = 0;
    std::uint32_t drain_return = 0;
    do {
        drain_return = reinterpret_cast<RefFn>(vt[2])(factory);
        ++drained;
    } while (drain_return > 1 && drained < 64);
    std::printf("INFO: factory Release at the last reference returned %u "
                "after draining %u refs (documented singleton: 1)\n",
                drain_return, drained);
    CHECK(drain_return == 1,
          "singleton Release keeps one permanent reference (documented)");
    CHECK(reinterpret_cast<RefFn>(vt[2])(factory) == 1,
          "extra Release on the singleton is reported as 1");
    CHECK(get_factory(k_dstorage_factory_iid, &factory) == k_s_ok &&
              factory != nullptr,
          "factory is obtainable again after releasing every reference");
}

void test_staging(void* factory) {
    auto* vt = *reinterpret_cast<std::uint64_t**>(factory);
    const std::size_t before = committed_bytes();
    CHECK(reinterpret_cast<StagingFn>(vt[8])(factory, 0x2000000u) == k_s_ok,
          "SetStagingBufferSize(32 MiB) -> S_OK");
    const std::size_t after = committed_bytes();
    const std::size_t delta = after > before ? after - before : 0;
    std::printf("INFO: private bytes delta after SetStagingBufferSize(32 MiB) "
                "= %zu\n", delta);
    CHECK(delta >= 32u * 1024u * 1024u,
          "the 32 MiB staging buffer is actually committed");
    DStorageDiagnostics diag = dstorage_diagnostics();
    CHECK(diag.staging_buffer_size == 0x2000000u &&
              diag.staging_buffer_address != 0,
          "diagnostics report the 32 MiB staging buffer");
    const std::uint64_t first_address = diag.staging_buffer_address;
    CHECK(reinterpret_cast<StagingFn>(vt[8])(factory, 0x2000000u) == k_s_ok,
          "SetStagingBufferSize(32 MiB) again -> S_OK");
    diag = dstorage_diagnostics();
    CHECK(diag.staging_buffer_address == first_address,
          "unchanged size keeps the same staging buffer");

    CHECK(reinterpret_cast<StagingFn>(vt[8])(factory, 0) == k_s_ok,
          "SetStagingBufferSize(0) -> S_OK");
    diag = dstorage_diagnostics();
    CHECK(diag.staging_buffer_size == 0 && diag.staging_buffer_address == 0,
          "SetStagingBufferSize(0) frees the staging buffer");

    CHECK(reinterpret_cast<StagingFn>(vt[8])(factory, 0x4000000u) == k_s_ok,
          "SetStagingBufferSize(64 MiB) -> S_OK");
    diag = dstorage_diagnostics();
    CHECK(diag.staging_buffer_size == 0x4000000u &&
              diag.staging_buffer_address != 0,
          "64 MiB staging buffer committed");

    const std::int32_t huge =
        reinterpret_cast<StagingFn>(vt[8])(factory, 0xFFFFFFFFu);
    std::printf("INFO: SetStagingBufferSize(0xFFFFFFFF) -> 0x%08x, "
                "committed=%zu\n", static_cast<unsigned>(huge),
                committed_bytes());
    CONCERN(huge != k_s_ok,
            "SetStagingBufferSize(4 GiB-1) is rejected (it committed ~4 GiB)");
    CHECK(reinterpret_cast<StagingFn>(vt[8])(factory, 0x2000000u) == k_s_ok,
          "staging restored to 32 MiB");
}

void test_open_file(void* factory, const std::wstring& path, const void* file_iid) {
    auto* vt = *reinterpret_cast<std::uint64_t**>(factory);
    void* file = nullptr;
    CHECK(reinterpret_cast<OpenFileFn>(vt[4])(
              factory, path.c_str(), file_iid, &file) == k_s_ok &&
              file != nullptr,
          "OpenFile(file IID) -> S_OK, non-null IDStorageFileX");
    if (file) {
        auto* fvt = *reinterpret_cast<std::uint64_t**>(file);
        for (int i = 0; i < 5; ++i) {
            CHECK(fvt[i] != 0, "file vtable slot is non-null");
        }
        HANDLE fh = reinterpret_cast<HANDLE (*)(void*)>(fvt[4])(file);
        CHECK(fh != nullptr && fh != INVALID_HANDLE_VALUE,
              "IDStorageFileX::GetHandle -> valid handle");
        char buffer[32] = {};
        DWORD read = 0;
        if (fh && fh != INVALID_HANDLE_VALUE) {
            SetFilePointer(fh, 0, nullptr, FILE_BEGIN);
            ReadFile(fh, buffer, sizeof(buffer), &read, nullptr);
        }
        CHECK(read >= 15 && std::memcmp(buffer, "dstorage-verify", 15) == 0,
              "the handle reads the exact file content");
        reinterpret_cast<void (*)(void*)>(fvt[3])(file); // Close
        CHECK(reinterpret_cast<HANDLE (*)(void*)>(fvt[4])(file) == nullptr,
              "GetHandle after Close is null");
        reinterpret_cast<void (*)(void*)>(fvt[3])(file); // Close twice
        const std::uint32_t file_add = reinterpret_cast<RefFn>(fvt[1])(file);
        const std::uint32_t file_rel = reinterpret_cast<RefFn>(fvt[2])(file);
        CHECK(file_rel + 1 == file_add,
              "file AddRef/Release return values are consistent");
        CHECK(reinterpret_cast<RefFn>(fvt[2])(file) == 0,
              "file Release of the last reference returns 0");
        CHECK(dstorage_diagnostics().live_files == 0,
              "released file is removed from the live registry");
    }

    void* bad = reinterpret_cast<void*>(1);
    CHECK(reinterpret_cast<OpenFileFn>(vt[4])(
              factory, L"C:\\definitely-not-there-ia2.bin", file_iid,
              &bad) == k_e_file_not_found &&
              bad == nullptr,
          "OpenFile(missing) -> HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)");
    CHECK(reinterpret_cast<OpenFileFn>(vt[4])(
              factory, nullptr, file_iid, &bad) == k_e_invalidarg,
          "OpenFile(null path) -> E_INVALIDARG");
    CHECK(reinterpret_cast<OpenFileFn>(vt[4])(
              factory, path.c_str(), file_iid, nullptr) == k_e_invalidarg,
          "OpenFile(null out) -> E_INVALIDARG");
    bad = reinterpret_cast<void*>(1);
    CHECK(reinterpret_cast<OpenFileFn>(vt[4])(
              factory, path.c_str(), k_unknown_iid, &bad) == k_e_nointerface &&
              bad == nullptr,
          "OpenFile(unknown IID) -> E_NOINTERFACE and null out");
    bad = reinterpret_cast<void*>(1);
    const std::int32_t open_null_riid = reinterpret_cast<OpenFileFn>(vt[4])(
        factory, path.c_str(), nullptr, &bad);
    std::printf("INFO: OpenFile(null riid) = 0x%08x out=%p\n",
                static_cast<unsigned>(open_null_riid), bad);
    CONCERN(open_null_riid == k_e_invalidarg,
            "OpenFile(null riid) should be E_INVALIDARG");

    // Two rounds of 2000 open/close/release cycles: a linear leak doubles the
    // committed delta, allocator caching plateaus.
    for (int round = 0; round < 2; ++round) {
        const std::uint64_t handles_before = handle_count();
        const std::size_t bytes_before = committed_bytes();
        bool loop_ok = true;
        for (int i = 0; i < 2000 && loop_ok; ++i) {
            void* f = nullptr;
            if (reinterpret_cast<OpenFileFn>(vt[4])(
                    factory, path.c_str(), file_iid, &f) != k_s_ok ||
                !f) {
                loop_ok = false;
                break;
            }
            auto* fvt = *reinterpret_cast<std::uint64_t**>(f);
            reinterpret_cast<void (*)(void*)>(fvt[3])(f);
            reinterpret_cast<RefFn>(fvt[2])(f);
        }
        const std::uint64_t handles_after = handle_count();
        const std::size_t bytes_after = committed_bytes();
        CHECK(loop_ok, "2000 OpenFile cycles all succeed");
        std::printf("INFO: round %d handles %llu -> %llu ; committed delta "
                    "%lld bytes\n", round,
                    static_cast<unsigned long long>(handles_before),
                    static_cast<unsigned long long>(handles_after),
                    static_cast<long long>(bytes_after) -
                        static_cast<long long>(bytes_before));
        CHECK(handles_after == handles_before,
              "no handle leak over 2000 OpenFile/Close/Release cycles");
    }
}

void test_status_array(void* factory) {
    auto* vt = *reinterpret_cast<std::uint64_t**>(factory);
    void* out = reinterpret_cast<void*>(1);
    CHECK(reinterpret_cast<CreateStatusArrayFn>(vt[5])(
              factory, 0, "x", k_dstorage_status_array_iid,
              &out) == k_e_invalidarg && out == nullptr,
          "CreateStatusArray(capacity 0) -> E_INVALIDARG");
    out = reinterpret_cast<void*>(1);
    CHECK(reinterpret_cast<CreateStatusArrayFn>(vt[5])(
              factory, 0x10001, "x", k_dstorage_status_array_iid,
              &out) == k_e_invalidarg && out == nullptr,
          "CreateStatusArray(capacity 65537) -> E_INVALIDARG");

    void* array = nullptr;
    CHECK(reinterpret_cast<CreateStatusArrayFn>(vt[5])(
              factory, 4, "ia2-status", k_dstorage_status_array_iid,
              &array) == k_s_ok && array != nullptr,
          "CreateStatusArray(capacity 4) -> S_OK");
    if (!array) return;
    auto* avt = *reinterpret_cast<std::uint64_t**>(array);
    for (int i = 0; i < 5; ++i) {
        CHECK(avt[i] != 0, "status array vtable slot is non-null");
    }
    void* qi = nullptr;
    CHECK(reinterpret_cast<QueryInterfaceFn>(avt[0])(
              array, k_dstorage_status_array_iid, &qi) == k_s_ok &&
              qi == array,
          "status array QI(file IID) -> same pointer");
    std::printf("INFO: fresh status array: complete(0)=%d hr(0)=0x%08x\n",
                static_cast<int>(reinterpret_cast<IsCompleteFn>(avt[3])(
                    array, 0)),
                static_cast<unsigned>(reinterpret_cast<GetHResultFn>(avt[4])(
                    array, 0)));
    CHECK(!reinterpret_cast<IsCompleteFn>(avt[3])(array, 4),
          "status array IsComplete(out of range) -> false");
    CHECK(reinterpret_cast<GetHResultFn>(avt[4])(array, 4) ==
              static_cast<std::int32_t>(0x89240015u),
          "status array GetHResult(out of range) -> E_DSTORAGE_INDEX_BOUND");
    CHECK(reinterpret_cast<RefFn>(avt[2])(array) == 1,
          "status array Release drops the QueryInterface reference");
    CHECK(reinterpret_cast<RefFn>(avt[2])(array) == 0,
          "status array Release of the last reference returns 0");
    CHECK(dstorage_diagnostics().live_status_arrays == 0,
          "released status array is removed from the live registry");
}

void test_queue(void* factory, const std::wstring& path) {
    auto* vt = *reinterpret_cast<std::uint64_t**>(factory);
    QueueDesc desc{};
    desc.source_type = 0;
    desc.capacity = 8;
    desc.priority = 0;
    desc.name = "ia2-queue";
    void* queue = nullptr;
    CHECK(reinterpret_cast<CreateQueueFn>(vt[3])(
              factory, &desc, k_dstorage_queue_iid, &queue) == k_s_ok &&
              queue != nullptr,
          "CreateQueue(queue IID) -> S_OK");
    if (!queue) return;
    auto* qvt = *reinterpret_cast<std::uint64_t**>(queue);
    for (int i = 0; i < 13; ++i) {
        CHECK(qvt[i] != 0, "queue vtable slot is non-null");
    }
    CHECK(dstorage_diagnostics().live_queues == 1,
          "created queue is in the live registry");

    // Memory-source queue for the memory and compressed requests.
    QueueDesc mem_desc{};
    mem_desc.source_type = 1; // DSTORAGE_REQUEST_SOURCE_MEMORY
    mem_desc.capacity = 8;
    mem_desc.name = "ia2-queue-mem";
    void* queue_mem = nullptr;
    CHECK(reinterpret_cast<CreateQueueFn>(vt[3])(
              factory, &mem_desc, k_dstorage_queue_iid, &queue_mem) == k_s_ok &&
              queue_mem != nullptr,
          "CreateQueue(memory source type) -> S_OK");
    if (!queue_mem) return;
    auto* qmvt = *reinterpret_cast<std::uint64_t**>(queue_mem);

    // Open a file for the queue's file-source request.
    void* file = nullptr;
    CHECK(reinterpret_cast<OpenFileFn>(vt[4])(
              factory, path.c_str(), k_dstorage_file_iid, &file) == k_s_ok &&
              file != nullptr,
          "OpenFile for the queue test");
    if (!file) return;

    void* status = nullptr;
    CHECK(reinterpret_cast<CreateStatusArrayFn>(vt[5])(
              factory, 8, "ia2-status", k_dstorage_status_array_iid,
              &status) == k_s_ok && status != nullptr,
          "CreateStatusArray for the queue test");
    if (!status) return;
    auto* svt = *reinterpret_cast<std::uint64_t**>(status);

    // 1) File -> memory read through the queue.
    char file_buf[32] = {};
    Req file_req{};
    file_req.destination = reinterpret_cast<std::uint64_t>(file_buf);
    file_req.destination_size = sizeof(file_buf);
    file_req.source = reinterpret_cast<std::uint64_t>(file);
    file_req.file_offset = 0;
    file_req.source_size = 15;
    reinterpret_cast<EnqueueRequestFn>(qvt[3])(queue, &file_req);
    reinterpret_cast<EnqueueStatusFn>(qvt[4])(queue, status, 0);
    // Microsoft docs: GetHResult returns E_PENDING while requests have not
    // completed yet (no Submit has run at this point).
    CHECK(reinterpret_cast<GetHResultFn>(svt[4])(status, 0) ==
              static_cast<std::int32_t>(0x8000000Au),
          "pending status GetHResult -> E_PENDING");
    reinterpret_cast<SubmitFn>(qvt[6])(queue);
    CHECK(reinterpret_cast<IsCompleteFn>(svt[3])(status, 0),
          "file request status is complete after Submit");
    CHECK(reinterpret_cast<GetHResultFn>(svt[4])(status, 0) == k_s_ok,
          "file request status is S_OK");
    CHECK(std::memcmp(file_buf, "dstorage-verify", 15) == 0,
          "queue read the exact file bytes into the destination");

    // 1b) The same file at a non-zero file_offset.
    char offset_buf[8] = {};
    Req offset_req{};
    offset_req.destination = reinterpret_cast<std::uint64_t>(offset_buf);
    offset_req.destination_size = sizeof(offset_buf);
    offset_req.source = reinterpret_cast<std::uint64_t>(file);
    offset_req.file_offset = 9;
    offset_req.source_size = 6;
    reinterpret_cast<EnqueueRequestFn>(qvt[3])(queue, &offset_req);
    reinterpret_cast<EnqueueStatusFn>(qvt[4])(queue, status, 4);
    reinterpret_cast<SubmitFn>(qvt[6])(queue);
    std::printf("INFO: non-zero-offset read = [%.8s]\n", offset_buf);
    CHECK(std::memcmp(offset_buf, "verify", 6) == 0,
          "queue honors a non-zero file_offset");

    // 2) Memory -> memory copy (source_is_memory = bit 22 per this HLE).
    char src[8] = "abcdefg";
    char dst[8] = {0};
    Req mem_req{};
    mem_req.options = 1ull << 22;
    mem_req.destination = reinterpret_cast<std::uint64_t>(dst);
    mem_req.destination_size = sizeof(dst);
    mem_req.source = reinterpret_cast<std::uint64_t>(src);
    mem_req.source_size = sizeof(src);
    reinterpret_cast<EnqueueRequestFn>(qmvt[3])(queue_mem, &mem_req);
    reinterpret_cast<EnqueueStatusFn>(qmvt[4])(queue_mem, status, 1);
    reinterpret_cast<SubmitFn>(qmvt[6])(queue_mem);
    CHECK(std::memcmp(dst, src, sizeof(src)) == 0,
          "memory request copied the source bytes");

    // 3) NO FALSE SUCCESS: a compressed request must not write the
    // destination and must report a failure in its status entry.
    char guarded[8];
    std::memset(guarded, 0x5A, sizeof(guarded));
    Req compressed{};
    compressed.options = 1; // zlib
    compressed.destination = reinterpret_cast<std::uint64_t>(guarded);
    compressed.destination_size = sizeof(guarded);
    compressed.source = reinterpret_cast<std::uint64_t>(src);
    compressed.source_size = sizeof(src);
    reinterpret_cast<EnqueueRequestFn>(qmvt[3])(queue_mem, &compressed);
    reinterpret_cast<EnqueueStatusFn>(qmvt[4])(queue_mem, status, 2);
    reinterpret_cast<SubmitFn>(qmvt[6])(queue_mem);
    bool untouched = true;
    for (char c : guarded) untouched = untouched && c == 0x5A;
    CHECK(untouched, "compressed request left the destination untouched");
    CHECK(reinterpret_cast<GetHResultFn>(svt[4])(status, 2) != k_s_ok,
          "compressed request status reports a failure, not S_OK");

    // 4) Stale file pointer: rejected by the live registry, no crash.
    void* stale_file = nullptr;
    CHECK(reinterpret_cast<OpenFileFn>(vt[4])(
              factory, path.c_str(), k_dstorage_file_iid, &stale_file) ==
              k_s_ok && stale_file,
          "OpenFile for the stale-pointer test");
    if (stale_file) {
        auto* fvt = *reinterpret_cast<std::uint64_t**>(stale_file);
        reinterpret_cast<RefFn>(fvt[2])(stale_file); // delete it
        char stale_buf[16] = {};
        Req stale{};
        stale.destination = reinterpret_cast<std::uint64_t>(stale_buf);
        stale.destination_size = sizeof(stale_buf);
        stale.source = reinterpret_cast<std::uint64_t>(stale_file);
        stale.source_size = 4;
        reinterpret_cast<EnqueueRequestFn>(qvt[3])(queue, &stale);
        reinterpret_cast<EnqueueStatusFn>(qvt[4])(queue, status, 3);
        reinterpret_cast<SubmitFn>(qvt[6])(queue);
        CHECK(reinterpret_cast<GetHResultFn>(svt[4])(status, 3) != k_s_ok,
              "stale IDStorageFileX pointer is rejected with a failure");
    }

    // 5) Does the queue execute requests before Submit? (auto-submit)
    void* queue2 = nullptr;
    QueueDesc desc2{};
    desc2.capacity = 4;
    desc2.name = "ia2-auto";
    desc2.extra = 1; // DSTORAGE_QUEUE_DESC1 Options: AUTO_SUBMIT_DISABLED
    CHECK(reinterpret_cast<CreateQueueFn>(vt[3])(
              factory, &desc2, k_dstorage_queue_iid, &queue2) == k_s_ok &&
              queue2 != nullptr,
          "CreateQueue(capacity 4) -> S_OK");
    if (queue2) {
        auto* q2vt = *reinterpret_cast<std::uint64_t**>(queue2);
        void* status2 = nullptr;
        CHECK(reinterpret_cast<CreateStatusArrayFn>(vt[5])(
                  factory, 4, "ia2-auto-status", k_dstorage_status_array_iid,
                  &status2) == k_s_ok && status2 != nullptr,
              "CreateStatusArray for the auto-submit test");
        if (status2) {
            auto* s2vt = *reinterpret_cast<std::uint64_t**>(status2);
            char a[4] = "xy";
            char b[4] = {0};
            Req r{};
            r.destination = reinterpret_cast<std::uint64_t>(b);
            r.destination_size = sizeof(b);
            r.source = reinterpret_cast<std::uint64_t>(a);
            r.source_size = sizeof(a);
            r.options = 1ull << 22;
            reinterpret_cast<EnqueueStatusFn>(q2vt[4])(queue2, status2, 0);
            reinterpret_cast<EnqueueRequestFn>(q2vt[3])(queue2, &r);
            reinterpret_cast<EnqueueRequestFn>(q2vt[3])(queue2, &r);
            CONCERN(!reinterpret_cast<IsCompleteFn>(s2vt[3])(status2, 0),
                    "queue executes requests before Submit (auto-submit at "
                    "half capacity is not DirectStorage semantics)");
            reinterpret_cast<SubmitFn>(q2vt[6])(queue2);
            reinterpret_cast<RefFn>(s2vt[2])(status2);
        }
        reinterpret_cast<RefFn>(q2vt[2])(queue2);
    }

    // 6) Staging is locked while a queue is alive (reported HRESULT).
    const std::int32_t locked = reinterpret_cast<StagingFn>(vt[8])(
        factory, 0x4000000u);
    std::printf("INFO: SetStagingBufferSize with live objects -> 0x%08x "
                "(expected E_DSTORAGE_STAGING_BUFFER_LOCKED 0x8924001f)\n",
                static_cast<unsigned>(locked));
    CHECK(reinterpret_cast<StagingFn>(vt[8])(factory, 0x2000000u) == k_s_ok,
          "restore 32 MiB staging");

    reinterpret_cast<RefFn>(qmvt[2])(queue_mem);
    reinterpret_cast<void (*)(void*)>(qvt[8])(queue); // Close
    reinterpret_cast<SubmitFn>(qvt[6])(queue);        // Submit after Close
    reinterpret_cast<RefFn>(qvt[2])(queue);
    reinterpret_cast<RefFn>(svt[2])(status);
    reinterpret_cast<void (*)(void*)>(
        (*reinterpret_cast<std::uint64_t**>(file))[3])(file); // Close
    reinterpret_cast<RefFn>((*reinterpret_cast<std::uint64_t**>(file))[2])(file);
    CHECK(dstorage_diagnostics().live_queues == 0,
          "released queue is removed from the live registry");
}

void test_concurrency(GetFactoryFn get_factory) {
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&] {
            while (!go.load()) {
            }
            for (int i = 0; i < 20000; ++i) {
                void* f = nullptr;
                if (get_factory(k_dstorage_factory_iid, &f) == k_s_ok && f) {
                    auto* v = *reinterpret_cast<std::uint64_t**>(f);
                    reinterpret_cast<RefFn>(v[1])(f);
                    reinterpret_cast<RefFn>(v[2])(f);
                    reinterpret_cast<RefFn>(v[2])(f);
                }
            }
        });
    }
    go.store(true);
    for (auto& th : threads) th.join();
    void* final_factory = nullptr;
    CHECK(get_factory(k_dstorage_factory_iid, &final_factory) == k_s_ok &&
              final_factory != nullptr,
          "factory is alive after 8-thread refcount stress");
}

} // namespace

int main() {
    register_dstorage_module();
    const std::uint64_t addr =
        HleRegistry::instance().lookup("XCRDAPI.dll", "DStorageGetFactory");
    CHECK(addr != 0, "DStorageGetFactory is registered for XCRDAPI.dll");
    if (addr == 0) return 1;
    auto get_factory = reinterpret_cast<GetFactoryFn>(addr);

    wchar_t temp_dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp_dir);
    const std::wstring path = std::wstring(temp_dir) + L"sre-ia2-verify.bin";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE, "temp file created");
    if (h != INVALID_HANDLE_VALUE) {
        const char payload[] = "dstorage-verify";
        DWORD written = 0;
        WriteFile(h, payload, sizeof(payload), &written, nullptr);
        CloseHandle(h);
    }

    test_guids_and_factory(get_factory);
    void* factory = nullptr;
    if (get_factory(k_dstorage_factory_iid, &factory) == k_s_ok && factory) {
        test_staging(factory);
        test_open_file(factory, path, k_dstorage_file_iid);
        test_status_array(factory);
        test_queue(factory, path);
    }
    test_concurrency(get_factory);

    DeleteFileW(path.c_str());
    std::printf("\n%d FAIL, %d CONCERN\n", g_fail, g_concern);
    if (g_fail == 0) std::printf("No hard failures in the IA2 checks\n");
    return g_fail == 0 ? 0 : 1;
}
