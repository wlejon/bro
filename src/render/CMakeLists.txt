# --- Bidi (UAX #9) ---
#
# Its own target for one reason: bidi.cpp is the only file in bro that includes
# an ICU header, and ICU's headers only declare the symbols the vendored subset
# actually exports when a specific set of renaming macros is defined. Confining
# both the include path and those macros to a one-file target keeps them out of
# every other translation unit, where they would be inert at best and confusing
# at worst.
add_library(bro_bidi STATIC bidi.cpp)
target_include_directories(bro_bidi PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_bidi PUBLIC bro_util)
target_link_libraries(bro_bidi PRIVATE skia_icu_bidi_api)

# --- The render module's GPU stages (brokernel) ---
#
# shaders/*.bk, embedded as strings (<file>.src.h) and compiled in process by
# brass to SPIR-V when first used (kernel_shader.h).
set(RENDER_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_bk")
file(MAKE_DIRECTORY "${RENDER_GEN_DIR}")
set(RENDER_BK_HEADERS "")
foreach(_pair "present:kBkPresentSrc" "frame_diff:kBkFrameDiffSrc" "kernel_canvas:kBkKernelCanvasSrc" "rgba_to_nv12:kBkRgbaToNv12Src")
    string(REPLACE ":" ";" _pair "${_pair}")
    list(GET _pair 0 _bk)
    list(GET _pair 1 _var)
    set(_in "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_bk}.bk")
    set(_out "${RENDER_GEN_DIR}/${_bk}.bk.src.h")
    add_custom_command(
        OUTPUT  "${_out}"
        COMMAND ${CMAKE_COMMAND} -DINPUT="${_in}" -DOUTPUT="${_out}" -DVAR_NAME="${_var}"
                -P "${bro_SOURCE_DIR}/cmake/embed_js.cmake"
        DEPENDS "${_in}" "${bro_SOURCE_DIR}/cmake/embed_js.cmake"
        COMMENT "Embedding render/shaders/${_bk}.bk"
    )
    list(APPEND RENDER_BK_HEADERS "${_out}")
endforeach()

# --- The device: its queues, memory and frames, and the shaders compiled for it ---
find_package(Vulkan REQUIRED)

add_library(bro_vulkan STATIC
    vulkan_compute.cpp
    vulkan_compute_export.cpp
    vulkan_compute_timing.cpp
    vulkan_context.cpp
    vulkan_context_device.cpp
    vulkan_context_resources.cpp
    vulkan_context_rt.cpp
    vulkan_external_buffer.cpp
    vulkan_descriptor_check.cpp
    gpu_breadcrumbs.cpp
    vulkan_debug.cpp
    vulkan_frames.cpp
    vulkan_memory_pool.cpp
    vulkan_pipeline_cache.cpp
    vulkan_queue.cpp
    vulkan_sampler_cache.cpp
    vulkan_util.cpp
    pci_link.cpp
    kernel_shader.cpp
    spirv_stats.cpp
    ${RENDER_BK_HEADERS}
)
target_include_directories(bro_vulkan PUBLIC ${bro_SOURCE_DIR}/src)
target_include_directories(bro_vulkan PRIVATE ${RENDER_GEN_DIR})
target_link_libraries(bro_vulkan PUBLIC bro_platform bro_util Vulkan::Vulkan)
target_link_libraries(bro_vulkan PRIVATE brokernel)
if(WIN32)
    target_link_libraries(bro_vulkan PRIVATE setupapi)   # pci_link.cpp
endif()

# --- Render library ---

add_library(bro_render STATIC
    skia_canvas_renderer.cpp
    skia_backend.cpp
    shared_pixels_image.cpp
    skia_paint_helpers.cpp
    shadow_ninepatch.cpp
    skia_gpu.cpp
    skia_gpu_upload.cpp
    skia_persistent_cache.cpp
    vulkan_swapchain.cpp
    vulkan_presenter.cpp
    vulkan_presenter_blend.cpp
    vulkan_presenter_picture.cpp
    vulkan_presenter_flash.cpp
    vulkan_presenter_timing.cpp
    frame_damage.cpp
    pixel_convert.cpp
    raster_renderer.cpp
    font_fallback.cpp
    font_family.cpp
    system_font_mgr.cpp
    shaped_run.cpp
    filter_chain.cpp
    recording_renderer.cpp
    command_replayer.cpp
    damage.cpp
    image_cache.cpp
    image_store.cpp
    image_source.cpp
    image_codecs.cpp
    svg_image.cpp
    animated_image.cpp
    software_cursor.cpp
    remote_picture.cpp
    kernel_canvas.cpp
)
if(WIN32)
    # The remote viewer's zero-copy path: decoder D3D11 pictures into Vulkan.
    target_sources(bro_render PRIVATE remote_picture_d3d11.cpp)
    target_link_libraries(bro_render PRIVATE d3d11 dxgi)
endif()
target_include_directories(bro_render PUBLIC ${bro_SOURCE_DIR}/src)
target_include_directories(bro_render PRIVATE ${RENDER_GEN_DIR})
target_link_libraries(bro_render PUBLIC bro_vulkan bro_platform skia skia_shaper bro_util bro_bidi broimage::broimage Vulkan::Vulkan)
target_link_libraries(bro_render PRIVATE brokernel)

# WebP decoding. Its own small library rather than a part of bro_render,
# because bro has two independent image entry points that must agree — the
# renderer's draw path (image_cache.cpp, here) and `new Image()` (bronze_host's
# host_image.cpp) — and neither of those links the other. See
# webp_image.h for the full why, and skia_modules.cmake for why libwebp is
# compiled from the Skia source bundle rather than pulled from vcpkg.
add_library(bro_webp STATIC webp_image.cpp)
target_include_directories(bro_webp PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_webp PRIVATE webp_decode broimage::broimage)
target_link_libraries(bro_render PRIVATE bro_webp)

# AVIF's AV1 decode: dav1d (BSD-2) from vcpkg, registered with broimage,
# which reads the HEIF container and converts the YUV itself. vcpkg's dav1d
# is a meson build with no CMake package: found by header and library.
find_path(DAV1D_INCLUDE_DIR dav1d/dav1d.h REQUIRED)
find_library(DAV1D_LIBRARY_RELEASE NAMES dav1d libdav1d REQUIRED)
if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    find_library(DAV1D_LIBRARY_DEBUG NAMES dav1d libdav1d
                 PATHS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/lib" NO_DEFAULT_PATH)
endif()
add_library(bro_avif STATIC avif_av1.cpp)
target_include_directories(bro_avif PUBLIC ${bro_SOURCE_DIR}/src)
target_include_directories(bro_avif PRIVATE ${DAV1D_INCLUDE_DIR})
if(DAV1D_LIBRARY_DEBUG)
    target_link_libraries(bro_avif PRIVATE optimized ${DAV1D_LIBRARY_RELEASE} debug ${DAV1D_LIBRARY_DEBUG})
else()
    target_link_libraries(bro_avif PRIVATE ${DAV1D_LIBRARY_RELEASE})
endif()
target_link_libraries(bro_avif PRIVATE broimage::broimage)
target_link_libraries(bro_render PRIVATE bro_avif)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(bro_render PRIVATE
        vulkan_dmabuf_importer.cpp
        remote_picture_dmabuf.cpp
        kms_direct_presenter.cpp
        scanout_capture.cpp
    )
    target_link_libraries(bro_render PUBLIC brodmabuf::brodmabuf)
endif()

if(BRO_BUILD_TESTS)
    add_executable(bro_vulkan_test tests/test_vulkan.cpp)
    target_link_libraries(bro_vulkan_test PRIVATE bro_render bro_platform bro_util skia Vulkan::Vulkan)
    target_include_directories(bro_vulkan_test PRIVATE ${bro_SOURCE_DIR}/src)

    add_executable(bro_software_cursor_test tests/test_software_cursor.cpp)
    target_link_libraries(bro_software_cursor_test PRIVATE bro_render bro_platform bro_util skia Vulkan::Vulkan)
    target_include_directories(bro_software_cursor_test PRIVATE ${bro_SOURCE_DIR}/src)

    add_executable(bro_shadow_ninepatch_test tests/test_shadow_ninepatch.cpp)
    target_link_libraries(bro_shadow_ninepatch_test PRIVATE bro_render bro_platform bro_util skia Vulkan::Vulkan)
    target_include_directories(bro_shadow_ninepatch_test PRIVATE ${bro_SOURCE_DIR}/src)

    add_executable(bro_frame_damage_test tests/test_frame_damage.cpp)
    target_link_libraries(bro_frame_damage_test PRIVATE bro_render bro_platform bro_util skia Vulkan::Vulkan)
    target_include_directories(bro_frame_damage_test PRIVATE ${bro_SOURCE_DIR}/src)

    add_executable(bro_pci_link_test tests/test_pci_link.cpp)
    target_link_libraries(bro_pci_link_test PRIVATE bro_render bro_platform bro_util skia Vulkan::Vulkan)
    target_include_directories(bro_pci_link_test PRIVATE ${bro_SOURCE_DIR}/src)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(bro_vulkan_dmabuf_test tests/test_dmabuf_presenter.cpp)
        target_link_libraries(bro_vulkan_dmabuf_test PRIVATE bro_render bro_platform bro_util skia Vulkan::Vulkan brodmabuf::brodmabuf)
        target_include_directories(bro_vulkan_dmabuf_test PRIVATE ${bro_SOURCE_DIR}/src)
    endif()
endif()
