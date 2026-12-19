#include "sre/dstorage_hle.hpp"

#include "sre/larp_hle.hpp"

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

// Xbox DirectStorage HLE. See include/sre/dstorage_hle.hpp for the measured
// call sites and IIDs. The console vtable order is the one measured from the
// title (factory slot 8 = SetStagingBufferSize, slot 10 = CreateQueue1) plus
// the public GDK reference for the methods in between. Unsupported methods are
// logged and fail with E_NOTIMPL; nothing is reported as done when it is not.

namespace sre {

// {62959D11-D45F-4884-A0A3-F7862EA243AE} IDStorageFactoryX.
const std::uint8_t k_dstorage_factory_iid[16] = {
    0x11, 0x9D, 0x95, 0x62, 0x5F, 0xD4, 0x84, 0x48,
    0xA0, 0xA3, 0xF7, 0x86, 0x2E, 0xA2, 0x43, 0xAE};

// {43704F9F-27C6-4A9F-8815-D16527894DF4} IDStorageFileX.
const std::uint8_t k_dstorage_file_iid[16] = {
    0x9F, 0x4F, 0x70, 0x43, 0xC6, 0x27, 0x9F, 0x4A,
    0x88, 0x15, 0xD1, 0x65, 0x27, 0x89, 0x4D, 0xF4};

// {CD66D752-2786-44F7-9070-E2A6FDAD3F1B} IDStorageStatusArrayX (measured).
const std::uint8_t k_dstorage_status_array_iid[16] = {
    0x52, 0xD7, 0x66, 0xCD, 0x86, 0x27, 0xF7, 0x44,
    0x90, 0x70, 0xE2, 0xA6, 0xFD, 0xAD, 0x3F, 0x1B};

// {3C02CB0C-C050-4195-99A1-A1CE94BA33C5} IDStorageQueueX1 (measured).
const std::uint8_t k_dstorage_queue_iid[16] = {
    0x0C, 0xCB, 0x02, 0x3C, 0x50, 0xC0, 0x95, 0x41,
    0x99, 0xA1, 0xA1, 0xCE, 0x94, 0xBA, 0x33, 0xC5};

namespace {

constexpr std::int32_t k_s_ok = 0;
constexpr std::int32_t k_e_notimpl = static_cast<std::int32_t>(0x80004001u);
constexpr std::int32_t k_e_nointerface =
    static_cast<std::int32_t>(0x80004002u);
constexpr std::int32_t k_e_fail = static_cast<std::int32_t>(0x80004005u);
constexpr std::int32_t k_e_invalidarg =
    static_cast<std::int32_t>(0x80070057u);
constexpr std::int32_t k_e_outofmemory =
    static_cast<std::int32_t>(0x8007000Eu);
constexpr std::int32_t k_e_pending = static_cast<std::int32_t>(0x8000000Au);
// Documented DirectStorage codes (dstorageerr.h, FACILITY_GAME).
constexpr std::int32_t k_e_ds_invalid_queue_capacity =
    static_cast<std::int32_t>(0x89240003u);
constexpr std::int32_t k_e_ds_end_of_file =
    static_cast<std::int32_t>(0x89240007u);
constexpr std::int32_t k_e_ds_file_not_open =
    static_cast<std::int32_t>(0x8924000Bu);
constexpr std::int32_t k_e_ds_invalid_destination_size =
    static_cast<std::int32_t>(0x8924000Fu);
constexpr std::int32_t k_e_ds_queue_closed =
    static_cast<std::int32_t>(0x89240010u);
constexpr std::int32_t k_e_ds_index_bound =
    static_cast<std::int32_t>(0x89240015u);
constexpr std::int32_t k_e_ds_invalid_file_handle =
    static_cast<std::int32_t>(0x89240017u);
constexpr std::int32_t k_e_ds_invalid_source_type =
    static_cast<std::int32_t>(0x8924001Bu);
constexpr std::int32_t k_e_ds_staging_buffer_locked =
    static_cast<std::int32_t>(0x8924001Fu);
constexpr std::int32_t k_e_ds_invalid_staging_buffer_size =
    static_cast<std::int32_t>(0x89240020u);
constexpr std::int32_t k_e_ds_invalid_status_array =
    static_cast<std::int32_t>(0x89240023u);
// Upper bound for the staging buffer: 256 MiB is the runtime's default
// budget and far above the title's measured 32 MiB.
constexpr std::uint32_t k_max_staging_size = 256u * 1024u * 1024u;

const std::uint8_t k_iunknown_iid[16] = {0, 0, 0, 0, 0, 0, 0, 0,
                                        0xC0, 0, 0, 0, 0, 0, 0, 0x46};
// {82397587-7CD5-453B-A02E-31379BD64656} PC IDStorageStatusArray, accepted by
// the console status array too (the console reuses the PC id for it).
const std::uint8_t k_status_array_pc_iid[16] = {
    0x87, 0x75, 0x39, 0x82, 0xD5, 0x7C, 0x3B, 0x45,
    0xA0, 0x2E, 0x31, 0x37, 0x9B, 0xD6, 0x46, 0x56};
// {A3F6649A-8C2C-4B3A-8B6E-10186A04B9BC} IDStorageQueueX (base).
const std::uint8_t k_queue_base_iid[16] = {
    0x9A, 0x64, 0xF6, 0xA3, 0x2C, 0x8C, 0x3A, 0x4B,
    0x8B, 0x6E, 0x10, 0x18, 0x6A, 0x04, 0xB9, 0xBC};
// {3AF5C948-6297-426C-BFFC-8F18959FB87B} IDStorageQueueX2.
const std::uint8_t k_queue_x2_iid[16] = {
    0x48, 0xC9, 0xF5, 0x3A, 0x97, 0x62, 0x6C, 0x42,
    0xBF, 0xFC, 0x8F, 0x18, 0x95, 0x9F, 0xB8, 0x7B};

bool iid_equals(const void* a, const std::uint8_t* b) {
    return a && std::memcmp(a, b, 16) == 0;
}

std::string guid_text(const void* p) {
    if (!p) return "<null>";
    const auto* b = static_cast<const std::uint8_t*>(p);
    std::uint32_t d1 = 0;
    std::uint16_t d2 = 0, d3 = 0;
    std::memcpy(&d1, b, 4);
    std::memcpy(&d2, b + 4, 2);
    std::memcpy(&d3, b + 6, 2);
    char buf[64];
    std::snprintf(buf, sizeof(buf),
                  "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  static_cast<unsigned long>(d1), d2, d3, b[8], b[9], b[10],
                  b[11], b[12], b[13], b[14], b[15]);
    return buf;
}

void log_line(const char* format, ...) {
    std::FILE* f = std::fopen("sre-dstorage.log", "a");
    if (!f) return;
    std::va_list args;
    va_start(args, format);
    std::vfprintf(f, format, args);
    va_end(args);
    std::fputc('\n', f);
    std::fflush(f);
    std::fclose(f);
}

// Narrow a wide string for logging without depending on the CRT locale.
std::string narrow(const wchar_t* w) {
    if (!w) return "<null>";
    std::string out;
    for (std::size_t i = 0; i < 260 && w[i]; ++i) {
        out.push_back(w[i] < 128 ? static_cast<char>(w[i]) : '?');
    }
    return out;
}

std::string hex_prefix(const void* p, std::size_t len) {
    if (!p) return "<null>";
    const auto* b = static_cast<const std::uint8_t*>(p);
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(digits[b[i] >> 4]);
        out.push_back(digits[b[i] & 0xF]);
        out.push_back(' ');
    }
    return out;
}

// ---------------------------------------------------------------------------
// Console ABI structures (declared from the public GDK reference: field order
// and offsets only, no Microsoft header is copied).
// ---------------------------------------------------------------------------

struct ConsoleRequest {
    std::uint64_t options;         // +0   DSTORAGE_REQUEST_OPTIONS
    std::uint64_t destination;     // +8
    std::uint16_t destination_page_offset; // +16
    std::uint8_t destination_padding[6];   // +18 padding of the source union
    std::uint32_t destination_size;        // +24
    std::uint64_t source;          // +32  IDStorageFileX* or source address
    std::uint64_t file_offset;     // +40
    std::uint32_t source_size;     // +48
    std::uint32_t intermediate_size; // +52
    std::uint64_t cancellation_tag;  // +56
    std::uint64_t name;             // +64
};
static_assert(sizeof(ConsoleRequest) == 72, "DSTORAGE_REQUEST is 72 bytes");
static_assert(offsetof(ConsoleRequest, destination) == 8, "documented offset");
static_assert(offsetof(ConsoleRequest, destination_size) == 24,
              "documented offset");
static_assert(offsetof(ConsoleRequest, source) == 32, "documented offset");
static_assert(offsetof(ConsoleRequest, file_offset) == 40,
              "documented offset");
static_assert(offsetof(ConsoleRequest, source_size) == 48,
              "documented offset");
static_assert(offsetof(ConsoleRequest, cancellation_tag) == 56,
              "documented offset");
static_assert(offsetof(ConsoleRequest, name) == 64, "documented offset");

// ---------------------------------------------------------------------------
// Live object registry: a COM pointer the title passes must be one of ours and
// still alive. A stale pointer is rejected instead of dereferenced.
// ---------------------------------------------------------------------------

struct FileObject;
struct StatusArrayObject;
struct QueueObject;

std::mutex g_registry_mutex;
std::set<FileObject*> g_live_files;
std::set<StatusArrayObject*> g_live_status_arrays;
std::set<QueueObject*> g_live_queues;

template <typename T>
bool is_live(const std::set<T*>& set, T* object) {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    return object && set.count(object) != 0;
}

// ---------------------------------------------------------------------------
// IDStorageFileX: 0 QI, 1 AddRef, 2 Release, 3 Close, 4 GetHandle.
// ---------------------------------------------------------------------------

struct FileObject {
    const std::uint64_t* vtable;
    std::atomic<std::uint32_t> refs;
    HANDLE handle;
    std::mutex handle_mutex; // guards handle: Close vs queue I/O
};

std::int32_t file_query_interface(FileObject* self, const void* riid,
                                  void** out) {
    if (!out) return k_e_invalidarg;
    *out = nullptr;
    if (iid_equals(riid, k_dstorage_file_iid) ||
        iid_equals(riid, k_iunknown_iid)) {
        self->refs.fetch_add(1);
        *out = self;
        return k_s_ok;
    }
    log_line("IDStorageFileX::QueryInterface %s -> E_NOINTERFACE",
             guid_text(riid).c_str());
    return k_e_nointerface;
}

std::uint32_t file_add_ref(FileObject* self) {
    return self->refs.fetch_add(1) + 1;
}

std::uint32_t file_release(FileObject* self) {
    const std::uint32_t previous = self->refs.fetch_sub(1);
    if (previous == 1) {
        {
            std::lock_guard<std::mutex> lock(g_registry_mutex);
            g_live_files.erase(self);
        }
#ifdef _WIN32
        if (self->handle) CloseHandle(self->handle);
#endif
        delete self;
        return 0;
    }
    return previous - 1;
}

void file_close(FileObject* self) {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(self->handle_mutex);
    if (self->handle) {
        CloseHandle(self->handle);
        self->handle = nullptr;
    }
#endif
    log_line("IDStorageFileX::Close");
}

HANDLE file_get_handle(FileObject* self) {
    std::lock_guard<std::mutex> lock(self->handle_mutex);
    return self->handle;
}

const std::uint64_t g_file_vtable[] = {
    reinterpret_cast<std::uint64_t>(&file_query_interface),
    reinterpret_cast<std::uint64_t>(&file_add_ref),
    reinterpret_cast<std::uint64_t>(&file_release),
    reinterpret_cast<std::uint64_t>(&file_close),
    reinterpret_cast<std::uint64_t>(&file_get_handle),
};

// ---------------------------------------------------------------------------
// IDStorageStatusArrayX: 0 QI, 1 AddRef, 2 Release, 3 IsComplete, 4 GetHResult.
// ---------------------------------------------------------------------------

struct StatusArrayObject {
    const std::uint64_t* vtable;
    std::atomic<std::uint32_t> refs;
    std::uint32_t capacity;
    std::mutex mutex;
    std::vector<std::int32_t> results;
    std::vector<bool> complete;
};

std::int32_t status_array_query_interface(StatusArrayObject* self,
                                          const void* riid, void** out) {
    if (!out) return k_e_invalidarg;
    *out = nullptr;
    if (iid_equals(riid, k_dstorage_status_array_iid) ||
        iid_equals(riid, k_status_array_pc_iid) ||
        iid_equals(riid, k_iunknown_iid)) {
        self->refs.fetch_add(1);
        *out = self;
        return k_s_ok;
    }
    log_line("IDStorageStatusArrayX::QueryInterface %s -> E_NOINTERFACE",
             guid_text(riid).c_str());
    return k_e_nointerface;
}

std::uint32_t status_array_add_ref(StatusArrayObject* self) {
    return self->refs.fetch_add(1) + 1;
}

std::uint32_t status_array_release(StatusArrayObject* self) {
    const std::uint32_t previous = self->refs.fetch_sub(1);
    if (previous == 1) {
        {
            std::lock_guard<std::mutex> lock(g_registry_mutex);
            g_live_status_arrays.erase(self);
        }
        delete self;
        return 0;
    }
    return previous - 1;
}

bool status_array_is_complete(StatusArrayObject* self, std::uint32_t index) {
    if (!self) return false;
    std::lock_guard<std::mutex> lock(self->mutex);
    if (index >= self->capacity) return false;
    return self->complete[index];
}

std::int32_t status_array_get_hresult(StatusArrayObject* self,
                                      std::uint32_t index) {
    if (!self) return k_e_invalidarg;
    std::lock_guard<std::mutex> lock(self->mutex);
    if (index >= self->capacity) return k_e_ds_index_bound;
    // dstorage.h: while the requests have not completed the result is
    // E_PENDING, never S_OK.
    if (!self->complete[index]) return k_e_pending;
    return self->results[index];
}

const std::uint64_t g_status_array_vtable[] = {
    reinterpret_cast<std::uint64_t>(&status_array_query_interface),
    reinterpret_cast<std::uint64_t>(&status_array_add_ref),
    reinterpret_cast<std::uint64_t>(&status_array_release),
    reinterpret_cast<std::uint64_t>(&status_array_is_complete),
    reinterpret_cast<std::uint64_t>(&status_array_get_hresult),
};

// ---------------------------------------------------------------------------
// IDStorageQueueX1: 0 QI, 1 AddRef, 2 Release,
// 3 EnqueueRequest, 4 EnqueueStatus, 5 EnqueueSignal, 6 Submit,
// 7 CancelRequestsWithTag, 8 Close, 9 GetErrorEvent, 10 RetrieveErrorRecord,
// 11 Query, 12 EnqueueSetEvent.
// ---------------------------------------------------------------------------

enum class PendingKind { request, status, signal, set_event };

struct PendingItem {
    PendingKind kind = PendingKind::request;
    ConsoleRequest request{};
    StatusArrayObject* status_array = nullptr;
    std::uint32_t status_index = 0;
    void* fence = nullptr;
    std::uint64_t fence_value = 0;
    HANDLE event = nullptr;
};

struct QueueObject {
    const std::uint64_t* vtable;
    std::atomic<std::uint32_t> refs;
    std::mutex mutex;
    std::vector<PendingItem> pending;
    HANDLE error_event;
    std::int32_t last_error;
    bool closed;
    std::uint16_t capacity;
    std::string name;
    std::uint64_t requests;
    std::uint32_t source_type;
    std::uint64_t options;
};

// Executes one request synchronously. Returns S_OK, E_NOTIMPL for
// decompression/physical-page requests and the documented E_DSTORAGE_* code
// for bad destinations, source types, stale handles and closed files.
std::int32_t execute_request(const QueueObject& queue, const ConsoleRequest& r) {
    const bool zlib = (r.options & 1ull) != 0;
    const unsigned bcpack = static_cast<unsigned>((r.options >> 1) & 0xFull);
    const unsigned swizzle = static_cast<unsigned>((r.options >> 5) & 0xFFFFu);
    const bool destination_physical = ((r.options >> 21) & 1ull) != 0;
    const bool source_is_memory = ((r.options >> 22) & 1ull) != 0;
    const bool source_physical = ((r.options >> 23) & 1ull) != 0;
    if (zlib || bcpack != 0 || swizzle != 0 || destination_physical ||
        source_physical) {
        log_line("queue request: unsupported options=0x%llx (zlib=%d bcpack=%u "
                 "swizzle=%u dst_physical=%d src_physical=%d) -> E_NOTIMPL",
                 static_cast<unsigned long long>(r.options), zlib ? 1 : 0,
                 bcpack, swizzle, destination_physical ? 1 : 0,
                 source_physical ? 1 : 0);
        return k_e_notimpl;
    }
    // DSTORAGE_QUEUE_DESC SourceType: 0 file, 1 memory. A request whose
    // source kind does not match the queue is invalid.
    const bool memory_queue = queue.source_type == 1;
    if (memory_queue != source_is_memory) {
        log_line("queue request: queue source_type=%lu but request memory=%d "
                 "-> E_DSTORAGE_INVALID_SOURCE_TYPE",
                 static_cast<unsigned long>(queue.source_type),
                 source_is_memory ? 1 : 0);
        return k_e_ds_invalid_source_type;
    }
    if (r.source_size == 0) return k_s_ok;
    auto* destination = reinterpret_cast<void*>(r.destination);
    if (!destination) {
        log_line("queue request: null destination -> E_INVALIDARG");
        return k_e_invalidarg;
    }
    if (r.destination_size < r.source_size) {
        log_line("queue request: destination_size=%lu < source_size=%lu -> "
                 "E_DSTORAGE_INVALID_DESTINATION_SIZE",
                 static_cast<unsigned long>(r.destination_size),
                 static_cast<unsigned long>(r.source_size));
        return k_e_ds_invalid_destination_size;
    }
    if (source_is_memory) {
        if (r.source == 0) {
            log_line("queue request: null memory source -> E_INVALIDARG");
            return k_e_invalidarg;
        }
        std::memcpy(destination, reinterpret_cast<const void*>(r.source),
                    r.source_size);
        return k_s_ok;
    }
#ifdef _WIN32
    auto* file = reinterpret_cast<FileObject*>(r.source);
    if (!file) {
        log_line("queue request: null IDStorageFileX -> "
                 "E_DSTORAGE_INVALID_FILE_HANDLE");
        return k_e_ds_invalid_file_handle;
    }
    {
        // Pin the object: the live set alone is a TOCTOU check, another
        // thread could Release the file right after it.
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        if (g_live_files.count(file) == 0) {
            log_line("queue request: file %p is not a live IDStorageFileX -> "
                     "E_DSTORAGE_INVALID_FILE_HANDLE",
                     static_cast<void*>(file));
            return k_e_ds_invalid_file_handle;
        }
        file->refs.fetch_add(1);
    }
    std::int32_t result = k_s_ok;
    {
        std::lock_guard<std::mutex> handle_lock(file->handle_mutex);
        HANDLE handle = file->handle;
        if (!handle) {
            log_line("queue request: file %p is closed -> "
                     "E_DSTORAGE_FILE_NOT_OPEN", static_cast<void*>(file));
            result = k_e_ds_file_not_open;
        } else {
            OVERLAPPED overlap{};
            overlap.Offset = static_cast<DWORD>(r.file_offset & 0xFFFFFFFFull);
            overlap.OffsetHigh = static_cast<DWORD>(r.file_offset >> 32);
            DWORD read = 0;
            if (!ReadFile(handle, destination, r.source_size, &read,
                          &overlap)) {
                log_line("queue request: ReadFile(offset=0x%llx size=%lu) "
                         "error=%lu -> E_FAIL",
                         static_cast<unsigned long long>(r.file_offset),
                         static_cast<unsigned long>(r.source_size),
                         static_cast<unsigned long>(GetLastError()));
                result = k_e_fail;
            } else if (read != r.source_size) {
                log_line("queue request: short read %lu of %lu -> "
                         "E_DSTORAGE_END_OF_FILE",
                         static_cast<unsigned long>(read),
                         static_cast<unsigned long>(r.source_size));
                result = k_e_ds_end_of_file;
            }
        }
    }
    file_release(file); // unpin; the caller's reference is separate
    return result;
#else
    log_line("queue request: file source on a non-Windows build -> E_NOTIMPL");
    return k_e_notimpl;
#endif
}

void queue_record_error_locked(QueueObject* self, std::int32_t hr) {
    self->last_error = hr;
#ifdef _WIN32
    if (self->error_event) SetEvent(self->error_event);
#endif
}

void queue_process_locked(QueueObject* self) {
    std::int32_t segment = k_s_ok;
    for (const PendingItem& item : self->pending) {
        switch (item.kind) {
        case PendingKind::request: {
            const std::int32_t hr = execute_request(*self, item.request);
            ++self->requests;
            if (hr != k_s_ok) {
                if (segment == k_s_ok) segment = hr;
                queue_record_error_locked(self, hr);
            }
            break;
        }
        case PendingKind::status: {
            StatusArrayObject* array = item.status_array;
            bool pinned = false;
            {
                // Pin under the registry lock: liveness alone is TOCTOU.
                std::lock_guard<std::mutex> lock(g_registry_mutex);
                if (array && g_live_status_arrays.count(array) != 0) {
                    array->refs.fetch_add(1);
                    pinned = true;
                }
            }
            if (!pinned) {
                queue_record_error_locked(self, k_e_ds_invalid_status_array);
                segment = k_s_ok;
                break;
            }
            {
                std::lock_guard<std::mutex> lock(array->mutex);
                if (item.status_index < array->capacity) {
                    array->results[item.status_index] = segment;
                    array->complete[item.status_index] = true;
                } else {
                    queue_record_error_locked(self, k_e_ds_index_bound);
                }
            }
            status_array_release(array); // unpin
            segment = k_s_ok;
            break;
        }
        case PendingKind::signal: {
            // No ID3D12Fence implementation exists in the software D3D12 yet:
            // record the failure instead of pretending the fence was signaled.
            // A signal does NOT consume a pending request failure: only a
            // status entry does.
            queue_record_error_locked(self, k_e_notimpl);
            log_line("IDStorageQueueX::EnqueueSignal fence=%p value=0x%llx -> "
                     "E_NOTIMPL (fence not signaled)",
                     item.fence,
                     static_cast<unsigned long long>(item.fence_value));
            break;
        }
        case PendingKind::set_event: {
#ifdef _WIN32
            if (item.event) SetEvent(item.event);
#endif
            log_line("IDStorageQueueX::EnqueueSetEvent %p",
                     static_cast<void*>(item.event));
            break;
        }
        }
    }
    self->pending.clear();
}

std::int32_t queue_query_interface(QueueObject* self, const void* riid,
                                   void** out) {
    if (!out) return k_e_invalidarg;
    *out = nullptr;
    if (iid_equals(riid, k_dstorage_queue_iid) ||
        iid_equals(riid, k_queue_base_iid) ||
        iid_equals(riid, k_queue_x2_iid) || iid_equals(riid, k_iunknown_iid)) {
        self->refs.fetch_add(1);
        *out = self;
        return k_s_ok;
    }
    log_line("IDStorageQueueX::QueryInterface %s -> E_NOINTERFACE",
             guid_text(riid).c_str());
    return k_e_nointerface;
}

std::uint32_t queue_add_ref(QueueObject* self) {
    return self->refs.fetch_add(1) + 1;
}

std::uint32_t queue_release(QueueObject* self) {
    const std::uint32_t previous = self->refs.fetch_sub(1);
    if (previous == 1) {
        {
            std::lock_guard<std::mutex> lock(g_registry_mutex);
            g_live_queues.erase(self);
        }
#ifdef _WIN32
        if (self->error_event) CloseHandle(self->error_event);
#endif
        delete self;
        return 0;
    }
    return previous - 1;
}

void queue_enqueue_request(QueueObject* self, const void* request) {
    if (!request) {
        log_line("IDStorageQueueX::EnqueueRequest <null> -> ignored");
        return;
    }
    PendingItem item;
    item.kind = PendingKind::request;
    std::memcpy(&item.request, request, sizeof(ConsoleRequest));
    std::lock_guard<std::mutex> lock(self->mutex);
    if (self->closed) {
        queue_record_error_locked(self, k_e_ds_queue_closed);
        log_line("IDStorageQueueX::EnqueueRequest on a closed queue -> "
                 "E_DSTORAGE_QUEUE_CLOSED (recorded)");
        return;
    }
    self->pending.push_back(item);
    // Console DirectStorage auto-submits when MORE THAN half of the queue
    // capacity is filled by requests since the last submission, unless
    // DSTORAGE_REQUEST_OPTIONS bit 0 (AUTO_SUBMIT_DISABLED) is set.
    if (self->capacity != 0 && (self->options & 1ull) == 0) {
        std::size_t request_count = 0;
        for (const PendingItem& pending : self->pending) {
            if (pending.kind == PendingKind::request) ++request_count;
        }
        if (request_count > static_cast<std::size_t>(self->capacity) / 2) {
            queue_process_locked(self);
        }
    }
}

void queue_enqueue_status(QueueObject* self, StatusArrayObject* array,
                          std::uint32_t index) {
    bool pinned = false;
    {
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        if (array && g_live_status_arrays.count(array) != 0) {
            array->refs.fetch_add(1);
            pinned = true;
        }
    }
    if (!pinned) {
        log_line("IDStorageQueueX::EnqueueStatus %p (not a live status array) "
                 "-> E_DSTORAGE_INVALID_STATUS_ARRAY (recorded)",
                 static_cast<void*>(array));
        std::lock_guard<std::mutex> lock(self->mutex);
        queue_record_error_locked(self, k_e_ds_invalid_status_array);
        return;
    }
    bool index_ok = true;
    {
        // A status entry is incomplete from the moment it is enqueued until
        // the requests before it complete.
        std::lock_guard<std::mutex> lock(array->mutex);
        if (index >= array->capacity) {
            index_ok = false;
        } else {
            array->complete[index] = false;
            array->results[index] = k_s_ok;
        }
    }
    if (!index_ok) {
        log_line("IDStorageQueueX::EnqueueStatus index=%lu >= capacity=%lu -> "
                 "E_DSTORAGE_INDEX_BOUND (recorded)",
                 static_cast<unsigned long>(index),
                 static_cast<unsigned long>(array->capacity));
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            queue_record_error_locked(self, k_e_ds_index_bound);
        }
        status_array_release(array);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(self->mutex);
        PendingItem item;
        item.kind = PendingKind::status;
        item.status_array = array;
        item.status_index = index;
        self->pending.push_back(item);
    }
    status_array_release(array); // the pending item is re-pinned when processed
}

