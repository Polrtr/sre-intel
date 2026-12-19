#pragma once

// LARP-AMD loader design ported to C++17 for SRE-INTEL.
// Provides PE image preparation (patch so the Windows loader maps it without
// executing the entry point), import resolution against an HLE resolver, and
// module loading. No physical GPU is required.
// Adapted from larp-loader / larp-pe (GPL-3.0-or-later). See THIRD_PARTY_NOTICES.txt.

#include "sre/core.hpp"
#include "sre/pe_loader.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sre {

// Who provides a bound import. Mirrors larp-loader::Provenance.
enum class ImportProvenance {
    Hle,        // Our implementation of the console API
    Host,       // The host's own implementation (Windows API sets)
    Title,      // A DLL the title ships, mapped like the executable
    Unknown,
};

// How an import was resolved. Mirrors larp-loader::Resolution.
struct ImportResolution {
    bool found = false;
    std::uint64_t address = 0;
    ImportProvenance provenance = ImportProvenance::Unknown;

    static ImportResolution make_found(std::uint64_t addr,
                                       ImportProvenance prov) {
        return {true, addr, prov};
    }
    static ImportResolution make_missing() {
        return {false, 0, ImportProvenance::Unknown};
    }
    explicit operator bool() const noexcept { return found; }
};

// Supplies an address for each `dll!symbol` the title imports.
// Mirrors larp-loader::ImportResolver. Implementations compare dll names
// case-insensitively (as the PE stores them).
class ImportResolver {
public:
    virtual ~ImportResolver() = default;

    /// Where an import would come from, without binding anything.
    virtual ImportResolution resolve(const std::string& dll,
                                     const std::string& symbol) const = 0;

    /// Classify an import's provenance without binding.
    ImportProvenance classify(const std::string& dll,
                              const std::string& symbol) const {
        auto r = resolve(dll, symbol);
        return r ? r.provenance : ImportProvenance::Unknown;
    }
};

// One HLE export: a DLL function name and its stub address.
struct HleExport {
    std::string name;
    std::uint64_t address = 0;
};

// One HLE module: a set of DLL names it serves, plus its exports.
struct HleModule {
    std::string name;
    std::vector<std::string> dlls;
    std::vector<HleExport> exports;
};

// Registry of HLE exports. Looks up `dll!symbol` and returns the stub
// address. Mirrors larp-hle::registry.
class HleRegistry {
public:
    static HleRegistry& instance();

    /// Register a module's exports. Returns false if a duplicate export
    /// would be overwritten (first registration wins).
    bool register_module(const HleModule& module);

    /// Look up `dll!symbol`. Returns the stub address or 0 if not found.
    std::uint64_t lookup(const std::string& dll,
                         const std::string& symbol) const;

    /// Look up a symbol by name alone (the title resolves many APIs through
    /// GetProcAddress by name, independent of the DLL string). Returns the
    /// stub address or 0.
    std::uint64_t lookup_by_name(const std::string& symbol) const;

    /// All registered modules (for diagnostics).
    const std::vector<HleModule>& modules() const noexcept { return modules_; }

private:
    HleRegistry() = default;
    std::vector<HleModule> modules_;
    // Lowercase dll -> symbol -> address
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::uint64_t>>>> index_;
};

// Resolves a title's imports against the HLE registry, then the host
// (Windows API sets the console shares with PC), then Missing.
// Mirrors larp-hle::HleResolver.
class HleResolver : public ImportResolver {
public:
    explicit HleResolver(bool allow_host_pass_through = true);

    ImportResolution resolve(const std::string& dll,
                             const std::string& symbol) const override;

    /// Whether host DLLs are allowed as a fallback (pass-through).
    bool host_pass_through() const noexcept { return allow_host_; }
    void host_pass_through(bool v) noexcept { allow_host_ = v; }

private:
    bool allow_host_ = true;
    // Resolve against the host (kernel32, msvcrt, user32, dxgi, d3d12, ...).
    std::uint64_t resolve_host(const std::string& dll,
                               const std::string& symbol) const;
};

