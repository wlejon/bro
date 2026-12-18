# SDL is private to src/platform: every target below gets the fence first on
# its include path (src/platform removes it for itself).
include(${bro_SOURCE_DIR}/cmake/sdl_fence.cmake)
bro_sdl_fence_dir(BRO_SDL_FENCE_DIR)
include_directories(BEFORE "${BRO_SDL_FENCE_DIR}")

option(BRO_WARNINGS "Enable compiler warnings on bro's own src/ targets" ON)
if(BRO_WARNINGS)
    if(MSVC)
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/W3>)
    else()
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-Wall>)
    endif()
endif()

add_subdirectory(util)
add_subdirectory(tile)
add_subdirectory(tilecache)
add_subdirectory(audio_inference)
add_subdirectory(platform)
add_subdirectory(render)
add_subdirectory(dom)
add_subdirectory(terminal)
add_subdirectory(a11y)
add_subdirectory(compositor)
add_subdirectory(layout)
add_subdirectory(canvas)
add_subdirectory(webgl)
add_subdirectory(dynamics)
add_subdirectory(scene)
if("net" IN_LIST BRO_ENABLED_PACKS)
    add_subdirectory(net)
    add_subdirectory(steam)
endif()
add_subdirectory(video)
add_subdirectory(engine)
add_subdirectory(eye)

# bronze JavaScript runtime host layer.
add_subdirectory(bronze_host)
add_subdirectory(ctl)

# libbro (the engine as one shared library) and the executables that call
# into it: bro, bro-headless, bro-server and bro-app-stub. A host application
# that embeds bro (links the engine and supplies its own main) turns the
# executables off with -DBRO_BUILD_EXECUTABLES=OFF: it wants the libraries,
# not a second bro.exe in its build tree. The libraries are always built;
# bro's own C++ tests and smoke tools (tile/, video/) sit behind
# BRO_BUILD_TESTS by the same rule.
add_subdirectory(runtime)

if(BRO_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()
