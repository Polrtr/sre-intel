cmake_minimum_required(VERSION 3.20)

project(SRE_INTEL
    VERSION 0.3.0
    DESCRIPTION "SRE-INTEL: unified CPU renderer integrated with the LARP-AMD runtime architecture (D3D12 command translation, software graphics backend, single-frame output)"
    LANGUAGES CXX
)

set(SRE_INTEL_CXX_STANDARD "17" CACHE STRING "C++ standard")
set(SRE_INTEL_BUILD_TESTS "ON" CACHE BOOL "Build the CTest test suite")
set(SRE_INTEL_SINGLE_FRAME_WIDTH 1280 CACHE INT "Default single-frame width")
set(SRE_INTEL_SINGLE_FRAME_HEIGHT 720 CACHE INT "Default single-frame height")

include(CTest)
include(GNUInstallDirs)

# ---------------------------------------------------------------------------
# Compiler warnings (g++ / clang / MSVC)
# ---------------------------------------------------------------------------
function(sre_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /EHsc)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# sre_core library — the unified runtime + CPU graphics backend
# ---------------------------------------------------------------------------
add_library(sre_core
    src/core.cpp
    src/framebuffer.cpp
    src/translation.cpp
    src/d3d12_commands.cpp
    src/cpu_device.cpp
    src/cpu_backend.cpp
    src/image.cpp
    src/runtime.cpp
    src/pe_loader.cpp
    src/larp_loader.cpp
    src/larp_hle.cpp
    src/dstorage_hle.cpp
    src/title_executor.cpp
    src/d3d12x_software.cpp
    src/d3d12x_com.cpp
    src/alloc_tracker.cpp
    src/memory_guard.cpp
    src/tls_redirect.cpp
)

add_library(sre::core ALIAS sre_core)

target_include_directories(sre_core PUBLIC include)
target_compile_features(sre_core PUBLIC cxx_std_${SRE_INTEL_CXX_STANDARD})

# IID_IUnknown (and other base COM GUIDs) come from the Windows uuid library;
# the D3D12 interface GUIDs are defined in d3d12x_com.cpp with INITGUID.
if(WIN32)
    target_link_libraries(sre_core PUBLIC uuid)
endif()

# LARP-AMD derived components are integrated under the GPL-3.0-or-later
# licence of LARP-AMD (see LICENSE and THIRD_PARTY_NOTICES.txt).
sre_enable_warnings(sre_core)

# ---------------------------------------------------------------------------
# sre-intel-cli executable
# Windows file names are case-insensitive, so the CLI cannot be called
# sre-intel.exe while the GUI launcher is SRE-INTEL.exe (they would be the
# same file). The launcher keeps the requested SRE-INTEL.exe name; the CLI
# is sre-intel-cli.exe.
# ---------------------------------------------------------------------------
add_executable(sre-intel-cli src/main.cpp)
set_target_properties(sre-intel-cli PROPERTIES OUTPUT_NAME "sre-intel-cli")
target_link_libraries(sre-intel-cli PRIVATE sre::core)
if(WIN32)
    # NtQueryInformationProcess for the page-heap PEB patch.
    target_link_libraries(sre-intel-cli PRIVATE ntdll)
endif()
sre_enable_warnings(sre-intel-cli)

target_compile_definitions(sre-intel-cli PRIVATE
    "SRE_INTEL_DEFAULT_FRAME_WIDTH=${SRE_INTEL_SINGLE_FRAME_WIDTH}"
    "SRE_INTEL_DEFAULT_FRAME_HEIGHT=${SRE_INTEL_SINGLE_FRAME_HEIGHT}"
)

# ---------------------------------------------------------------------------
# SRE-INTEL.exe launcher (Win32 GUI over the real runtime)
# ---------------------------------------------------------------------------
if(WIN32)
    add_executable(SRE-INTEL WIN32 launcher/main.cpp)
    target_link_libraries(SRE-INTEL PRIVATE sre::core comdlg32 shell32 gdi32
                                           user32)
    sre_enable_warnings(SRE-INTEL)
endif()

# ---------------------------------------------------------------------------
# sre-tests — deterministic correctness tests (CTest)
# ---------------------------------------------------------------------------
if(SRE_INTEL_BUILD_TESTS AND BUILD_TESTING)
    # One self-contained CTest executable per test file (each has its own
    # main()). This keeps test binaries small and isolated on modest
    # hardware, and lets CTest run/report them independently.
    set(SRE_INTEL_TESTS
        sre_tests
        test_runtime
        test_translation
        test_backend
        test_framebuffer
        test_memory
        test_single_frame
        test_pe_loader
        test_loader_binding
        test_title_executor
        test_d3d12x_software
        test_d3d12x_com
        test_dstorage_hle
        test_alloc_tracker
        test_memory_guard
    )
    foreach(ts IN ITEMS ${SRE_INTEL_TESTS})
        add_executable(${ts} tests/${ts}.cpp)
        target_link_libraries(${ts} PRIVATE sre::core)
        sre_enable_warnings(${ts})
        add_test(NAME ${ts} COMMAND ${ts})
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS sre_core DESTINATION lib)
install(TARGETS sre-intel-cli DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)
