# hdslaveOS-SP16 build.
#
# One target platform per build tree, chosen at configure time (plan §13, §15):
#   APP_PLATFORM = imx6      the TORAIZ SP-16 (armel, glibc 2.13; toolchain/cross.cmake)
#                  linux     the Linux desktop host (x86-64, aarch64, armv7hf)
#                  headless  tests and CI: virtual clock, offline audio, offscreen display
#   reserved (not implemented yet): macos, windows, android
# The platform implies the operating system (APP_OS) whose base/os implementation is compiled.
cmake_minimum_required(VERSION 3.25)

project(hdslaveos-sp16 VERSION 0.0.3 LANGUAGES C CXX)
set(app_release_suffix "$ENV{SP16_RELEASE_SUFFIX}")
if(NOT app_release_suffix STREQUAL "" AND NOT app_release_suffix STREQUAL "-experimental")
    message(FATAL_ERROR "SP16_RELEASE_SUFFIX must be empty or -experimental")
endif()
set(APP_VERSION "${PROJECT_VERSION}${app_release_suffix}")

# The boot menu displays the name and icon from the app-info note.
set(APP_DISPLAY_NAME "hdslaveOS-SP16")
set(APP_INFO_ID "io.github.hdslave.hdslaveos-sp16")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF) # plain ISO C++ (plan rule 10); also keeps the GNU `linux` macro undefined
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(APP_PLATFORM "linux" CACHE STRING "Target platform: imx6 | linux | headless (reserved: macos | windows | android)")
set_property(CACHE APP_PLATFORM PROPERTY STRINGS imx6 linux headless)
option(APP_BUILD_TESTS "Build the tests" ON)
option(APP_RT_CHECKS "Abort on allocation from a real-time thread (debug allocator hook)" OFF)
option(APP_SANITIZERS "Build with ASan + UBSan (host only)" OFF)
option(APP_WERROR "Treat warnings as errors" ON)
option(APP_LINUX_JACK "Linux desktop: JACK audio/MIDI backend (libjack is loaded at run time)" ON)
set(app_lto_default OFF)
if(APP_PLATFORM STREQUAL "imx6")
    set(app_lto_default ON)
endif()
option(APP_LTO "Link-time optimization of Release builds" ${app_lto_default})

include(cmake/Platform.cmake) # validates APP_PLATFORM, sets APP_OS
include(cmake/Flags.cmake)    # app_target_defaults(), app_module()
include(cmake/Deliverables.cmake) # app_deliverable(): the programs copied to deliverables/<build>/

add_subdirectory(third_party/zlib) # stock project import/export
add_subdirectory(third_party/dr_libs) # FLAC and MP3 samples
include(third_party/ableton-link/cmake_include/ConfigureAbletonLink.cmake)
ConfigureAbletonLink(${CMAKE_CURRENT_SOURCE_DIR}/third_party/ableton-link)
if(APP_PLATFORM STREQUAL "imx6" OR DEFINED SP16_ARCH_FLAGS)
    # The SP-16 toolchain emits Link's atomics inline in both the unit and headless builds and ships no libatomic.
    get_target_property(link_libraries Ableton::Link INTERFACE_LINK_LIBRARIES)
    list(REMOVE_ITEM link_libraries atomic)
    set_property(TARGET Ableton::Link PROPERTY INTERFACE_LINK_LIBRARIES "${link_libraries}")
endif()
add_subdirectory(third_party/serd) # LV2 Turtle metadata
add_subdirectory(third_party/clap) # PLUGIN tracks (header-only)
add_subdirectory(src)
add_subdirectory(tools)

if(APP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(third_party/catch2)
    add_subdirectory(tests)
endif()
