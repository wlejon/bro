cmake_minimum_required(VERSION 3.24)

# Visual Studio runs a target's custom commands at the same time (CMake 3.27):
# bro_bronze_host compiles more than a hundred scripts, each by one command.
if(POLICY CMP0147)
    cmake_policy(SET CMP0147 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0147 NEW)
endif()

# On Apple Silicon, derive triplet / target arch from the *hardware* rather
# than the process arch, so an Intel (Rosetta) cmake invocation doesn't
# silently pick x64-osx / x86_64 and fail to link against arm64 vcpkg
# artifacts. Runs before project() so CMAKE_OSX_ARCHITECTURES takes effect.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    execute_process(COMMAND sysctl -n hw.optional.arm64
        OUTPUT_VARIABLE _bro_host_is_arm64
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(_bro_host_is_arm64 STREQUAL "1")
        if(NOT DEFINED CMAKE_OSX_ARCHITECTURES OR CMAKE_OSX_ARCHITECTURES STREQUAL "")
            set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "")
        endif()
        if(NOT DEFINED VCPKG_TARGET_TRIPLET OR VCPKG_TARGET_TRIPLET STREQUAL "")
            set(VCPKG_TARGET_TRIPLET "arm64-osx" CACHE STRING "")
        endif()
    endif()
endif()