void queue_enqueue_signal(QueueObject* self, void* fence,
                          std::uint64_t value) {
    std::lock_guard<std::mutex> lock(self->mutex);
    PendingItem item;
    item.kind = PendingKind::signal;
    item.fence = fence;
    item.fence_value = value;
    self->pending.push_back(item);
}

void queue_submit(QueueObject* self) {
    std::lock_guard<std::mutex> lock(self->mutex);
    queue_process_locked(self);
}

void queue_cancel_requests_with_tag(QueueObject* self, std::uint64_t mask,
                                    std::uint64_t value) {
    std::lock_guard<std::mutex> lock(self->mutex);
    std::size_t cancelled = 0;
    for (auto it = self->pending.begin(); it != self->pending.end();) {
        if (it->kind == PendingKind::request &&
            (it->request.cancellation_tag & mask) == value) {
            it = self->pending.erase(it);
            ++cancelled;
        } else {
            ++it;
        }
    }
    log_line("IDStorageQueueX::CancelRequestsWithTag mask=0x%llx value=0x%llx "
             "-> %lu cancelled",
             static_cast<unsigned long long>(mask),
             static_cast<unsigned long long>(value),
             static_cast<unsigned long>(cancelled));
}

void queue_close(QueueObject* self) {
    std::lock_guard<std::mutex> lock(self->mutex);
    queue_process_locked(self);
    self->closed = true;
    log_line("IDStorageQueueX::Close (requests=%llu last_error=0x%lx)",
             static_cast<unsigned long long>(self->requests),
             static_cast<unsigned long>(
                 static_cast<std::uint32_t>(self->last_error)));
}

