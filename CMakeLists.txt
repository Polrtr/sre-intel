cmake_minimum_required(VERSION 3.20)

project(SRE_INTEL
    VERSION 0.2.0
    DESCRIPTION "Experimental CPU renderer and graphics command translation prototype"
    LANGUAGES CXX
)

include(CTest)

add_library(sre_core
    src/framebuffer.cpp
    src/translation.cpp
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

if(BUILD_TESTING)
    add_executable(sre-tests tests/sre_tests.cpp)
    target_link_libraries(sre-tests PRIVATE sre::core)
    sre_enable_warnings(sre-tests)
    add_test(NAME sre-tests COMMAND sre-tests)
endif()