# vcpkg toolchain. Resolution order:
#   1. -DCMAKE_TOOLCHAIN_FILE=... on the command line (respected as-is)
#   2. $VCPKG_ROOT environment variable
#   3. Auto-detect at common install locations
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{VCPKG_ROOT})
        set(_bro_vcpkg_root "$ENV{VCPKG_ROOT}")
    else()
        foreach(_candidate
                "$ENV{HOME}/vcpkg"
                "$ENV{HOME}/src/vcpkg"
                "${CMAKE_CURRENT_SOURCE_DIR}/../vcpkg"
                "/opt/vcpkg"
                "/usr/local/vcpkg")
            if(EXISTS "${_candidate}/scripts/buildsystems/vcpkg.cmake")
                set(_bro_vcpkg_root "${_candidate}")
                message(STATUS "vcpkg: auto-detected at ${_bro_vcpkg_root}")
                break()
            endif()
        endforeach()
    endif()
    if(DEFINED _bro_vcpkg_root)
        set(CMAKE_TOOLCHAIN_FILE "${_bro_vcpkg_root}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "")
    endif()
endif()

project(bro VERSION 0.1.0 LANGUAGES C CXX)
enable_testing()

# BRO_COMPILER_CACHE (default ON): compile through ccache, else sccache, when
# one is on the PATH, every target in the tree included (the siblings are
# added below, after the launcher is set). Ninja and Makefiles only; the
# Visual Studio generator ignores a launcher. It saves the recompile of
# sources that did not change: a fresh build dir, a branch switched and back,
# a header touched and put back, a deps log lost to a killed build. A real
# edit costs the same. ccache's base_dir is the projects root, so build dirs
# and checkouts beside each other share their hits. A launcher already set
# (-DCMAKE_CXX_COMPILER_LAUNCHER=...) is left alone.
option(BRO_COMPILER_CACHE "Compile through ccache or sccache when one is found" ON)
if(BRO_COMPILER_CACHE AND NOT CMAKE_GENERATOR MATCHES "^Visual Studio" AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(BRO_COMPILER_CACHE_PROGRAM NAMES ccache sccache)
    if(BRO_COMPILER_CACHE_PROGRAM)
        set(_bro_launcher "${BRO_COMPILER_CACHE_PROGRAM}")
        get_filename_component(_bro_launcher_name "${BRO_COMPILER_CACHE_PROGRAM}" NAME_WE)
        if(_bro_launcher_name STREQUAL "ccache")
            get_filename_component(_bro_projects_root "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
            list(APPEND _bro_launcher "base_dir=${_bro_projects_root}")
            # A source compiled with a precompiled header (cmake/bro_pch.cmake)
            # is cached only with these.
            list(APPEND _bro_launcher "sloppiness=pch_defines,time_macros,include_file_mtime,include_file_ctime")
        endif()
        foreach(_lang C CXX OBJC OBJCXX)
            set(CMAKE_${_lang}_COMPILER_LAUNCHER "${_bro_launcher}")
        endforeach()
        message(STATUS "bro: compiling through ${_bro_launcher}")
    endif()
endif()

# Dependencies: every library bro builds is declared here, before anything is
# added, so these declarations win across the whole graph. A working tree at
# ../<name> builds as it is; otherwise the sibling's main (third-party code: its
# pinned commit; a release tag: cmake/bro_lock.cmake) is fetched at configure. See
# cmake/bro_deps.cmake and docs/multi-repo-workflow.md.
include(cmake/bro_deps.cmake)
include(cmake/bro_pins.cmake)

# Enable Objective-C++ at top level on Apple, since enable_language() inside
# a nested add_subdirectory (Metal backends, broaudio's CoreAudio loopback,
# libremidi's CoreMIDI backend, ...) doesn't reliably populate the
# CMAKE_OBJCXX_* variables for other targets in the same configure.
if(APPLE)
    enable_language(OBJCXX)
endif()

# Unify executable output. Multi-config (Visual Studio) auto-appends the
# config subdir → build/Debug/, build/Release/. Single-config (Ninja) drops
# binaries directly in build/. All targets (bro, bro-headless, bro-server)
# land together so DLLs only need to be staged once.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Bound compilation and link concurrency for Ninja to prevent OOM on memory-constrained systems (e.g. 16GB RAM with 32 hardware threads).
if(CMAKE_GENERATOR MATCHES "^Ninja")
    if(NOT DEFINED BRO_COMPILE_JOBS)
        set(BRO_COMPILE_JOBS 4 CACHE STRING "Maximum parallel compile jobs for Ninja (prevents OOM)")
    endif()
    if(NOT DEFINED BRO_LINK_JOBS)
        set(BRO_LINK_JOBS 2 CACHE STRING "Maximum parallel link jobs for Ninja (prevents OOM)")
    endif()
    set_property(GLOBAL PROPERTY JOB_POOLS compile_job_pool=${BRO_COMPILE_JOBS} link_job_pool=${BRO_LINK_JOBS})
    set(CMAKE_JOB_POOL_COMPILE compile_job_pool)
    set(CMAKE_JOB_POOL_LINK link_job_pool)
endif()

# Visual Studio: MSBuild builds one project at a time unless it is given -m,
# which `cmake --build` passes only with --parallel; the ~210 projects' up-to-
# date checks alone then take ~27 s, and independent links queue behind each
# other. MSBuild reads a Directory.Build.rsp beside the project it builds, so
# every build in this tree is parallel (a no-op build 27 s to 8 s, a one-shader
# touch 64 s to 36 s).
if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/Directory.Build.rsp" CONTENT "-m\n")
endif()

if(EXISTS "${CMAKE_BINARY_DIR}/compile_commands.json")
    file(COPY "${CMAKE_BINARY_DIR}/compile_commands.json" DESTINATION "${CMAKE_SOURCE_DIR}")
endif()

if(MSVC)
    # Scope MSVC-only flags to CXX so mixed-language or external targets
    # do not inherit host-only flags accidentally.
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:/MP>
        $<$<COMPILE_LANGUAGE:CXX>:/permissive->
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
        # Symbols in the OPTIMISED configurations too. RelWithDebInfo carries
        # them by default and Release did not, which meant the one build that
        # long headless runs actually use produced crash traces of module +
        # rva and nothing else. /Z7 embeds debug info in .obj (sccache-friendly)
        # and /DEBUG below keeps the linker writing a PDB while /OPT:REF
        # preserves release link behaviour, which /DEBUG otherwise turns off.
        $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/Z7>
    )
    # BRO_FAST_LINK (default ON outside CI): a Release link writes a
    # /DEBUG:FASTLINK PDB that points into the objects, with no reference or
    # COMDAT pruning, so a one-.cpp edit relinks libbro and the tools in a few
    # seconds. Not /INCREMENTAL: an incremental link routes functions through
    # jump thunks and pads them, and the stack maps bronze's compiled modules
    # register by code address then overlap ("stack maps registered for ...
    # overlap the registered code of ..."). Release artifacts (CI, nightly,
    # packaging) are built with it OFF: pruned, with a full PDB. Neither
    # folds identical code (/OPT:NOICF): bronze interns natives by code
    # pointer, so a fold makes two builtins one function object, and the
    # local build and the shipped one must agree on that.
    if(DEFINED ENV{CI})
        set(_bro_fast_link_default OFF)
    else()
        set(_bro_fast_link_default ON)
    endif()
    option(BRO_FAST_LINK "Release links with a FASTLINK PDB and no pruning (local iteration)" ${_bro_fast_link_default})
    if(BRO_FAST_LINK)
        add_link_options($<$<CONFIG:Release>:/DEBUG:FASTLINK> $<$<CONFIG:Release>:/OPT:NOREF> $<$<CONFIG:Release>:/OPT:NOICF>)
    else()
        add_link_options(
            $<$<CONFIG:Release>:/DEBUG>
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:NOICF>
        )
    endif()
else()
    # String literals with UTF-8 bytes > 127 require unsigned char so they
    # don't trip narrowing-conversion errors on platforms where `char` is
    # signed (Apple clang).
    add_compile_options(-funsigned-char)

    # Optional sanitizer mode (GCC/Clang). Applied before third_party/ so
    # sibling libraries share the exact same instrumentation. UBSan goes
    # without -fsanitize=vptr.
    set(BRO_SANITIZE "OFF" CACHE STRING "Sanitizer mode on GCC/Clang: OFF, ASAN, UBSAN, ASAN_UBSAN, TSAN")
    string(TOUPPER "${BRO_SANITIZE}" _bro_san)
    # clang's check of a called function's type reads the words before its
    # entry, which compiled JavaScript does not have.
    set(_bro_no_fn "")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(_bro_no_fn -fno-sanitize=function)
    endif()
    if(_bro_san STREQUAL "ASAN")
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
        message(STATUS "bro: sanitizer enabled: ASAN")
    elseif(_bro_san STREQUAL "UBSAN")
        add_compile_options(-fsanitize=undefined -fno-sanitize=vptr ${_bro_no_fn} -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=undefined -fno-sanitize=vptr)
        message(STATUS "bro: sanitizer enabled: UBSAN")
    elseif(_bro_san STREQUAL "ASAN_UBSAN")
        add_compile_options(-fsanitize=address,undefined -fno-sanitize=vptr ${_bro_no_fn} -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined -fno-sanitize=vptr)
        message(STATUS "bro: sanitizer enabled: ASAN+UBSAN")
    elseif(_bro_san STREQUAL "TSAN")
        add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
        add_link_options(-fsanitize=thread)
        message(STATUS "bro: sanitizer enabled: TSAN")
    elseif(NOT _bro_san STREQUAL "OFF" AND NOT _bro_san STREQUAL "")
        message(FATAL_ERROR "bro: unknown BRO_SANITIZE='${BRO_SANITIZE}' (expected OFF, ASAN, UBSAN, ASAN_UBSAN, TSAN)")
    endif()
endif()

# ─── Build targets & sibling configuration ──────────────────────────────────
# Build the stock bro/bro-headless/bro-server executables. A host application
# that embeds the engine (add_subdirectory(bro), link bro_engine, supply its
# own main) turns this OFF: it wants the libraries, not a second bro.exe in
# its build tree. Defaults to ON, and to OFF when bro is not the top-level
# project — an embedder gets the sensible thing without asking for it.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_d_exes ON)
else()
    set(_d_exes OFF)
endif()
option(BRO_BUILD_EXECUTABLES "Build the bro/bro-headless/bro-server binaries" ${_d_exes})
# bro's own C++ unit tests and smoke tools (bro_tile_test, bro_videoinspect,
# bro_videoencodetest, bro_mediabackendtest, bro_mediaclocktest). They test
# bro, not the application embedding it, so they follow the same rule as the
# executables: ON for a plain bro build, OFF under add_subdirectory. The JS
# suite in tests/ is unaffected — it runs on bro-headless.
option(BRO_BUILD_TESTS "Build bro's C++ unit tests and smoke tools" ${_d_exes})
option(BRO_BUILD_FUZZERS "Build bro's parser/protocol fuzz harnesses (src/fuzz)" OFF)

# ─── Modular runtime capability packs ───────────────────────────────────────
# BRO_PACKS selects which optional capability packs are configured and built:
#   ALL   - all platform-supported packs (default)
#   NONE  - lean core engine only (DOM, CSS/layout, Canvas/WebGL, 3D scene, audio, terminal, desktop substrate, tensor/kernel/table/image)
#   or a semicolon-separated subset of: flora;lm;soundml;vision;diffusion;net;remote;wl
# Prerequisites expand automatically (`soundml` -> `lm`, `diffusion` -> `lm;vision`).
set(BRO_PACKS "ALL" CACHE STRING "Optional runtime capability packs to build (ALL, NONE, or semicolon-separated subset of: flora;lm;soundml;vision;diffusion;net;remote;wl)")
if(WIN32 OR HELM_STATIC_ENGINE)
    set(_bro_default_shared_packs OFF)
else()
    set(_bro_default_shared_packs ON)
endif()
option(BRO_SHARED_PACKS "Build optional capability packs as lazy-loaded sidecar shared libraries beside libbro" ${_bro_default_shared_packs})
if(WIN32 AND BRO_SHARED_PACKS)
    message(STATUS "bro: forcing BRO_SHARED_PACKS=OFF on Windows (libbro.dll exports only C entry points)")
    set(BRO_SHARED_PACKS OFF CACHE BOOL "" FORCE)
endif()

set(_bro_all_packs flora lm soundml vision diffusion net remote wl)
set(_bro_resolved_packs "")
string(TOUPPER "${BRO_PACKS}" _bro_packs_upper)
if(_bro_packs_upper STREQUAL "ALL")
    set(_bro_resolved_packs ${_bro_all_packs})
elseif(NOT _bro_packs_upper STREQUAL "NONE" AND NOT _bro_packs_upper STREQUAL "")
    foreach(_p IN LISTS BRO_PACKS)
        string(STRIP "${_p}" _p)
        string(TOLOWER "${_p}" _p)
        if(_p STREQUAL "")
            continue()
        elseif(_p STREQUAL "all")
            list(APPEND _bro_resolved_packs ${_bro_all_packs})
        elseif(_p STREQUAL "none")
            continue()
        elseif("${_p}" IN_LIST _bro_all_packs)
            list(APPEND _bro_resolved_packs "${_p}")
        else()
            message(FATAL_ERROR "bro: unknown pack '${_p}' in BRO_PACKS (known: ${_bro_all_packs})")
        endif()
    endforeach()
endif()
if("diffusion" IN_LIST _bro_resolved_packs)
    list(APPEND _bro_resolved_packs lm vision)
endif()
if("soundml" IN_LIST _bro_resolved_packs)
    list(APPEND _bro_resolved_packs lm)
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(REMOVE_ITEM _bro_resolved_packs wl)
endif()
if(APPLE)
    list(REMOVE_ITEM _bro_resolved_packs remote)
endif()
list(REMOVE_DUPLICATES _bro_resolved_packs)
set(BRO_ENABLED_PACKS "${_bro_resolved_packs}" CACHE INTERNAL "Resolved list of enabled bro capability packs")
message(STATUS "bro: capability packs: [${BRO_ENABLED_PACKS}] (shared=${BRO_SHARED_PACKS})")

# Forward feature defaults into the sibling repos (must happen before
# third_party/ is added — brotensor's backend is fixed at first add_subdirectory,
# and broimage/brogameagent decide their brotensor dependency from these).
# Non-forced cache defaults allow users and embedders to override via -D...=OFF.
macro(_bro_default_bool _var _val)
    if(NOT DEFINED ${_var})
        set(${_var} ${_val} CACHE BOOL "" FORCE)
    endif()
endmacro()
_bro_default_bool(BROIMAGE_WITH_TENSOR      ON)
_bro_default_bool(BROGAMEAGENT_WITH_NN      ON)
_bro_default_bool(BROGAMEAGENT_WITH_NAVMESH ON)
if(APPLE)
    _bro_default_bool(BROTENSOR_WITH_CUDA      OFF)
    _bro_default_bool(BROTENSOR_WITH_METAL     ON)
    _bro_default_bool(BROTENSOR_WITH_VULKAN    OFF)
    _bro_default_bool(BROGAMEAGENT_WITH_CUDA   OFF)
    _bro_default_bool(BROGAMEAGENT_WITH_METAL  ON)
    _bro_default_bool(BROGAMEAGENT_WITH_VULKAN OFF)
else()
    _bro_default_bool(BROTENSOR_WITH_CUDA      ON)
    _bro_default_bool(BROTENSOR_WITH_METAL     OFF)
    _bro_default_bool(BROTENSOR_WITH_VULKAN    ON)
    _bro_default_bool(BROGAMEAGENT_WITH_CUDA   ON)
    _bro_default_bool(BROGAMEAGENT_WITH_METAL  OFF)
    _bro_default_bool(BROGAMEAGENT_WITH_VULKAN ON)
endif()

# Forward Bronze API library enable flags to sibling libraries
set(BROAUDIO_ENABLE_API      ON CACHE BOOL "Build Bronze JavaScript API for broaudio" FORCE)
set(BROGAMEAGENT_ENABLE_API  ON CACHE BOOL "Build Bronze JavaScript API for brogameagent" FORCE)
set(BROTENSOR_ENABLE_API     ON CACHE BOOL "Build Bronze JavaScript API for brotensor" FORCE)
set(BROMESH_ENABLE_API       ON CACHE BOOL "Build Bronze JavaScript API for bromesh" FORCE)
set(BROTHEMES_ENABLE_API     ON CACHE BOOL "Build Bronze JavaScript API for brothemes" FORCE)
set(BROSEARCH_ENABLE_API     ON CACHE BOOL "Build Bronze JavaScript API for brosearch" FORCE)
set(BROSEAT_ENABLE_API       ON CACHE BOOL "Build Bronze JavaScript API for broseat" FORCE)
set(BROIMAGE_ENABLE_API      ON CACHE BOOL "Build Bronze JavaScript API for broimage" FORCE)
set(BRODISPLAYS_ENABLE_API   ON CACHE BOOL "Build Bronze JavaScript API for brodisplays" FORCE)
set(BROCOMPOSITOR_ENABLE_API ON CACHE BOOL "Build Bronze JavaScript API for brocompositor" FORCE)
set(BROA11Y_ENABLE_API       ON CACHE BOOL "Build Bronze JavaScript API for broa11y" FORCE)
set(BROKERNEL_ENABLE_API     ON CACHE BOOL "Build Bronze JavaScript API for brokernel" FORCE)
set(BROTABLE_ENABLE_API      ON CACHE BOOL "Build Bronze JavaScript API for brotable" FORCE)
if("flora" IN_LIST BRO_ENABLED_PACKS)
    set(BROFLORA_ENABLE_API      ON CACHE BOOL "Build Bronze JavaScript API for broflora" FORCE)
endif()
if("lm" IN_LIST BRO_ENABLED_PACKS)
    set(BROLM_ENABLE_API         ON CACHE BOOL "Build Bronze JavaScript API for brolm" FORCE)
endif()
if("diffusion" IN_LIST BRO_ENABLED_PACKS)
    set(BRODIFFUSION_ENABLE_API  ON CACHE BOOL "Build Bronze JavaScript API for brodiffusion" FORCE)
endif()
if("soundml" IN_LIST BRO_ENABLED_PACKS)
    set(BROSOUNDML_ENABLE_API    ON CACHE BOOL "Build Bronze JavaScript API for brosoundml" FORCE)
endif()
if("vision" IN_LIST BRO_ENABLED_PACKS)
    set(BROVISIONML_ENABLE_API   ON CACHE BOOL "Build Bronze JavaScript API for brovisionml" FORCE)
endif()
if("wl" IN_LIST BRO_ENABLED_PACKS)
    set(BROWL_ENABLE_API         ON CACHE BOOL "Build Bronze JavaScript API for browl" FORCE)
endif()
if("remote" IN_LIST BRO_ENABLED_PACKS)
    set(BROREMOTE_ENABLE_API     ON CACHE BOOL "Build Bronze JavaScript API for broremote" FORCE)
endif()
set(BROAUDIO_WITH_BROKERNEL  ON CACHE BOOL "Enable brokernel DSP support in broaudio" FORCE)
set(BROIMAGE_WITH_BROKERNEL  ON CACHE BOOL "Enable brokernel filter support in broimage" FORCE)
set(BOX3D_DOUBLE_PRECISION   ON CACHE BOOL "Enable double precision for large worlds in Box3D" FORCE)

add_subdirectory(third_party)

include(cmake/bro_pch.cmake)

add_subdirectory(src)
