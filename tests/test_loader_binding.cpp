// Regression tests for the descriptor/binding hardening added by IA 2:
// duplicate descriptors, ordinal 0, section validation of the thunk arrays
// and preservation of the original IAT value.
#include "sre/larp_hle.hpp"
#include "sre/larp_loader.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

using namespace sre;

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

PeImage make_image() {
    PeImage img;
    img.valid = true;
    img.image_base = 0x10000000;
    img.size_of_image = 0x4000;
    img.image_memory.assign(0x4000, 0);
    img.sections.push_back(PeSection{".rdata", 0x1000, 0x3000, 0, 0x3000});
    return img;
}

void put_u32(PeImage& img, std::uint64_t at, std::uint32_t v) {
    std::memcpy(img.image_memory.data() + at, &v, 4);
}

void put_u64(PeImage& img, std::uint64_t at, std::uint64_t v) {
    std::memcpy(img.image_memory.data() + at, &v, 8);
}

std::uint64_t get_u64(const PeImage& img, std::uint64_t at) {
    std::uint64_t v = 0;
    std::memcpy(&v, img.image_memory.data() + at, 8);
    return v;
}

void put_str(PeImage& img, std::uint64_t at, const char* s) {
    std::memcpy(img.image_memory.data() + at, s, std::strlen(s) + 1);
}

void register_test_module() {
    HleModule m;
    m.name = "loader-binding-test";
    m.dlls = {"loader-test.dll"};
    m.exports = {{"LoaderFn", 0xD00Dull}};
    HleRegistry::instance().register_module(m);
}

// Two descriptors with the same (OFT, FT) must bind their slots only once.
void test_duplicate_descriptors() {
    PeImage img = make_image();
    put_str(img, 0x1200, "LoaderFn");
    put_u64(img, 0x1400, 0x1200);
    put_u64(img, 0x1600, 0x1200);
    img.import_descriptors.push_back(
        ImportDescriptor{"loader-test.dll", 0x1400, 0x1600});
    img.import_descriptors.push_back(
        ImportDescriptor{"loader-test.dll", 0x1400, 0x1600});
    register_test_module();
    HleResolver resolver(/*allow_host_pass_through=*/false);
    IatBindResult out;
    expect(bind_iat(img, resolver, out).ok,
           "bind_iat with duplicate descriptors succeeds");
    expect(out.slots_scanned == 1, "duplicate descriptor is bound once");
    expect(out.bindings.size() == 1, "duplicate descriptor yields one binding");
    expect(get_u64(img, 0x1600) == 0xD00Dull,
           "duplicate descriptor slot is bound to the HLE address");
}

// The descriptor scanner must not treat IMAGE_ORDINAL_FLAG64 | 0 as a thunk.
void test_ordinal_zero_rejected() {
    PeImage img = make_image();
    put_str(img, 0x1200, "LoaderFn");
    put_str(img, 0x1500, "loader-test.dll");
    put_u32(img, 0x1300, 0x1400); // OFT
    put_u32(img, 0x1308, 0);      // timestamp/forwarder
    put_u32(img, 0x130C, 0x1500); // Name
    put_u32(img, 0x1310, 0x1600); // FT
    put_u64(img, 0x1400, 0x8000000000000000ull); // ordinal 0
    expect(find_import_descriptors(img).empty(),
           "ordinal 0 is not accepted as a plausible import thunk");
}

// A descriptor whose IAT lies outside any mapped section must be ignored:
// the binding pass may not read or write those bytes.
void test_unmapped_thunk_not_touched() {
    PeImage img = make_image();
    img.sections.clear();
    img.sections.push_back(PeSection{".rdata", 0x1000, 0x1000, 0, 0x1000});
    put_str(img, 0x1200, "LoaderFn");
    put_u64(img, 0x1400, 0x1200);                 // INT: mapped
    put_u64(img, 0x3000, 0xAAAAAAAAAAAAAAAAull);  // IAT: inside image_memory,
                                                 // outside every section
    img.import_descriptors.push_back(
        ImportDescriptor{"loader-test.dll", 0x1400, 0x3000});
    register_test_module();
    HleResolver resolver(/*allow_host_pass_through=*/false);
    IatBindResult out;
    expect(bind_iat(img, resolver, out).ok,
           "bind_iat with an unmapped IAT succeeds");
    expect(out.slots_scanned == 0, "unmapped IAT slot is not scanned");
    expect(get_u64(img, 0x3000) == 0xAAAAAAAAAAAAAAAAull,
           "unmapped IAT slot is not written");
}

// OFT == 0 means the IAT is also the INT: the pre-binding value must survive
// in the binding record for diagnostics.
void test_original_value_preserved() {
    PeImage img = make_image();
    put_str(img, 0x1200, "LoaderFn");
    put_u64(img, 0x1600, 0x1200);
    img.import_descriptors.push_back(
        ImportDescriptor{"loader-test.dll", 0, 0x1600});
    register_test_module();
    HleResolver resolver(/*allow_host_pass_through=*/false);
    IatBindResult out;
    expect(bind_iat(img, resolver, out).ok, "bind_iat with OFT==0 succeeds");
    expect(out.bindings.size() == 1, "OFT==0 yields one binding");
    if (!out.bindings.empty()) {
        expect(out.bindings[0].original_value == 0x1200,
               "original IAT value is preserved before binding");
    }
    expect(get_u64(img, 0x1600) == 0xD00Dull, "OFT==0 slot is bound");
}

// The descriptor scanner itself must not report the same record twice.
void test_find_descriptors_dedupes() {
    PeImage img = make_image();
    put_str(img, 0x1200, "LoaderFn");
    put_str(img, 0x1500, "loader-test.dll");
    put_u64(img, 0x1400, 0x1200);
    put_u64(img, 0x1600, 0x1200);
    const std::uint32_t desc[] = {0x1400, 0, 0, 0x1500, 0x1600};
    std::memcpy(img.image_memory.data() + 0x1300, desc, sizeof(desc));
    std::memcpy(img.image_memory.data() + 0x1320, desc, sizeof(desc));
    expect(find_import_descriptors(img).size() == 1,
           "identical descriptors are deduplicated by the scanner");
}

} // namespace

int main() {
    test_duplicate_descriptors();
    test_ordinal_zero_rejected();
    test_unmapped_thunk_not_touched();
    test_original_value_preserved();
    test_find_descriptors_dedupes();

    if (failures != 0) {
        std::cerr << failures << " loader binding test(s) failed\n";
        return 1;
    }
    std::cout << "All loader binding tests passed\n";
    return 0;
}