// Result of preparing a PE image for loading as a non-executing DLL.
// Mirrors larp-loader::PreparedImage.
struct PreparedPeImage {
    bool valid = false;
    std::string file_name;          // larp-image-<hash16>.dll
    std::vector<std::uint8_t> bytes;  // patched copy for the Windows loader
    PeImage info;                    // parsed from the original (imports, TLS, entry)
    std::string original_hash;       // BLAKE3 hex of the original (first 16 chars)
    std::uint64_t relocations_applied = 0;  // DIR64 relocations applied
};

// Patch a PE image so the Windows loader maps it like a DLL but runs none of
// its code and resolves none of its imports:
//   - marks IMAGE_FILE_DLL, clears entry point
//   - import directory points to its empty terminator, bound-import dir cleared
//   - TLS callback pointer cleared (static TLS still allocated)
//   - base relocation for TLS callbacks made a no-op
//   - FORCE_INTEGRITY cleared, checksum zeroed
// Pure byte manipulation; testable without the Windows loader.
Result prepare_pe_image(const std::vector<std::uint8_t>& original,
                        PreparedPeImage& out);

// Apply DIR64 base relocations from the .reloc section into image_memory.
// Each DIR64 entry adds `delta` (= actual load base - preferred image base)
// to the 8-byte value at the target address. When the image is mapped at its
// preferred base, delta is 0 and no value changes. Returns the number of
// DIR64 entries processed. Validates bounds at every step; silently skips
// out-of-range entries.
std::uint64_t apply_dir64_relocations(PeImage& image, std::int64_t delta);

/// Validate TLS directory format. Returns true if the TLS directory has
/// valid callback entries that can be safely walked.
bool validate_tls_directory(const PeImage& image);

// ---------------------------------------------------------------------------
// IAT binding
// ---------------------------------------------------------------------------

// One import slot discovered in the image's IAT/INT tables.
struct IatBinding {
    std::uint32_t slot_rva = 0;       // where the pointer lives
    std::uint32_t name_rva = 0;       // RVA of the NUL-terminated symbol name
    std::string name;
    bool resolved = false;
    ImportProvenance provenance = ImportProvenance::Unknown;
    std::uint64_t address = 0;        // resolved function address
    std::uint64_t original_value = 0; // slot content before binding
};

struct IatBindResult {
    std::uint64_t slots_scanned = 0;
    std::uint64_t resolved_hle = 0;
    std::uint64_t resolved_host = 0;
    std::uint64_t unresolved = 0;
    std::uint64_t stubbed = 0;     // unresolved slots bound to a logged trap
    std::uint64_t discarded = 0;   // entries in rejected false-positive groups
    std::vector<IatBinding> bindings;
};

// Discover the title's IAT/INT tables (arrays of 32-bit RVAs pointing at
// hint/name strings in .rdata), resolve every symbol through the resolver
// (HLE registry first, then host pass-through) and write the resolved
// addresses into the slots in image_memory.
//
// Unknown symbols inside an established IAT region are bound to a logged
// trap stub (returns E_NOTIMPL) so a name RVA is never executed as code;
// unknown symbols outside it are left UNCHANGED (never bound to an invented
// address) and counted as unresolved. The image must already have its
// relocations applied.
Result bind_iat(PeImage& image, const ImportResolver& resolver,
                IatBindResult& out);

// Same binding, applied to an image already mapped in memory (e.g. by the
// Windows loader through LoadLibraryExW): `memory` is the mapped image of
// `memory_size` bytes, with the section table describing its RVAs.
Result bind_iat_in_memory(std::uint8_t* memory, std::size_t memory_size,
                          const std::vector<PeSection>& sections,
                          std::uint64_t image_base,
                          const ImportResolver& resolver,
                          IatBindResult& out);

} // namespace sre