HANDLE queue_get_error_event(QueueObject* self) {
    return self->error_event;
}

void queue_retrieve_error_record(QueueObject* self, void* record) {
    // The console error-record layout is not public: writing a guessed layout
    // into the caller's buffer would corrupt memory. Record the limitation.
    (void)record;
    log_line("IDStorageQueueX::RetrieveErrorRecord %p -> E_NOTIMPL (layout not "
             "public, buffer untouched, last_error=0x%lx)",
             record,
             static_cast<unsigned long>(
                 static_cast<std::uint32_t>(self->last_error)));
}

void queue_query(QueueObject* self, void* info, std::uint32_t flags) {
    (void)info;
    log_line("IDStorageQueueX::Query info=%p flags=0x%lx -> E_NOTIMPL (layout "
             "not public, buffer untouched, last_error=0x%lx)",
             info, static_cast<unsigned long>(flags),
             static_cast<unsigned long>(
                 static_cast<std::uint32_t>(self->last_error)));
}

void queue_enqueue_set_event(QueueObject* self, HANDLE event) {
    std::lock_guard<std::mutex> lock(self->mutex);
    PendingItem item;
    item.kind = PendingKind::set_event;
    item.event = event;
    self->pending.push_back(item);
}

const std::uint64_t g_queue_vtable[] = {
    reinterpret_cast<std::uint64_t>(&queue_query_interface),
    reinterpret_cast<std::uint64_t>(&queue_add_ref),
    reinterpret_cast<std::uint64_t>(&queue_release),
    reinterpret_cast<std::uint64_t>(&queue_enqueue_request),
    reinterpret_cast<std::uint64_t>(&queue_enqueue_status),
    reinterpret_cast<std::uint64_t>(&queue_enqueue_signal),
    reinterpret_cast<std::uint64_t>(&queue_submit),
    reinterpret_cast<std::uint64_t>(&queue_cancel_requests_with_tag),
    reinterpret_cast<std::uint64_t>(&queue_close),
    reinterpret_cast<std::uint64_t>(&queue_get_error_event),
    reinterpret_cast<std::uint64_t>(&queue_retrieve_error_record),
    reinterpret_cast<std::uint64_t>(&queue_query),
    reinterpret_cast<std::uint64_t>(&queue_enqueue_set_event),
};

