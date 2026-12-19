#pragma once

// PE loader for Xbox Series titles.
// Reads a PE32+ (x86-64) image, maps its sections into a virtual memory
// buffer owned by SRE-INTEL, and resolves its Import Address Table against a
// minimal HLE stub table. This is the first concrete step toward letting the
// title's code reside in memory; it does NOT execute the entry point and does
// NOT imply the game runs. Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sre {

// One imported function as resolved by the loader.
struct ImportedFunction {
    std::string dll;
    std::string name;
    std::uint64_t address = 0;   // resolved HLE stub address, or 0 if missing
    bool resolved = false;
};

// One mapped section of the PE image.
struct PeSection {
    std::string name;
    std::uint64_t virtual_address = 0;
    std::uint64_t virtual_size = 0;
    std::uint64_t raw_address = 0;   // offset into PeImage::image_memory
    std::uint64_t raw_size = 0;
};

// One PE import descriptor found in the image. The title's import directory
// is not referenced from the optional header, but the descriptor array still
// exists in .rdata: it names the DLL of every thunk list and distinguishes
// named imports from imports by ordinal (IMAGE_ORDINAL_FLAG64 | ordinal).
struct ImportDescriptor {
    std::string dll;
    std::uint32_t original_thunk_rva = 0; // INT (0: the IAT is the INT)
    std::uint32_t first_thunk_rva = 0;    // IAT
};

// A PE image loaded into SRE-INTEL's virtual memory. All bytes live in
// image_memory; section raw_address values are offsets into that buffer.
struct PeImage {
    bool valid = false;
    bool is_pe32_plus = false;   // true for PE32+ (x86-64)
    std::uint16_t machine = 0;
    std::uint64_t entry_point = 0;   // RVA of the entry point
    std::uint64_t image_base = 0;
    std::uint64_t size_of_image = 0;
    std::vector<std::uint8_t> image_memory;   // virtual memory image
    std::vector<PeSection> sections;
    std::vector<ImportedFunction> imports;
    std::vector<ImportDescriptor> import_descriptors;
    std::uint64_t imported_resolved = 0;
    std::uint64_t imported_missing = 0;
    bool tls_has_callbacks = false;         // Whether TLS directory has valid callbacks
};

// Scan the mapped image's .rdata for the (unreferenced) PE import descriptor
// array. A candidate descriptor must have zero timestamp/forwarder, a DLL name
// ending in ".dll", mapped INT/IAT RVAs and a plausible first thunk.
std::vector<ImportDescriptor> find_import_descriptors(const PeImage& image);

// Load and map a PE image from path into virtual memory. Returns a descriptive
// error for invalid/truncated files. The image is not executed.
Result load_pe_image(const std::string& path, PeImage& out);

// Resolve a single import against the minimal HLE stub table. Returns true if
// a stub exists for the given dll!name. The address is a synthetic SRE-INTEL
// HLE handle, not a real function pointer into the title.
bool resolve_import_stub(const std::string& dll,
                         const std::string& name,
                         std::uint64_t& out_address);

// Name of the synthetic HLE module that owns stub addresses.
extern const char* sre_hle_module_name;

} // namespace sre
