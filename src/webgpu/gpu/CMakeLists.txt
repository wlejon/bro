find_package(Vulkan REQUIRED)

# WebGPU's objects on the shared Vulkan context (webgpu.h).
add_library(bro_webgpu STATIC
    bindings.cpp
    buffer.cpp
    canvas_context.cpp
    capabilities.cpp
    command_encoder.cpp
    copies.cpp
    device.cpp
    enums.cpp
    executor.cpp
    external_texture.cpp
    formats.cpp
    indirect_kernel.cpp
    internal_kernel.cpp
    pass_encoder.cpp
    pipeline.cpp
    queue.cpp
    queue_external.cpp
    render_pipeline.cpp
    state.cpp
    texture.cpp
    timestamp_kernel.cpp
)
target_include_directories(bro_webgpu PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_webgpu PUBLIC bro_render bro_util Vulkan::Vulkan)

if(BRO_BUILD_TESTS)
    add_executable(bro_webgpu_core_test tests/test_webgpu_core.cpp)
    target_link_libraries(bro_webgpu_core_test PRIVATE bro_webgpu bro_render bro_platform bro_util Vulkan::Vulkan)
    target_include_directories(bro_webgpu_core_test PRIVATE ${bro_SOURCE_DIR}/src)
endif()
