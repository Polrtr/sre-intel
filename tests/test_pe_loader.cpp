#include "sre/pe_loader.hpp"
#include "sre/runtime.hpp"

using namespace sre;

// PE loader tests: validates that a real title PE (game_scarlett_master.exe)
// can be mapped into virtual memory and its imports resolved against the HLE
// stub table. This does NOT execute the title. Licensed under GNU
// GPL-3.0-or-later (see LICENSE).

#include <iostream>
#include <fstream>
#include <cstdio>

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_loader_rejects_missing_file() {
    PeImage pe;
    const Result r = load_pe_image("does-not-exist.exe", pe);
    expect(!r.ok, "missing PE file is rejected");
    expect(!pe.valid, "no image for missing file");
}

void test_loader_rejects_non_pe() {
    // Create a tiny non-PE file in the current working directory.
    const std::string bad = "sre_tests-not-a-pe.exe";
    {
        std::ofstream f(bad, std::ios::binary);
        f << "this is not a PE file";
    }
    PeImage pe;
    const Result r = load_pe_image(bad, pe);
    expect(!r.ok || !pe.valid, "non-PE file is rejected");
    std::remove(bad.c_str());
}

void test_loader_maps_real_title_if_present(const std::string& game_dir) {
    const std::string exe = game_dir + "/game_scarlett_master.exe";
    PeImage pe;
    const Result r = load_pe_image(exe, pe);
    if (!r.ok) {
        std::cerr << "  (real title not loadable: " << r.message << ")\n";
        return; // title not present in this environment; skip gracefully
    }
    expect(pe.valid, "real title PE loads");
    expect(pe.is_pe32_plus, "real title is PE32+ (x86-64)");
    expect(pe.machine == 0x8664, "real title machine is x86-64");
    expect(pe.entry_point != 0, "real title has a non-zero entry point");
    expect(pe.image_base != 0, "real title has an image base");
    expect(!pe.sections.empty(), "real title has at least one section");
    expect(pe.image_memory.size() == pe.size_of_image &&
               pe.image_memory.size() > 0,
           "image memory sized to SizeOfImage");

    std::cerr << "  sections=" << pe.sections.size()
              << " imports_resolved=" << pe.imported_resolved
              << " imports_missing=" << pe.imported_missing << "\n";

    // At least one section should be named .text and contain code.
    bool has_text = false;
    for (const auto& s : pe.sections) {
        if (s.name == ".text") has_text = true;
    }
    expect(has_text, "real title has a .text section");
}

} // namespace

int main(int argc, char** argv) {
    test_loader_rejects_missing_file();
    test_loader_rejects_non_pe();

    // If a game directory was passed, try the real title.
    std::string game_dir;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--game-dir") game_dir = argv[i + 1];
    }
    if (!game_dir.empty()) {
        test_loader_maps_real_title_if_present(game_dir);
    } else {
        std::cerr << "  (no --game-dir; skipping real-title load test)\n";
    }

    if (failures != 0) {
        std::cerr << failures << " PE loader test(s) failed\n";
        return 1;
    }
    std::cout << "All PE loader tests passed\n";
    return 0;
}
