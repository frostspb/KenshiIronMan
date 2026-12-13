# KenshiIronMan - Ironman mode plugin for Kenshi (RE_Kenshi loader + KenshiLib SDK).
#
# ABI CONTRACT
# The plugin MUST be built with the Visual C++ 2010 x64 compiler (Platform Toolset
# v100 or Windows7.1SDK). Kenshi and KenshiLib use the VS2010 STL layout (e.g.
# sizeof(std::string) == 0x28); a newer toolset silently shifts member offsets and
# corrupts game memory. The checks below turn such a misuse into a configure error.
#
# Preset: cmake --preset ninja-v100 (see CMakePresets.json). It must be configured from a
# Visual C++ 2010 x64 environment, i.e. after
#   "C:\Program Files\Microsoft SDKs\Windows\v7.1\Bin\SetEnv.cmd" /x64 /release
# The VS generators with -T v100 / Windows7.1SDK are not usable on this machine:
# VS2022 MSBuild has no redirect stubs for those legacy toolsets.
cmake_minimum_required(VERSION 3.24)

# Keep VERSION in sync with KENSHI_IRONMAN_VERSION_STRING in src/version.h
# (the string may carry a "-rcN" suffix).
project(KenshiIronMan VERSION 1.1.0 LANGUAGES CXX)

# ---------------------------------------------------------------- hard requirements
if(NOT MSVC)
    message(FATAL_ERROR "KenshiIronMan must be built with MSVC (Visual C++ 2010 x64).")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "KenshiIronMan is x64 only: configure with '-A x64' (VS generator).")
endif()
if(NOT MSVC_VERSION EQUAL 1600)
    message(FATAL_ERROR "Unsupported compiler: MSVC_VERSION=${MSVC_VERSION}. Kenshi's ABI requires the "
                        "Visual C++ 2010 x64 compiler (MSVC_VERSION 1600, toolset v100 / Windows7.1SDK).")
endif()

