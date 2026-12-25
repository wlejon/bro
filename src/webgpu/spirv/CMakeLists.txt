find_package(Vulkan REQUIRED)

# WGSL's tree to SPIR-V, and what a pipeline has to know of it
# (shader_compiler.h). Of webgpu/gpu it takes only shader_reflection.h.
add_library(bro_wgsl_spirv STATIC
    shader_compiler.cpp
    spirv_builtins.cpp
    spirv_expr.cpp
    spirv_facts.cpp
    spirv_memory.cpp
    spirv_module.cpp
    spirv_statements.cpp
    spirv_textures.cpp
    spirv_types.cpp
)
target_include_directories(bro_wgsl_spirv PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_wgsl_spirv PUBLIC bro_wgsl Vulkan::Vulkan PRIVATE brass)

if(BRO_BUILD_TESTS)
    add_executable(bro_wgsl_spirv_test tests/test_spirv.cpp)
    target_link_libraries(bro_wgsl_spirv_test PRIVATE bro_wgsl_spirv brass)
endif()
