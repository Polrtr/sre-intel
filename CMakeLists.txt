cmake_minimum_required(VERSION 3.20)

project(SRE_INTEL VERSION 0.3.0 DESCRIPTION "CPU rendering experiments with optional LARP-AMD runtime" LANGUAGES CXX)

include(CTest)

add_library(sre_core
    src/framebuffer.cpp
    src/translation.cpp
    src/geometry.cpp
    src/mesh.cpp
    src/memory.cpp
)
add_library(sre::core ALIAS sre_core)
target_include_directories(sre_core PUBLIC include)
target_compile_features(sre_core PUBLIC cxx_std_17)

function(sre_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /EHsc)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

sre_enable_warnings(sre_core)
add_executable(sre-intel src/main.cpp)
target_link_libraries(sre-intel PRIVATE sre::core)
sre_enable_warnings(sre-intel)

if(WIN32)
    # Native DXGI/D3D12 preflight; advisory only and never blocks game startup.
    add_executable(sre-hardware-check src/hardware_check_win.cpp)
    target_compile_features(sre-hardware-check PRIVATE cxx_std_17)
    target_link_libraries(sre-hardware-check PRIVATE d3d12 dxgi)
    sre_enable_warnings(sre-hardware-check)
endif()

if(BUILD_TESTING)
    add_executable(sre-tests tests/sre_tests.cpp)
    target_link_libraries(sre-tests PRIVATE sre::core)
    sre_enable_warnings(sre-tests)
    add_test(NAME sre-tests COMMAND sre-tests)

    if(WIN32)
        add_executable(larp-launcher-stub tests/launcher_stub.cpp)
        sre_enable_warnings(larp-launcher-stub)

        find_program(SRE_POWERSHELL_EXECUTABLE NAMES pwsh powershell)
        if(SRE_POWERSHELL_EXECUTABLE)
            add_test(NAME sre-launcher-smoke
                COMMAND "${SRE_POWERSHELL_EXECUTABLE}"
                    -NoProfile -ExecutionPolicy Bypass
                    -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher_smoke.ps1"
                    -RepositoryRoot "${CMAKE_CURRENT_SOURCE_DIR}"
                    -StubPath "$<TARGET_FILE:larp-launcher-stub>"
            )
        else()
            message(STATUS "PowerShell not found; Windows launcher smoke test is disabled")
        endif()
    endif()
endif()

# LARP-AMD is a separate GPL-3.0-or-later runtime, pinned as a submodule.
# It is intentionally not built as part of the default target.
set(LARP_AMD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/larp-amd")
if(EXISTS "${LARP_AMD_DIR}/Cargo.toml")
    find_program(CARGO_EXECUTABLE cargo)
    if(CARGO_EXECUTABLE)
        # Keep Cargo's default target directory, then copy the built runtime
        # to a stable location that the Windows launcher can always find.
        set(LARP_AMD_EXE "${LARP_AMD_DIR}/target/release/larp${CMAKE_EXECUTABLE_SUFFIX}")
        set(LARP_AMD_BIN "${CMAKE_CURRENT_SOURCE_DIR}/bin/larp${CMAKE_EXECUTABLE_SUFFIX}")
        add_custom_target(larp-amd-runtime
            COMMAND "${CARGO_EXECUTABLE}" build --release -p larp
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/bin"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${LARP_AMD_EXE}" "${LARP_AMD_BIN}"
            BYPRODUCTS "${LARP_AMD_BIN}"
            WORKING_DIRECTORY "${LARP_AMD_DIR}"
            COMMENT "Building the pinned LARP-AMD runtime and staging it in bin/"
            VERBATIM
        )
    else()
        message(STATUS "Cargo not found; LARP-AMD build target is disabled")
    endif()
else()
    message(STATUS "LARP-AMD submodule not initialized; run git submodule update --init --recursive")
endif()