get_property(KENSHI_IRONMAN_IS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(KENSHI_IRONMAN_IS_MULTI_CONFIG)
    # KenshiLib README: "DEBUG is currently broken" -> Release only.
    set(CMAKE_CONFIGURATION_TYPES "Release" CACHE STRING "Supported configurations" FORCE)
elseif(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "Only CMAKE_BUILD_TYPE=Release is supported (KenshiLib DEBUG is broken).")
endif()

# VS2010 default (/MD). Must match the CRT used by the static stub objects inside KenshiLib.lib.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

# ---------------------------------------------------------------- dependencies
# The SDK (Include/ + Libraries/KenshiLib.lib) must come from exactly the same
# KenshiLib version as the KenshiLib.dll installed by RE_Kenshi: the stub part of
# the .lib indexes the DLL's function_pointers[] table by position.
set(KENSHILIB_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/refs/KenshiLib_Examples_deps/KenshiLib"
    CACHE PATH "KenshiLib SDK root: contains Include/ and Libraries/")
set(BOOST_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/boost_1_60_0"
    CACHE PATH "Boost 1.60 root: contains boost/ and stage/lib/ built for vc100")
set(KENSHI_DIR "" CACHE PATH "Kenshi install dir, used by the 'deploy' target")

foreach(KENSHI_IRONMAN_REQUIRED
        "${KENSHILIB_SDK_DIR}/Include/Debug.h"
        "${KENSHILIB_SDK_DIR}/Include/core/Functions.h"
        "${KENSHILIB_SDK_DIR}/Libraries/KenshiLib.lib"
        "${KENSHILIB_SDK_DIR}/Libraries/MyGUIEngine_x64.lib"
        "${KENSHILIB_SDK_DIR}/Libraries/OgreMain_x64.lib"
        "${BOOST_ROOT_DIR}/boost/version.hpp")
    if(NOT EXISTS "${KENSHI_IRONMAN_REQUIRED}")
        message(FATAL_ERROR "Missing dependency file: '${KENSHI_IRONMAN_REQUIRED}'. "
                            "Check KENSHILIB_SDK_DIR and BOOST_ROOT_DIR.")
    endif()
endforeach()

file(STRINGS "${BOOST_ROOT_DIR}/boost/version.hpp" KENSHI_IRONMAN_BOOST_VERSION_LINE
     REGEX "#define BOOST_LIB_VERSION")
if(NOT KENSHI_IRONMAN_BOOST_VERSION_LINE MATCHES "\"1_60\"")
    message(FATAL_ERROR "Boost 1.60 is required (found: ${KENSHI_IRONMAN_BOOST_VERSION_LINE}).")
endif()

# kenshilib.lib has a transitive dependency on the static Boost.Thread built for
# vc100 (default-lib directive -> LNK1104 "libboost_thread-vc100-mt-1_60.lib" when missing).
set(KENSHI_IRONMAN_BOOST_LIB_DIR "${BOOST_ROOT_DIR}/stage/lib")
set(KENSHI_IRONMAN_BOOST_THREAD_LIB "${KENSHI_IRONMAN_BOOST_LIB_DIR}/libboost_thread-vc100-mt-1_60.lib")
if(NOT EXISTS "${KENSHI_IRONMAN_BOOST_THREAD_LIB}")
    message(FATAL_ERROR "Missing '${KENSHI_IRONMAN_BOOST_THREAD_LIB}'. Build Boost.Thread for vc100 first.")
endif()

# ---------------------------------------------------------------- plugin
add_library(KenshiIronMan SHARED
    src/core/dllmain.cpp
    src/core/plugin.cpp
    src/core/klog.cpp
    src/core/tick.cpp
    src/core/hook_install.cpp
    src/ironman/death_sensor.cpp
    src/ironman/ironman_passport.cpp
    src/ironman/ironman_gate.cpp
    src/ironman/gate_quit.cpp
    src/ironman/gate_ui.cpp
    src/ironman/newgame_mode.cpp
    src/ironman/slot_name.cpp
    src/tracer/tracer_hooks.cpp
    src/tracer/tracer_state.cpp)

set_target_properties(KenshiIronMan PROPERTIES
    PREFIX ""          # -> KenshiIronMan.dll
    OUTPUT_NAME "KenshiIronMan")

# Step 8.2 restructure: flat src/ split into core/ (loader, logging, tick hub),
# ironman/ (gameplay logic) and tracer/ (Step 1 log-only hooks). Headers keep
# flat #include "name.h" style, so every module root is on the include path.
target_include_directories(KenshiIronMan PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ironman"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tracer"
    "${KENSHILIB_SDK_DIR}/Include"
    "${BOOST_ROOT_DIR}")

# PerfTimer.h and other SDK headers call the Wide Win32 APIs (CreateMutex(L"..."));
# without UNICODE the preprocessor resolves them to the ANSI CreateMutexA and fails.
target_compile_definitions(KenshiIronMan PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    WIN32
    _WINDOWS
    UNICODE
    _UNICODE)

# /GL + /LTCG == <WholeProgramOptimization>true</WholeProgramOptimization> in the official
# examples. Without it the compiler may synthesize local member-function thunks, and
# KenshiLib::GetRealAddress(&Class::method) receives the thunk instead of the KenshiLib stub.
target_compile_options(KenshiIronMan PRIVATE
    /W4
    /GL)
target_link_options(KenshiIronMan PRIVATE
    /LTCG)

option(KENSHI_IRONMAN_WARNINGS_AS_ERRORS "Treat compiler warnings as errors (/WX)" OFF)
if(KENSHI_IRONMAN_WARNINGS_AS_ERRORS)
    target_compile_options(KenshiIronMan PRIVATE /WX)
endif()

# Step 1 tracer (D11, amended 2026-12-10): log-only hooks for learning the
# real save/load/death call chains. ON during development (Steps 1-7); OFF
# only in release builds (Step 8) - the sources stay in the tree forever (D12)
# and the detours compile out via #if KENSHI_IRONMAN_TRACER.
option(KENSHI_IRONMAN_TRACER "Compile the Step 1 logging tracer into the plugin" ON)
if(KENSHI_IRONMAN_TRACER)
    target_compile_definitions(KenshiIronMan PRIVATE KENSHI_IRONMAN_TRACER=1)
endif()

# Boost.Thread depends on Boost.Chrono and Boost.System (static vc100 builds shipped in the deps zip).
set(KENSHI_IRONMAN_BOOST_CHRONO_LIB "${KENSHI_IRONMAN_BOOST_LIB_DIR}/libboost_chrono-vc100-mt-1_60.lib")
set(KENSHI_IRONMAN_BOOST_SYSTEM_LIB "${KENSHI_IRONMAN_BOOST_LIB_DIR}/libboost_system-vc100-mt-1_60.lib")
foreach(KENSHI_IRONMAN_BOOST_LIB "${KENSHI_IRONMAN_BOOST_CHRONO_LIB}" "${KENSHI_IRONMAN_BOOST_SYSTEM_LIB}")
    if(NOT EXISTS "${KENSHI_IRONMAN_BOOST_LIB}")
        message(FATAL_ERROR "Missing '${KENSHI_IRONMAN_BOOST_LIB}'.")
    endif()
endforeach()

target_link_directories(KenshiIronMan PRIVATE "${KENSHI_IRONMAN_BOOST_LIB_DIR}")
target_link_libraries(KenshiIronMan PRIVATE
    "${KENSHILIB_SDK_DIR}/Libraries/KenshiLib.lib"
    "${KENSHILIB_SDK_DIR}/Libraries/MyGUIEngine_x64.lib"
    "${KENSHILIB_SDK_DIR}/Libraries/OgreMain_x64.lib"
    "${KENSHI_IRONMAN_BOOST_THREAD_LIB}"
    "${KENSHI_IRONMAN_BOOST_CHRONO_LIB}"
    "${KENSHI_IRONMAN_BOOST_SYSTEM_LIB}"
    ole32) # ironman_passport: CoCreateGuid / StringFromGUIDW

# ---------------------------------------------------------------- mod packaging
# Layout required by RE_Kenshi: <Kenshi>/mods/KenshiIronMan/
#   KenshiIronMan.mod (Kenshi mod marker), RE_Kenshi.json (plugin list), KenshiIronMan.dll
set(KENSHI_IRONMAN_MOD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/mod")
set(KENSHI_IRONMAN_STAGE_DIR "${CMAKE_BINARY_DIR}/stage/KenshiIronMan")

add_custom_command(TARGET KenshiIronMan POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${KENSHI_IRONMAN_STAGE_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:KenshiIronMan>" "${KENSHI_IRONMAN_STAGE_DIR}/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${KENSHI_IRONMAN_MOD_DIR}/KenshiIronMan.mod" "${KENSHI_IRONMAN_STAGE_DIR}/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${KENSHI_IRONMAN_MOD_DIR}/RE_Kenshi.json" "${KENSHI_IRONMAN_STAGE_DIR}/"
    VERBATIM
    COMMENT "Staging the mod folder into ${KENSHI_IRONMAN_STAGE_DIR}")

install(TARGETS KenshiIronMan RUNTIME DESTINATION .)
install(FILES "${KENSHI_IRONMAN_MOD_DIR}/KenshiIronMan.mod"
              "${KENSHI_IRONMAN_MOD_DIR}/RE_Kenshi.json"
        DESTINATION .)

if(KENSHI_DIR)
    add_custom_target(deploy
        COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_BINARY_DIR}" --config Release
                --prefix "${KENSHI_DIR}/mods/KenshiIronMan"
        DEPENDS KenshiIronMan
        COMMENT "Installing the mod into ${KENSHI_DIR}/mods/KenshiIronMan (close the game first)"
        VERBATIM)
endif()

# ---------------------------------------------------------------- unit tests (Step 8.2)
# Pure-logic tests (no Kenshi SDK / no game): a hand-rolled CHECK harness
# (VC10 C++0x subset - gtest/catch would need a newer toolset) over the
# engine-free modules slot_name (transliteration) and ironman_passport
# (FNV-1a-64 checksums, registry line parsing, quarantine naming).
# The test executable links the SAME TUs as the plugin, so the tests pin
# down the shipped code, not a copy.
enable_testing()

add_executable(ironman_tests
    tests/test_main.cpp
    src/ironman/slot_name.cpp
    src/ironman/ironman_passport.cpp
    src/ironman/newgame_mode.cpp)

target_include_directories(ironman_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ironman")

target_compile_definitions(ironman_tests PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    WIN32
    _WINDOWS
    UNICODE
    _UNICODE)

target_compile_options(ironman_tests PRIVATE /W4)
target_link_libraries(ironman_tests PRIVATE ole32) # ironman_passport: CoCreateGuid

add_test(NAME ironman_tests COMMAND ironman_tests)
