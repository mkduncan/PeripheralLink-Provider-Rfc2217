cmake_minimum_required(VERSION 3.24)
project(PeripheralLinkProviderRfc2217 VERSION 0.2.3 LANGUAGES C CXX)

option(PL_RFC2217_BUILD_TESTS "Build standalone RFC 2217 provider ABI & wire tests" ON)
option(PL_RFC2217_BUILD_FUZZ  "Build Clang libFuzzer wire/config/URI parser harness" OFF)
option(PL_RFC2217_ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(PL_RFC2217_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer (Clang/GCC)" OFF)
option(PL_STATIC_RUNTIME "Link static C/C++ runtime (/MT on MSVC, -static-libgcc/-static-libstdc++ on GCC)" OFF)
set(PL_LEGACY_TARGET "OFF" CACHE STRING "Legacy OS target: OFF, win7, winvista, winxp, linux-legacy, macos-legacy")
set_property(CACHE PL_LEGACY_TARGET PROPERTY STRINGS OFF win7 winvista winxp linux-legacy macos-legacy)

if(NOT PL_LEGACY_TARGET MATCHES "^(OFF|win7|winvista|winxp|linux-legacy|macos-legacy)$")
    message(FATAL_ERROR "Unsupported PL_LEGACY_TARGET='${PL_LEGACY_TARGET}'. Valid values: OFF, win7, winvista, winxp, linux-legacy, macos-legacy")
endif()

if(PL_STATIC_RUNTIME AND MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Out-of-tree public SDK include directory ONLY (strictly consumes pl/extension_abi.h)
set(PL_SDK_INCLUDE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../PeripheralLink/include"
    CACHE PATH "Path to PeripheralLink public include directory containing pl/extension_abi.h"
)

if(NOT EXISTS "${PL_SDK_INCLUDE_DIR}/pl/extension_abi.h")
    message(FATAL_ERROR
        "PeripheralLink public ABI header not found at '${PL_SDK_INCLUDE_DIR}/pl/extension_abi.h'. "
        "Set -DPL_SDK_INCLUDE_DIR=<path/to/PeripheralLink/include>."
    )
endif()

function(pl_rfc2217_apply_flags target_name)
    if(WIN32)
        if(PL_LEGACY_TARGET STREQUAL "win7")
            target_compile_definitions(${target_name} PRIVATE _WIN32_WINNT=0x0601 WINVER=0x0601 NTDDI_VERSION=0x06010000 PL_LEGACY_WIN7=1)
        elseif(PL_LEGACY_TARGET STREQUAL "winvista")
            target_compile_definitions(${target_name} PRIVATE _WIN32_WINNT=0x0600 WINVER=0x0600 NTDDI_VERSION=0x06000000 PL_LEGACY_WINVISTA=1)
        elseif(PL_LEGACY_TARGET STREQUAL "winxp")
            target_compile_definitions(${target_name} PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501 NTDDI_VERSION=0x05010300 PL_LEGACY_WINXP=1)
        endif()
    endif()
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive- /utf-8)
        if(PL_RFC2217_ENABLE_ASAN)
            target_compile_options(${target_name} PRIVATE /fsanitize=address)
        endif()
        if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND (PL_LEGACY_TARGET STREQUAL "win7" OR PL_LEGACY_TARGET STREQUAL "winvista" OR PL_LEGACY_TARGET STREQUAL "winxp"))
            target_compile_options(${target_name} PRIVATE /arch:SSE2)
        endif()
        get_target_property(_ttype ${target_name} TYPE)
        if(_ttype STREQUAL "EXECUTABLE")
            if(PL_LEGACY_TARGET STREQUAL "win7")
                target_link_options(${target_name} PRIVATE /SUBSYSTEM:CONSOLE,6.01)
            elseif(PL_LEGACY_TARGET STREQUAL "winvista")
                target_link_options(${target_name} PRIVATE /SUBSYSTEM:CONSOLE,6.00)
            elseif(PL_LEGACY_TARGET STREQUAL "winxp")
                target_link_options(${target_name} PRIVATE /SUBSYSTEM:CONSOLE,5.01)
            endif()
        elseif(_ttype STREQUAL "SHARED_LIBRARY")
            if(PL_LEGACY_TARGET STREQUAL "win7")
                target_link_options(${target_name} PRIVATE /SUBSYSTEM:WINDOWS,6.01)
            elseif(PL_LEGACY_TARGET STREQUAL "winvista")
                target_link_options(${target_name} PRIVATE /SUBSYSTEM:WINDOWS,6.00)
            elseif(PL_LEGACY_TARGET STREQUAL "winxp")
                target_link_options(${target_name} PRIVATE /SUBSYSTEM:WINDOWS,5.01)
            endif()
        endif()
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
        if((PL_STATIC_RUNTIME OR PL_LEGACY_TARGET STREQUAL "linux-legacy") AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # Keep shared libgcc_s.so.1 so C++ exception unwinding works across dlopen boundaries;
            # static libstdc++ removes libstdc++.so.6 / GLIBCXX version coupling.
            target_link_options(${target_name} PRIVATE -shared-libgcc -static-libstdc++)
        endif()
        if(APPLE AND PL_LEGACY_TARGET STREQUAL "macos-legacy")
            target_compile_definitions(${target_name} PRIVATE PL_LEGACY_MACOS=1)
            target_compile_options(${target_name} PRIVATE -mmacosx-version-min=11.0)
            target_link_options(${target_name} PRIVATE -mmacosx-version-min=11.0)
        endif()
        if(PL_RFC2217_ENABLE_ASAN)
            target_compile_options(${target_name} PRIVATE -fsanitize=address -fno-omit-frame-pointer)
            target_link_options(${target_name} PRIVATE -fsanitize=address)
        endif()
        if(PL_RFC2217_ENABLE_UBSAN)
            target_compile_options(${target_name} PRIVATE -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
            target_link_options(${target_name} PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
        endif()
    endif()
endfunction()

# Shared transport provider plugin library exporting pl_provider_v1_init
add_library(pl_provider_rfc2217 SHARED
    src/rfc2217_provider.cpp
)

set_target_properties(pl_provider_rfc2217 PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

target_include_directories(pl_provider_rfc2217 PRIVATE
    "${PL_SDK_INCLUDE_DIR}"
)

if(WIN32)
    target_link_libraries(pl_provider_rfc2217 PRIVATE ws2_32)
    target_compile_definitions(pl_provider_rfc2217 PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(pl_provider_rfc2217 PRIVATE Threads::Threads)
endif()

pl_rfc2217_apply_flags(pl_provider_rfc2217)

if(PL_RFC2217_BUILD_TESTS)
    enable_testing()
    add_executable(test_rfc2217_provider tests/test_rfc2217_provider.cpp)
    target_include_directories(test_rfc2217_provider PRIVATE "${PL_SDK_INCLUDE_DIR}")
    if(WIN32)
        target_link_libraries(test_rfc2217_provider PRIVATE ws2_32)
        target_compile_definitions(test_rfc2217_provider PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(test_rfc2217_provider PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    endif()
    add_dependencies(test_rfc2217_provider pl_provider_rfc2217)
    pl_rfc2217_apply_flags(test_rfc2217_provider)
    add_test(
        NAME rfc2217_out_of_tree_provider_tests
        COMMAND test_rfc2217_provider "$<TARGET_FILE:pl_provider_rfc2217>"
    )
endif()

if(PL_RFC2217_BUILD_FUZZ AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_executable(fuzz_rfc2217_wire
        src/rfc2217_provider.cpp
        tests/fuzz_rfc2217_wire.cpp
    )
    target_include_directories(fuzz_rfc2217_wire PRIVATE "${PL_SDK_INCLUDE_DIR}")
    target_compile_definitions(fuzz_rfc2217_wire PRIVATE PL_RFC2217_ENABLE_FUZZ_HOOK=1)
    if(WIN32)
        target_link_libraries(fuzz_rfc2217_wire PRIVATE ws2_32)
        target_compile_definitions(fuzz_rfc2217_wire PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(fuzz_rfc2217_wire PRIVATE Threads::Threads)
    endif()
    target_compile_options(fuzz_rfc2217_wire PRIVATE -Wall -Wextra -Wpedantic -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    target_link_options(fuzz_rfc2217_wire PRIVATE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
endif()

include(GNUInstallDirs)
install(TARGETS pl_provider_rfc2217
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
