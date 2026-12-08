cmake_minimum_required(VERSION 3.20)

project(SRE_INTEL
    VERSION 0.1.0
    DESCRIPTION "Experimental CPU-based 3D rendering and graphics optimization engine"
    LANGUAGES CXX
)

add_executable(sre-intel
    src/main.cpp
    src/framebuffer.cpp
)

target_include_directories(sre-intel PRIVATE include)
target_compile_features(sre-intel PRIVATE cxx_std_17)

if(MSVC)
    target_compile_options(sre-intel PRIVATE /W4 /permissive-)
else()
    target_compile_options(sre-intel PRIVATE -Wall -Wextra -Wpedantic)
endif()