QueueObject* create_queue() {
#ifdef _WIN32
    auto* queue = new (std::nothrow) QueueObject{
        g_queue_vtable,
        1,
        {},
        {},
        CreateEventW(nullptr, TRUE, FALSE, nullptr),
        k_s_ok,
        false,
        0,
        {},
        0,
        0,
        0};
#else
    auto* queue = new (std::nothrow) QueueObject{
        g_queue_vtable, 1, {}, {}, nullptr, k_s_ok, false, 0, {}, 0, 0, 0};
#endif
    if (queue) {
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        g_live_queues.insert(queue);
    }
    return queue;
}

// ---------------------------------------------------------------------------
// IDStorageFactoryX: 0 QI, 1 AddRef, 2 Release,
// 3 CreateQueue, 4 OpenFile, 5 CreateStatusArray, 6 SetCpuAffinity,
// 7 SetDebugFlags, 8 SetStagingBufferSize, 9 GetStats, 10 CreateQueue1.
// ---------------------------------------------------------------------------

struct FactoryObject {
    const std::uint64_t* vtable = nullptr;
    std::atomic<std::uint32_t> refs{1};
    std::mutex staging_mutex;
    std::uint32_t staging_size = 0;
    void* staging_buffer = nullptr;
    std::atomic<std::uint32_t> debug_flags{0};
    std::atomic<std::uint64_t> cpu_affinity{0};
};

