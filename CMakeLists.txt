cmake_minimum_required(VERSION 3.21)
project(PerfectAim CXX)

# A VISE plugin (https://github.com/letilav0/VISE): plugins\PerfectAim.asi beside vise_core.dll, controlled from
# the VISE menu. It needs nothing but VISE's C ABI header (sdk/vise.h, from the VISE 0.9.10 SDK, ABI 1.10) and the
# menu's extension table (sdk/vise_menu_ext.h, menu extension ABI 1.2).

set(PERFECTAIM_VERSION "dev" CACHE STRING "Version written to vise.log at load (CI passes the release tag)")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # static runtime: no VC++ DLLs needed

add_library(PerfectAim SHARED src/perfectaim.cpp)
target_include_directories(PerfectAim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/sdk)
set_target_properties(PerfectAim PROPERTIES PREFIX "" SUFFIX ".asi")
target_compile_options(PerfectAim PRIVATE /W4 /utf-8 /EHsc)
target_compile_definitions(PerfectAim PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN
                           PERFECTAIM_VERSION="${PERFECTAIM_VERSION}")
