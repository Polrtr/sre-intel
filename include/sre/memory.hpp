#pragma once

#include <cstdint>
#include <string>

namespace sre {

struct SystemMemorySnapshot {
    std::uint64_t total_physical_bytes = 0;
    std::uint64_t available_physical_bytes = 0;
    std::uint32_t memory_load_percent = 0;
};

struct MemoryBudget {
    std::uint64_t available_bytes = 0;
    std::uint64_t safety_reserve_bytes = 0;
    std::uint64_t suggested_budget_bytes = 0;
};

// Reads system-wide physical RAM information. This is a snapshot, not a
// reservation: other processes can use memory immediately after the query.
bool query_system_memory(SystemMemorySnapshot& snapshot, std::string& error);

// Calculates a soft ceiling for allocations owned by SRE-INTEL.
// By default, keep aside at least 1 GiB and 25% of installed RAM.
MemoryBudget calculate_memory_budget(
    const SystemMemorySnapshot& snapshot,
    std::uint64_t minimum_reserve_bytes = 1024ull * 1024ull * 1024ull,
    std::uint32_t reserve_percent = 25) noexcept;

} // namespace sre