FactoryObject g_factory;

std::size_t queue_count() {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    return g_live_queues.size();
}

std::size_t file_count() {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    return g_live_files.size();
}

std::int32_t factory_query_interface(FactoryObject* self, const void* riid,
                                     void** out) {
    if (!out) return k_e_invalidarg;
    *out = nullptr;
    if (iid_equals(riid, k_dstorage_factory_iid) ||
        iid_equals(riid, k_iunknown_iid)) {
        self->refs.fetch_add(1);
        *out = self;
        log_line("IDStorageFactoryX::QueryInterface %s -> S_OK",
                 guid_text(riid).c_str());
        return k_s_ok;
    }
    log_line("IDStorageFactoryX::QueryInterface %s -> E_NOINTERFACE",
             guid_text(riid).c_str());
    return k_e_nointerface;
}

std::uint32_t factory_add_ref(FactoryObject* self) {
    return self->refs.fetch_add(1) + 1;
}

std::uint32_t factory_release(FactoryObject* self) {
    const std::uint32_t previous = self->refs.fetch_sub(1);
    if (previous <= 1) {
        self->refs.store(1); // singleton: never freed
        return 1;
    }
    return previous - 1;
}

std::int32_t factory_create_queue_common(FactoryObject* /*self*/,
                                         const void* desc, const void* riid,
                                         void** out, const char* which,
                                         bool has_options) {
    if (!out) return k_e_invalidarg;
    *out = nullptr;
    if (!riid || !desc) return k_e_invalidarg;
    if (!iid_equals(riid, k_dstorage_queue_iid) &&
        !iid_equals(riid, k_queue_base_iid) &&
        !iid_equals(riid, k_queue_x2_iid) &&
        !iid_equals(riid, k_iunknown_iid)) {
        log_line("IDStorageFactoryX::%s riid=%s -> E_NOINTERFACE", which,
                 guid_text(riid).c_str());
        return k_e_nointerface;
    }
    // DSTORAGE_QUEUE_DESC: +0 SourceType, +8 Capacity, +10 Priority, +16 Name.
    const auto* p = static_cast<const std::uint8_t*>(desc);
    std::uint32_t source_type = 0;
    std::uint16_t capacity = 0;
    std::int32_t priority = 0;
    const char* name = nullptr;
    std::memcpy(&source_type, p, 4);
    std::memcpy(&capacity, p + 8, 2);
    std::memcpy(&priority, p + 10, 4);
    std::memcpy(&name, p + 16, 8);
    if (source_type > 1) {
        log_line("IDStorageFactoryX::%s source_type=%lu -> "
                 "E_DSTORAGE_INVALID_SOURCE_TYPE",
                 which, static_cast<unsigned long>(source_type));
        return k_e_ds_invalid_source_type;
    }
    if (capacity == 0) {
        log_line("IDStorageFactoryX::%s capacity=0 -> "
                 "E_DSTORAGE_INVALID_QUEUE_CAPACITY", which);
        return k_e_ds_invalid_queue_capacity;
    }
    std::uint64_t options = 0;
    if (has_options) {
        // DSTORAGE_QUEUE_DESC1 is 32 bytes: the base descriptor + Options.
        std::memcpy(&options, p + 24, 8);
        if ((options & ~1ull) != 0) {
            log_line("IDStorageFactoryX::%s Options=0x%llx -> E_NOTIMPL (only "
                     "AUTO_SUBMIT_DISABLED is understood)",
                     which, static_cast<unsigned long long>(options));
            return k_e_notimpl;
        }
    }
    QueueObject* queue = create_queue();
    if (!queue) return k_e_outofmemory;
    queue->capacity = capacity;
    queue->source_type = source_type;
    queue->options = options;
    queue->name = name ? std::string(name) : std::string();
    log_line("IDStorageFactoryX::%s riid=%s -> queue=%p source_type=%lu "
             "capacity=%u priority=%ld options=0x%llx name=%s",
             which, guid_text(riid).c_str(), static_cast<void*>(queue),
             static_cast<unsigned long>(source_type),
             static_cast<unsigned>(capacity), static_cast<long>(priority),
             static_cast<unsigned long long>(options), queue->name.c_str());
    *out = queue;
    return k_s_ok;
}

