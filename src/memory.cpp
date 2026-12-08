#include "sre/memory.hpp"

#include <algorithm>
#include <limits>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace sre {
namespace {

bool percentage_of(std::uint64_t value,
                   std::uint32_t percent,
                   std::uint64_t& result) noexcept {
    const std::uint64_t whole = value / 100u;
    const std::uint64_t remainder = value % 100u;
    if (percent != 0u &&
        whole > std::numeric_limits<std::uint64_t>::max() / percent) {
        return false;
    }
    result = whole * percent + (remainder * percent) / 100u;
    return true;
}

#if defined(__unix__) || defined(__APPLE__)
bool multiply_pages(long pages, long page_size, std::uint64_t& bytes) noexcept {
    if (pages <= 0 || page_size <= 0) {
        return false;
    }
    const auto count = static_cast<std::uint64_t>(pages);
    const auto size = static_cast<std::uint64_t>(page_size);
    if (count > std::numeric_limits<std::uint64_t>::max() / size) {
        return false;
    }
    bytes = count * size;
    return true;
}
#endif

} // namespace

bool query_system_memory(SystemMemorySnapshot& snapshot, std::string& error) {
    SystemMemorySnapshot result{};

#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status) == 0) {
        error = "GlobalMemoryStatusEx failed with Win32 error " +
                std::to_string(GetLastError());
        return false;
    }
    result.total_physical_bytes = status.ullTotalPhys;
    result.available_physical_bytes = status.ullAvailPhys;
    result.memory_load_percent = status.dwMemoryLoad;
#elif defined(__unix__) || defined(__APPLE__)
    const long total_pages = sysconf(_SC_PHYS_PAGES);
    const long available_pages = sysconf(_SC_AVPHYS_PAGES);
    const long page_size = sysconf(_SC_PAGESIZE);
    if (!multiply_pages(total_pages, page_size, result.total_physical_bytes) ||
        !multiply_pages(available_pages, page_size,
                        result.available_physical_bytes)) {
        error = "sysconf could not report valid physical memory values";
        return false;
    }
    if (result.available_physical_bytes > result.total_physical_bytes) {
        result.available_physical_bytes = result.total_physical_bytes;
    }
    const auto used = result.total_physical_bytes -
                      result.available_physical_bytes;
    result.memory_load_percent = static_cast<std::uint32_t>(
        (static_cast<long double>(used) * 100.0L) /
        static_cast<long double>(result.total_physical_bytes));
#else
    error = "system memory query is not implemented for this platform";
    return false;
#endif

    if (result.total_physical_bytes == 0u) {
        error = "system reported zero total physical memory";
        return false;
    }
    if (result.available_physical_bytes > result.total_physical_bytes) {
        result.available_physical_bytes = result.total_physical_bytes;
    }
    result.memory_load_percent =
        std::min<std::uint32_t>(result.memory_load_percent, 100u);

    snapshot = result;
    error.clear();
    return true;
}

MemoryBudget calculate_memory_budget(const SystemMemorySnapshot& snapshot,
                                     std::uint64_t minimum_reserve_bytes,
                                     std::uint32_t reserve_percent) noexcept {
    const std::uint64_t available =
        snapshot.total_physical_bytes == 0u
            ? 0u
            : std::min(snapshot.available_physical_bytes,
                       snapshot.total_physical_bytes);

    // Keep at least 1 GiB (by default) or the configured percentage.
    // Clamp the percentage to avoid pathological caller-supplied values.
    const std::uint32_t safe_percent =
        std::min<std::uint32_t>(reserve_percent, 90u);
    std::uint64_t percentage_reserve = 0u;
    if (!percentage_of(snapshot.total_physical_bytes, safe_percent,
                       percentage_reserve)) {
        percentage_reserve = snapshot.total_physical_bytes;
    }

    const std::uint64_t reserve =
        std::max(minimum_reserve_bytes, percentage_reserve);
    const std::uint64_t suggested =
        available > reserve ? available - reserve : 0u;

    return {available, reserve, suggested};
}

} // namespace sre