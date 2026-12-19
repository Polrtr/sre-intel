#include "sre/runtime.hpp"
#include "sre/larp_loader.hpp"

using namespace sre;

// Runtime lifecycle tests

#include <cstring>
#include <iostream>

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_init_and_shutdown() {
    Config config;
    config.cpu_only = true;
    config.single_frame = false;
    config.width = 64;
    config.height = 32;

    Runtime runtime;
    const Result r = runtime.init(config);
    expect(r.ok, "runtime init succeeds");
    expect(runtime.state() == State::Ready, "state is Ready after init");
    expect(runtime.cpu_only(), "cpu_only is reflected");
    expect(!runtime.hardware_gpu_created(),
           "--cpu-only creates no physical GPU");

    const Result s = runtime.shutdown();
    expect(s.ok, "runtime shutdown succeeds");
    expect(runtime.state() == State::Shutdown, "state is Shutdown after shutdown");
}

void test_cpu_only_rejects_gpu() {
    Config config;
    config.cpu_only = true;
    config.width = 32;
    config.height = 32;

    Runtime runtime;
    expect(runtime.init(config).ok, "cpu-only init ok");
    expect(!runtime.hardware_gpu_created(), "no hardware GPU in cpu-only mode");
    runtime.shutdown();
}

void test_load_game_missing_dir() {
    Config config;
    config.cpu_only = true;
    config.width = 16;
    config.height = 16;

    Runtime runtime;
    runtime.init(config);
    const Result r = runtime.load_game("");
    expect(!r.ok, "load_game with empty dir fails");
    expect(!runtime.game_info().valid, "no game info after failed load");
    runtime.shutdown();
}

void test_topological_dll_order() {
    const std::vector<std::string> names = {"A.dll", "B.dll", "C.dll"};
    const std::vector<std::pair<std::string, std::string>> edges = {
        {"A.dll", "B.dll"}, {"B.dll", "C.dll"}};
    const auto order = sre::topological_dll_order(names, edges);
    auto pos = [&](const std::string& n) {
        for (std::size_t i = 0; i < order.size(); ++i)
            if (order[i] == n) return i;
        return static_cast<std::size_t>(-1);
    };
    expect(order.size() == 3, "topological order keeps every name");
    expect(pos("C.dll") < pos("B.dll") && pos("B.dll") < pos("A.dll"),
           "dependencies come before their dependents");

    // A cycle keeps every name (never drops one).
    const auto cyclic = sre::topological_dll_order(
        {"X.dll", "Y.dll"}, {{"X.dll", "Y.dll"}, {"Y.dll", "X.dll"}});
    expect(cyclic.size() == 2, "cycle keeps every name");
}

void test_apply_dir64_relocations_delta() {
    sre::PeImage img;
    img.valid = true;
    img.image_base = 0x140000000;
    img.size_of_image = 0x3000;
    img.image_memory.assign(0x3000, 0);
    img.sections.push_back(sre::PeSection{".reloc", 0x1000, 0x1000, 0, 0});
    img.sections.push_back(sre::PeSection{".data", 0x2000, 0x1000, 0, 0});

    // One relocation block: page 0x2000, size 12, entry DIR64 offset 0x10.
    const std::uint32_t page = 0x2000;
    const std::uint32_t block = 12;
    const std::uint16_t entry = static_cast<std::uint16_t>((10u << 12) | 0x10);
    std::memcpy(img.image_memory.data() + 0x1000, &page, 4);
    std::memcpy(img.image_memory.data() + 0x1004, &block, 4);
    std::memcpy(img.image_memory.data() + 0x1008, &entry, 2);

    const std::uint64_t value = 0x140000000ull + 0x2000 + 0x10;
    std::memcpy(img.image_memory.data() + 0x2010, &value, 8);

    const std::uint64_t applied = sre::apply_dir64_relocations(img, 0x1000);
    std::uint64_t got = 0;
    std::memcpy(&got, img.image_memory.data() + 0x2010, 8);
    expect(applied == 1, "one DIR64 entry applied");
    expect(got == value + 0x1000, "DIR64 value adjusted by the delta");
}

} // namespace

int main() {
    test_init_and_shutdown();
    test_cpu_only_rejects_gpu();
    test_load_game_missing_dir();
    test_topological_dll_order();
    test_apply_dir64_relocations_delta();

    if (failures != 0) {
        std::cerr << failures << " runtime test(s) failed\n";
        return 1;
    }
    std::cout << "All runtime tests passed\n";
    return 0;
}