std::int32_t factory_create_queue(FactoryObject* self, const void* desc,
                                  const void* riid, void** out) {
    return factory_create_queue_common(self, desc, riid, out, "CreateQueue",
                                       false);
}

std::int32_t factory_create_queue1(FactoryObject* self, const void* desc1,
                                   const void* riid, void** out) {
    // DSTORAGE_QUEUE_DESC1 is 32 bytes: 24 base + Options at +0x18. Reading 48
    // was an out-of-bounds read of the caller's descriptor.
    if (desc1) {
        log_line("IDStorageFactoryX::CreateQueue1 desc1=%s",
                 hex_prefix(desc1, 32).c_str());
    }
    return factory_create_queue_common(self, desc1, riid, out, "CreateQueue1",
                                       true);
}

std::int32_t factory_open_file(FactoryObject* /*self*/, const wchar_t* path,
                               const void* riid, void** out) {
    if (!out) return k_e_invalidarg;
    *out = nullptr;
    if (!path || !riid) return k_e_invalidarg;
    if (!iid_equals(riid, k_dstorage_file_iid) &&
        !iid_equals(riid, k_iunknown_iid)) {
        log_line("IDStorageFactoryX::OpenFile path=%s riid=%s -> E_NOINTERFACE",
                 narrow(path).c_str(), guid_text(riid).c_str());
        return k_e_nointerface;
    }
#ifdef _WIN32
    // The virtual-drive table rewrites G:\ (title package) and T:\ (title
    // temp) to host folders; any other path reaches the host unchanged.
    std::wstring host = files::host_path(path);
    if (host.empty()) host = path;
    HANDLE handle =
        CreateFileW(host.c_str(), GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    const std::string host_text = narrow(host.c_str());
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        log_line("IDStorageFactoryX::OpenFile path=%s host=%s -> "
                 "HRESULT_FROM_WIN32(%lu)",
                 narrow(path).c_str(), host_text.c_str(),
                 static_cast<unsigned long>(error));
        return static_cast<std::int32_t>(0x80070000u | (error & 0xFFFFu));
    }
    auto* file = new (std::nothrow) FileObject{g_file_vtable, 1, handle, {}};
    if (!file) {
        CloseHandle(handle);
        return k_e_outofmemory;
    }
    {
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        g_live_files.insert(file);
    }
    *out = file;
    log_line("IDStorageFactoryX::OpenFile path=%s host=%s -> IDStorageFileX "
             "handle=%p",
             narrow(path).c_str(), host_text.c_str(),
             static_cast<void*>(handle));
    return k_s_ok;
#else
    log_line("IDStorageFactoryX::OpenFile path=%s -> E_NOTIMPL "
             "(non-Windows build)", narrow(path).c_str());
    return k_e_notimpl;
#endif
}

