find_package(Vulkan REQUIRED)

add_library(bro_webgl STATIC
    webgl2_context.cpp
    vulkan/webgl_vk_canvas.cpp
    vulkan/webgl_vk_glsl.cpp
    vulkan/webgl_vk_link.cpp
    essl/essl_ast.cpp
    essl/essl_builtins.cpp
    essl/essl_codegen.cpp
    essl/essl_codegen_builtins.cpp
    essl/essl_codegen_expr.cpp
    essl/essl_expr.cpp
    essl/essl_fold.cpp
    essl/essl_parser.cpp
    essl/essl_preprocess.cpp
    vulkan/webgl_vk_pipeline.cpp
    vulkan/webgl_vk_context.cpp
    vulkan/webgl_vk_context_buffers.cpp
    vulkan/webgl_vk_context_program.cpp
    vulkan/webgl_vk_context_introspection.cpp
    vulkan/webgl_program_lookup.cpp
    vulkan/webgl_vk_context_placeholders.cpp
    vulkan/webgl_vk_context_uniforms.cpp
    vulkan/webgl_vk_context_textures.cpp
    vulkan/webgl_vk_context_texstorage.cpp
    vulkan/webgl_vk_context_texcopy.cpp
    vulkan/webgl_vk_context_samplers.cpp
    vulkan/webgl_vk_context_framebuffers.cpp
    vulkan/webgl_vk_context_renderbuffers.cpp
    vulkan/webgl_vk_context_drawcalls.cpp
    vulkan/webgl_vk_context_vertices.cpp
    vulkan/webgl_vk_context_maskedclear.cpp
    vulkan/webgl_vk_context_queries.cpp
    vulkan/webgl_vk_context_sync.cpp
    vulkan/webgl_vk_context_feedback.cpp
    vulkan/webgl_vk_context_getters.cpp
    vulkan/webgl_vk_context_blit.cpp
    vulkan/webgl_vk_context_clear.cpp
    vulkan/webgl_vk_context_readback.cpp
    vulkan/webgl_vk_context_parameters.cpp
    vulkan/webgl_vk_formats.cpp
    vulkan/webgl_vk_texformat.cpp
    vulkan/webgl_vk_pixels.cpp
    vulkan/webgl_vk_context_commands.cpp
    vulkan/webgl_vk_context_draw.cpp
    vulkan/webgl_vk_stream.cpp
    vulkan/webgl_vk_caps.cpp
    client/webgl_ring.cpp
    client/webgl_blob.cpp
    client/webgl_client.cpp
    client/webgl_replay.cpp
    client/webgl_client_async.cpp
    client/webgl_client_programs.cpp
    client/webgl_channel.cpp
    client/webgl_thread.cpp
)
target_include_directories(bro_webgl PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_webgl PUBLIC bro_render bro_util Vulkan::Vulkan)
# Its shaders are compiled by essl/, which writes SPIR-V with brass's module.
target_link_libraries(bro_webgl PRIVATE brass)

if(BRO_BUILD_TESTS)
    add_executable(bro_vulkan_webgl_test tests/test_webgl_vulkan.cpp)
    target_link_libraries(bro_vulkan_webgl_test PRIVATE bro_webgl bro_render bro_platform bro_util skia Vulkan::Vulkan)
    target_include_directories(bro_vulkan_webgl_test PRIVATE ${bro_SOURCE_DIR}/src)

    add_executable(bro_webgl_ring_test tests/test_webgl_ring.cpp)
    target_link_libraries(bro_webgl_ring_test PRIVATE bro_webgl bro_render bro_platform bro_util skia Vulkan::Vulkan)
    target_include_directories(bro_webgl_ring_test PRIVATE ${bro_SOURCE_DIR}/src)
endif()
