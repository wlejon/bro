# Architectural layer fences enforcing the acyclic module DAG:
#   - bro_dom must not include bro::layout headers (htmlayout's layout/box.h
#     and layout/formatting_context.h live in htmlayout, not src/layout/).
#   - bro_engine must not include bronze_host headers (use host_runtime_bridge.h).
#   - engine_impl.h / engine_state.h are private to src/engine/.
include(${bro_SOURCE_DIR}/cmake/layer_fence.cmake)
bro_layer_fence_dir(dom_no_layout layout
    "src/dom must not include bro::layout headers: use dom::ReplacedControl or dom adapters"
    BRO_FENCE_DOM_NO_LAYOUT)
bro_layer_fence_dir(engine_no_bronze_host bronze_host
    "src/engine must not include bronze_host headers: use engine/host_runtime_bridge.h"
    BRO_FENCE_ENGINE_NO_BRONZE_HOST)
bro_file_fence_dir(no_engine_impl
    "engine_impl.h and engine_state.h are private to src/engine: use engine/engine.h"
    BRO_FENCE_NO_ENGINE_IMPL
    engine/engine_impl.h
    engine/engine_state.h)

option(BRO_WARNINGS "Enable compiler warnings on bro's own src/ targets" ON)
if(BRO_WARNINGS)
    if(MSVC)
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/W3>)
    else()
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-Wall>)
    endif()
endif()

# Homebrew keeps every package's headers in the one directory Vulkan's are found
# in, so vcpkg's go first: a header and its library then come from the same place.
if(APPLE AND VCPKG_INSTALLED_DIR AND VCPKG_TARGET_TRIPLET)
    include_directories(BEFORE SYSTEM "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include")
endif()

add_subdirectory(util)
add_subdirectory(tile)
add_subdirectory(tilecache)
add_subdirectory(audio_inference)
add_subdirectory(platform)
add_subdirectory(gfx)
add_subdirectory(render)
add_subdirectory(dom)
add_subdirectory(terminal)
add_subdirectory(a11y)
add_subdirectory(compositor)
add_subdirectory(layout)
add_subdirectory(canvas)
add_subdirectory(webgl)
add_subdirectory(webgpu/wgsl)
add_subdirectory(webgpu/spirv)
add_subdirectory(webgpu/gpu)
add_subdirectory(dynamics)
add_subdirectory(scene)
if("net" IN_LIST BRO_ENABLED_PACKS)
    add_subdirectory(net)
    add_subdirectory(steam)
endif()
add_subdirectory(video)
add_subdirectory(pdf)
add_subdirectory(ocr)
add_subdirectory(engine)
add_subdirectory(eye)
add_subdirectory(geo)
add_subdirectory(linalg)
add_subdirectory(cad)
add_subdirectory(lottie)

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

# src/gfx drawing by the GPU and by the CPU, pixel by pixel.
add_subdirectory(${bro_SOURCE_DIR}/tests/gfx ${bro_BINARY_DIR}/tests/gfx)
