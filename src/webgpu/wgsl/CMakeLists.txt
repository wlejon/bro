# WGSL read and checked into a typed tree (wgsl_ast.h). No dependencies.
add_library(bro_wgsl STATIC
    wgsl_builtins.cpp
    wgsl_builtins_texture.cpp
    wgsl_check_call.cpp
    wgsl_check_entry.cpp
    wgsl_check_expr.cpp
    wgsl_check_module.cpp
    wgsl_check_stmt.cpp
    wgsl_check_type.cpp
    wgsl_fold.cpp
    wgsl_fold_builtin.cpp
    wgsl_lexer.cpp
    wgsl_override.cpp
    wgsl_parser.cpp
    wgsl_types.cpp
    wgsl_uniformity.cpp
)
target_include_directories(bro_wgsl PUBLIC ${bro_SOURCE_DIR}/src)

if(BRO_BUILD_TESTS)
    add_executable(bro_wgsl_test tests/test_wgsl.cpp)
    target_link_libraries(bro_wgsl_test PRIVATE bro_wgsl)
endif()
