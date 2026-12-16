# Precompiled headers for the targets whose sources spend most of their
# compile time parsing headers (bro_pch(<target> [extra headers...])).
#
# Only headers that change rarely go in: the C++ standard library, Skia,
# Vulkan and htmlayout's cascade, plus a target's extras. An edit to any of
# them rebuilds the header and then every source of the target, so a header
# bro edits often stays out.
#
# BRO_PCH (default ON) turns them off. They are off under sccache, which
# compiles a source that uses a precompiled header without caching it. Under
# ccache the launcher carries the sloppiness ccache needs to cache such a
# source (CMakeLists.txt); clang leaves the header's timestamp out of it, and
# GCC names it in its preprocessed output, which is what ccache hashes.

option(BRO_PCH "Precompile the standard library, Skia and Vulkan headers for the larger targets" ON)

set(_bro_pch_on ${BRO_PCH})
if(_bro_pch_on AND CMAKE_CXX_COMPILER_LAUNCHER)
    list(GET CMAKE_CXX_COMPILER_LAUNCHER 0 _bro_pch_launcher)
    get_filename_component(_bro_pch_launcher "${_bro_pch_launcher}" NAME_WE)
    if(_bro_pch_launcher STREQUAL "sccache")
        set(_bro_pch_on OFF)
        message(STATUS "bro: precompiled headers off (sccache does not cache sources that use them)")
    endif()
endif()

set(BRO_PCH_STABLE_HEADERS
    <algorithm> <array> <atomic> <chrono> <cmath> <cstdint> <cstring> <deque>
    <functional> <future> <map> <memory> <mutex> <optional> <set> <span>
    <string> <string_view> <thread> <unordered_map> <unordered_set> <utility>
    <variant> <vector>
    <include/core/SkCanvas.h> <include/core/SkSurface.h>
    <vulkan/vulkan.h>
    <css/cascade.h>)

function(bro_pch target)
    if(NOT _bro_pch_on)
        return()
    endif()
    target_precompile_headers(${target} PRIVATE ${BRO_PCH_STABLE_HEADERS} ${ARGN})
    # MSVC's <cmath> defines M_PI only under _USE_MATH_DEFINES. The header
    # includes <cmath> before any source does, so a source defining it
    # first would come too late: define it for the whole target.
    if(MSVC)
        target_compile_definitions(${target} PRIVATE _USE_MATH_DEFINES)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-Xclang -fno-pch-timestamp>")
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-fpch-preprocess>")
    endif()
endfunction()
