# EnfusionExt for Windows x64 (MSVC) and x86-64 Linux (GCC or Clang). See CMakePresets.json:
#
#   cmake --preset windows-release && cmake --build --preset windows-release
#   cmake --preset linux-release   && cmake --build --preset linux-release
#
# Windows outputs Bin/dbgcore.dll and Bin/plugins/{ScriptLoader,RpcLogger,ScriptLoaderExample}.dll,
# Linux outputs Bin/EnfusionExt.so and Bin/plugins/{ScriptLoader,RpcLogger,ScriptLoaderExample}.so.
# Dependencies come from vcpkg.json; on Windows use the x64-windows-static triplet.

cmake_minimum_required(VERSION 3.25)
project(EnfusionExt LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    message(FATAL_ERROR "EnfusionExt only supports x86-64.")
endif()
if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "On Windows EnfusionExt builds with MSVC.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(WIN32)
    # Same as the Visual Studio projects
    set(CMAKE_CXX_STANDARD 20)
    # Static CRT, like the x64-windows-static vcpkg libraries
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    # safetyhook's headers use std::expected
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    # Only PLUGIN_EXPORT symbols leave a module. This also keeps inline variables such as GDllInterface
    # from being merged across plugins (GCC would otherwise make them STB_GNU_UNIQUE).
    set(CMAKE_CXX_VISIBILITY_PRESET hidden)
    set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
    option(ENFUSIONEXT_STATIC_RUNTIME "Link libstdc++ and libgcc statically, so the modules don't depend on the host's C++ runtime" ON)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(BIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Bin")
set(SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SharedDependencies")

find_package(Microsoft.GSL CONFIG REQUIRED)
find_package(simdjson CONFIG REQUIRED)
if(WIN32)
    find_package(wil CONFIG REQUIRED)
    # vcpkg's detours port has no CMake config. Look up the release and debug libraries separately, a plain
    # find_library can return the debug one, which needs the debug CRT.
    find_path(DETOURS_INCLUDE_DIR detours/detours.h REQUIRED)
    set(VCPKG_TRIPLET_DIR "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    find_library(DETOURS_LIBRARY_RELEASE detours PATHS "${VCPKG_TRIPLET_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
    find_library(DETOURS_LIBRARY_DEBUG detours PATHS "${VCPKG_TRIPLET_DIR}/debug/lib" NO_DEFAULT_PATH)
    if(DETOURS_LIBRARY_DEBUG)
        set(DETOURS_LIBRARY "$<IF:$<CONFIG:Debug>,${DETOURS_LIBRARY_DEBUG},${DETOURS_LIBRARY_RELEASE}>")
    else()
        set(DETOURS_LIBRARY "${DETOURS_LIBRARY_RELEASE}")
    endif()
else()
    find_package(Threads REQUIRED)
    find_package(safetyhook CONFIG REQUIRED)
endif()

# Settings every module shares. output_dir gets the .dll or .so; Windows import libraries stay in the build tree.
function(enfusionext_module target output_dir)
    target_include_directories(${target} PRIVATE "${SHARED_DIR}")
    target_link_libraries(${target} PRIVATE Microsoft.GSL::GSL)
    foreach(kind RUNTIME LIBRARY)
        set_target_properties(${target} PROPERTIES ${kind}_OUTPUT_DIRECTORY "${output_dir}")
        foreach(config Debug Release RelWithDebInfo MinSizeRel)
            string(TOUPPER ${config} upper)
            set_target_properties(${target} PROPERTIES ${kind}_OUTPUT_DIRECTORY_${upper} "${output_dir}")
        endforeach()
    endforeach()

    if(WIN32)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE _WINDOWS _CRT_SECURE_NO_WARNINGS $<$<CONFIG:Release>:NDEBUG>)
        # As in the Visual Studio projects: warning level 3, SDL checks, conformance off, no RTTI,
        # function level linking and intrinsics, no whole program optimization
        target_compile_options(${target} PRIVATE /W3 /sdl /permissive /GR- /MP /Gy /Oi)
        target_link_options(${target} PRIVATE /MANIFEST:NO $<$<CONFIG:Release>:/OPT:REF /OPT:ICF>)
        target_link_libraries(${target} PRIVATE WIL::WIL)
    else()
        target_link_libraries(${target} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
        target_compile_options(${target} PRIVATE -Wall -Wno-unused-function -Wno-unknown-pragmas)
        # Fail at link time, not at dlopen, on unresolved symbols. Symbols of static libraries stay internal.
        target_link_options(${target} PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL)
        if(ENFUSIONEXT_STATIC_RUNTIME)
            target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc)
        endif()
    endif()
endfunction()

# Plugins are found by extension and take no lib prefix: plugins/ScriptLoader.dll, plugins/ScriptLoader.so
function(enfusionext_plugin target)
    enfusionext_module(${target} "${BIN_DIR}/plugins")
    set_target_properties(${target} PROPERTIES PREFIX "")
endfunction()

# The projects with a pch.h include it first in every source file; MSVC precompiles it
function(enfusionext_pch target header)
    if(MSVC)
        target_precompile_headers(${target} PRIVATE "${header}")
    endif()
endfunction()

# The InterceptAR-derived plugins ship with its license and notice in plugins/licenses/<plugin>
function(enfusionext_copy_notices target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${BIN_DIR}/plugins/licenses/${target}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${SHARED_DIR}/intercept/LICENSE.md" "${SHARED_DIR}/intercept/NOTICE.md"
            "${BIN_DIR}/plugins/licenses/${target}/"
        VERBATIM)
endfunction()

# Loader: dbgcore.dll next to the host executable on Windows, EnfusionExt.so started with LD_PRELOAD on Linux
add_library(EnfusionExt SHARED EnfusionExt/dllmain.cpp)
enfusionext_module(EnfusionExt "${BIN_DIR}")
enfusionext_pch(EnfusionExt EnfusionExt/pch.h)
if(WIN32)
    set_target_properties(EnfusionExt PROPERTIES OUTPUT_NAME dbgcore)
    target_link_libraries(EnfusionExt PRIVATE ntdll)
else()
    set_target_properties(EnfusionExt PROPERTIES PREFIX "")
endif()

add_library(ScriptLoader MODULE plugins/ScriptLoader/dllmain.cpp)
enfusionext_plugin(ScriptLoader)
enfusionext_pch(ScriptLoader plugins/ScriptLoader/pch.h)
enfusionext_copy_notices(ScriptLoader)
if(WIN32)
    target_link_libraries(ScriptLoader PRIVATE "${DETOURS_LIBRARY}" ntdll)
    target_include_directories(ScriptLoader PRIVATE "${DETOURS_INCLUDE_DIR}")
endif()

add_library(RpcLogger MODULE plugins/RpcLogger/dllmain.cpp)
enfusionext_plugin(RpcLogger)
enfusionext_pch(RpcLogger plugins/RpcLogger/pch.h)
target_link_libraries(RpcLogger PRIVATE simdjson::simdjson)
if(WIN32)
    target_link_libraries(RpcLogger PRIVATE "${DETOURS_LIBRARY}" ntdll)
    target_include_directories(RpcLogger PRIVATE "${DETOURS_INCLUDE_DIR}")
else()
    target_link_libraries(RpcLogger PRIVATE safetyhook::safetyhook)
endif()

add_library(ScriptLoaderExample MODULE examples/ScriptLoaderExample/ScriptLoaderExample.cpp)
enfusionext_plugin(ScriptLoaderExample)
enfusionext_copy_notices(ScriptLoaderExample)
if(WIN32)
    target_compile_definitions(ScriptLoaderExample PRIVATE NOMINMAX)
endif()