std::int32_t factory_create_status_array(FactoryObject* /*self*/,
                                         std::uint32_t capacity,
                                         const char* name, const void* riid,
                                         void** out) {
    if (!out) return k_e_invalidarg;
    *out = nullptr;
    if (!riid) return k_e_invalidarg;
    if (capacity == 0 || capacity > 0x10000) {
        log_line("IDStorageFactoryX::CreateStatusArray capacity=%lu -> "
                 "E_INVALIDARG (supported 1..65536)",
                 static_cast<unsigned long>(capacity));
        return k_e_invalidarg;
    }
    if (!iid_equals(riid, k_dstorage_status_array_iid) &&
        !iid_equals(riid, k_status_array_pc_iid) &&
        !iid_equals(riid, k_iunknown_iid)) {
        log_line("IDStorageFactoryX::CreateStatusArray riid=%s -> "
                 "E_NOINTERFACE", guid_text(riid).c_str());
        return k_e_nointerface;
    }
    auto* array = new (std::nothrow) StatusArrayObject{
        g_status_array_vtable,
        1,
        capacity,
        {},
        std::vector<std::int32_t>(capacity, k_s_ok),
        std::vector<bool>(capacity, true)};
    if (!array) return k_e_outofmemory;
    {
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        g_live_status_arrays.insert(array);
    }
    *out = array;
    log_line("IDStorageFactoryX::CreateStatusArray capacity=%lu name=%s "
             "riid=%s -> %p",
             static_cast<unsigned long>(capacity), name ? name : "<null>",
             guid_text(riid).c_str(), static_cast<void*>(array));
    return k_s_ok;
}

