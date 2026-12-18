# Compile-time architectural layer fences (mirrors cmake/sdl_fence.cmake).
#
# Each fence creates a small directory under CMAKE_BINARY_DIR containing
# `#error` stub headers that shadow forbidden headers when placed BEFORE
# ${bro_SOURCE_DIR}/src on a target's include path. Works identically across
# Ninja, Make, and Visual Studio with zero extra build tools.

function(_bro_write_fence_stub path text)
    if(EXISTS "${path}")
        file(READ "${path}" _old)
        if(_old STREQUAL "${text}")
            return()
        endif()
    endif()
    get_filename_component(_parent "${path}" DIRECTORY)
    file(MAKE_DIRECTORY "${_parent}")
    file(WRITE "${path}" "${text}")
endfunction()

# Fence every header under ${bro_SOURCE_DIR}/src/${subdir}/ with a compile error.
function(bro_layer_fence_dir fence_name subdir error_msg out_var)
    set(_fence "${CMAKE_BINARY_DIR}/bro_fence_${fence_name}")
    file(GLOB_RECURSE _headers RELATIVE "${bro_SOURCE_DIR}/src"
        CONFIGURE_DEPENDS
        "${bro_SOURCE_DIR}/src/${subdir}/*.h")
    set(_text "#error \"${error_msg}\"\n")
    foreach(_h IN LISTS _headers)
        _bro_write_fence_stub("${_fence}/${_h}" "${_text}")
    endforeach()
    set(${out_var} "${_fence}" PARENT_SCOPE)
endfunction()

# Fence a specific list of relative headers under src/ (e.g. "engine/engine_impl.h").
function(bro_file_fence_dir fence_name error_msg out_var)
    set(_fence "${CMAKE_BINARY_DIR}/bro_fence_${fence_name}")
    set(_text "#error \"${error_msg}\"\n")
    foreach(_h IN LISTS ARGN)
        _bro_write_fence_stub("${_fence}/${_h}" "${_text}")
    endforeach()
    set(${out_var} "${_fence}" PARENT_SCOPE)
endfunction()
