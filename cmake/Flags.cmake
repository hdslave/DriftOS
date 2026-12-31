# Compiler flags and the module helper.
#
# app_module(<name> [SOURCES ...] [DEPS ...] [OS_SOURCES ...])
#   A static library app_<name> (alias app::<name>) with src/ on the include path. DEPS are other app::<module>
#   targets; tools/lint/check-deps.py checks that #include lines respect the same layer rules (plan §3.2).

set(APP_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wcast-align -Wunused -Woverloaded-virtual
                 -Wnull-dereference -Wdouble-promotion -Wformat=2 -Wimplicit-fallthrough)
if(APP_WERROR)
    list(APPEND APP_WARNINGS -Werror)
endif()

# Same floating-point rules everywhere: no contraction into fused multiply-add, so the scalar and SIMD paths of a
# kernel give the same bits on every architecture (plan §6.1 "no-fuse").
set(APP_FP_FLAGS -ffp-contract=off -fno-math-errno)

set(APP_ARCH_FLAGS "")
if(APP_ARCH STREQUAL "x86_64")
    list(APPEND APP_ARCH_FLAGS -msse2)
elseif(APP_ARCH STREQUAL "armv7" AND APP_PLATFORM STREQUAL "imx6")
    list(APPEND APP_ARCH_FLAGS -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -mthumb)
elseif(APP_ARCH STREQUAL "armv7")
    list(APPEND APP_ARCH_FLAGS -mfpu=neon)
endif()

# GCC on arm64 writes a wrong unwind entry for a function with a very large stack frame (over 320 KB) when
# -fstack-clash-protection is on, which is the default of Ubuntu's GCC (GCC bug 119610). An exception cannot leave such
# a function: the program ends, whatever catches it further up. The sanitizer builds have such frames in many tests,
# where a skip or a failed REQUIRE is an exception, and Release builds in the project import and export. So arm64 does
# without the option. tests/unit/base/test_exceptions.cpp checks it.
if(APP_ARCH STREQUAL "aarch64" AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    list(APPEND APP_ARCH_FLAGS -fno-stack-clash-protection)
endif()

# Debug builds, which are for the tests, link with mold where it is installed. On 2026-12-31 GNU ld took 66 s and 9.5 GB
# of memory for tests_app with the sanitizers, and mold 4 s. Release builds, the SP-16's among them, keep GNU ld.
set(APP_LINKS_WITH_MOLD OFF)
if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT CMAKE_CROSSCOMPILING AND NOT DEFINED CMAKE_LINKER_TYPE
   AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.29)
    find_program(APP_MOLD mold DOC "The linker of Debug builds")
    if(APP_MOLD)
        set(CMAKE_LINKER_TYPE MOLD)
        set(APP_LINKS_WITH_MOLD ON)
    endif()
endif()

function(app_target_defaults target)
    target_compile_options(${target} PRIVATE ${APP_WARNINGS} ${APP_FP_FLAGS} ${APP_ARCH_FLAGS}
                                             -ffunction-sections -fdata-sections)
    target_compile_definitions(${target} PRIVATE
        APP_PLATFORM_${APP_PLATFORM}=1
        APP_OS_${APP_OS}=1
        APP_RT_CHECKS=$<BOOL:${APP_RT_CHECKS}>)
    if(APP_SANITIZERS)
        # UBSan stops the program at its first report: otherwise it prints "runtime error" and the test still passes.
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined
                                                 -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        # Ubuntu's GCC turns the C library's own checks on when it optimizes. They stop a program without the address
        # checker's report.
        target_compile_options(${target} PRIVATE -U_FORTIFY_SOURCE)
        # A program at a fixed address needs no relocation when it starts. tests_app has 205 MB of data for the sanitizers,
        # and relocating it took half of the 0.45 s that each of its test cases, a process of its own, needed to start.
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "EXECUTABLE")
            target_link_options(${target} PRIVATE -no-pie)
        endif()
        # The sanitizers' code hides from GCC what range a number has, so that with optimization it warns of texts that
        # always fit. The Release builds have this warning.
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(${target} PRIVATE -Wno-format-truncation)
        endif()
        # A call on arm64 reaches 128 MB. GNU ld adds jumps for the farther ones, but its default groups of 127 MB leave
        # some out of reach when a program is about that size ("relocation truncated to fit"), as tests_app is.
        if(NOT APP_LINKS_WITH_MOLD AND APP_ARCH STREQUAL "aarch64" AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_link_options(${target} PRIVATE -Wl,--stub-group-size=67108864)
        endif()
    endif()
endfunction()

function(app_module name)
    cmake_parse_arguments(M "" "" "SOURCES;DEPS;LIBS" ${ARGN})
    add_library(app_${name} STATIC ${M_SOURCES})
    add_library(app::${name} ALIAS app_${name})
    target_include_directories(app_${name} PUBLIC ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(app_${name} PUBLIC ${M_DEPS} ${M_LIBS})
    app_target_defaults(app_${name})
endfunction()

if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_link_options(-Wl,--gc-sections)
endif()

# APP_LTO: link-time optimization of Release builds through CMake's own support (which also picks gcc-ar and
# gcc-ranlib). SP-16 Release builds enable it by default. The link repeats the floating-point and architecture
# flags so the link-time code generation follows the same rules.
if(APP_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT app_lto_supported OUTPUT app_lto_output LANGUAGES C CXX)
    if(NOT app_lto_supported)
        message(FATAL_ERROR "APP_LTO: the compiler cannot do link-time optimization: ${app_lto_output}")
    endif()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    add_link_options(${APP_FP_FLAGS} ${APP_ARCH_FLAGS})
endif()