std::int32_t factory_set_cpu_affinity(FactoryObject* self,
                                     std::uint64_t affinity) {
    self->cpu_affinity.store(affinity);
    log_line("IDStorageFactoryX::SetCpuAffinity affinity=0x%llx -> S_OK",
             static_cast<unsigned long long>(affinity));
    return k_s_ok;
}

void factory_set_debug_flags(FactoryObject* self, std::uint32_t flags) {
    self->debug_flags.store(flags);
    log_line("IDStorageFactoryX::SetDebugFlags flags=0x%lx (stored)",
             static_cast<unsigned long>(flags));
}

std::int32_t factory_set_staging_buffer_size(FactoryObject* self,
                                             std::uint32_t size) {
    if (size > k_max_staging_size) {
        log_line("IDStorageFactoryX::SetStagingBufferSize size=0x%lx -> "
                 "E_DSTORAGE_INVALID_STAGING_BUFFER_SIZE (max 0x%lx)",
                 static_cast<unsigned long>(size),
                 static_cast<unsigned long>(k_max_staging_size));
        return k_e_ds_invalid_staging_buffer_size;
    }
    if ((queue_count() > 0 || file_count() > 0) &&
        size != self->staging_size) {
        log_line("IDStorageFactoryX::SetStagingBufferSize size=0x%lx with "
                 "live objects -> E_DSTORAGE_STAGING_BUFFER_LOCKED",
                 static_cast<unsigned long>(size));
        return k_e_ds_staging_buffer_locked;
    }
    std::lock_guard<std::mutex> lock(self->staging_mutex);
    if (size == self->staging_size && (size == 0 || self->staging_buffer)) {
        log_line("IDStorageFactoryX::SetStagingBufferSize size=0x%lx "
                 "(unchanged) -> S_OK", static_cast<unsigned long>(size));
        return k_s_ok;
    }
#ifdef _WIN32
    void* buffer = nullptr;
    if (size != 0) {
        buffer = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE,
                              PAGE_READWRITE);
        if (!buffer) {
            log_line("IDStorageFactoryX::SetStagingBufferSize size=0x%lx -> "
                     "E_OUTOFMEMORY", static_cast<unsigned long>(size));
            return k_e_outofmemory;
        }
    }
    if (self->staging_buffer) {
        VirtualFree(self->staging_buffer, 0, MEM_RELEASE);
    }
    self->staging_buffer = buffer;
    self->staging_size = size;
    // The staging buffer is the future decompression target: raw reads go
    // straight to the caller's destination and compression is E_NOTIMPL, so
    // nothing consumes it yet. It is reserved and tracked as the title asked.
    log_line("IDStorageFactoryX::SetStagingBufferSize size=0x%lx (%lu bytes) "
             "-> reserved %p (S_OK)",
             static_cast<unsigned long>(size),
             static_cast<unsigned long>(size), buffer);
    return k_s_ok;
#else
    log_line("IDStorageFactoryX::SetStagingBufferSize size=0x%lx -> "
             "E_NOTIMPL (non-Windows build)",
             static_cast<unsigned long>(size));
    return k_e_notimpl;
#endif
}

void factory_get_stats(FactoryObject* /*self*/, void* stats) {
    // DSTORAGE_STATS layout is not public: writing a guess would corrupt the
    // caller's buffer. Log the limitation instead.
    log_line("IDStorageFactoryX::GetStats %p -> E_NOTIMPL (layout not public, "
             "buffer untouched)", stats);
}

const std::uint64_t g_factory_vtable[] = {
    reinterpret_cast<std::uint64_t>(&factory_query_interface),
    reinterpret_cast<std::uint64_t>(&factory_add_ref),
    reinterpret_cast<std::uint64_t>(&factory_release),
    reinterpret_cast<std::uint64_t>(&factory_create_queue),
    reinterpret_cast<std::uint64_t>(&factory_open_file),
    reinterpret_cast<std::uint64_t>(&factory_create_status_array),
    reinterpret_cast<std::uint64_t>(&factory_set_cpu_affinity),
    reinterpret_cast<std::uint64_t>(&factory_set_debug_flags),
    reinterpret_cast<std::uint64_t>(&factory_set_staging_buffer_size),
    reinterpret_cast<std::uint64_t>(&factory_get_stats),
    reinterpret_cast<std::uint64_t>(&factory_create_queue1),
};

// XCRDAPI.dll!DStorageGetFactory(REFIID riid, void** ppv)
std::int32_t hle_DStorageGetFactory(const void* riid, void** out) {
    log_line("DStorageGetFactory riid=%s out=%p", guid_text(riid).c_str(),
             static_cast<void*>(out));
    if (!riid || !out) return k_e_invalidarg;
    *out = nullptr;
    if (iid_equals(riid, k_dstorage_factory_iid) ||
        iid_equals(riid, k_iunknown_iid)) {
        g_factory.refs.fetch_add(1);
        *out = &g_factory;
        return k_s_ok;
    }
    return k_e_nointerface;
}

} // namespace

void register_dstorage_module() {
    // Set the vtable once, before any thread can obtain the factory. Writing
    // it in DStorageGetFactory would race with concurrent callers.
    g_factory.vtable = g_factory_vtable;
    HleRegistry::instance().register_module(HleModule{
        "xcrdapi",
        {"XCRDAPI.dll"},
        {{"DStorageGetFactory",
          reinterpret_cast<std::uint64_t>(&hle_DStorageGetFactory)}},
    });
}

DStorageDiagnostics dstorage_diagnostics() {
    DStorageDiagnostics diagnostics;
    {
        std::lock_guard<std::mutex> lock(g_factory.staging_mutex);
        diagnostics.staging_buffer_size = g_factory.staging_size;
        diagnostics.staging_buffer_address = reinterpret_cast<std::uint64_t>(
            g_factory.staging_buffer);
    }
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    diagnostics.live_files = g_live_files.size();
    diagnostics.live_status_arrays = g_live_status_arrays.size();
    diagnostics.live_queues = g_live_queues.size();
    return diagnostics;
}

} // namespace sre
