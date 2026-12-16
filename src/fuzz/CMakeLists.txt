# Standalone / libFuzzer-compatible fuzz harnesses for untrusted input parsers.
# Built when -DBRO_BUILD_FUZZERS=ON. By default each binary embeds a deterministic
# corpus + mutation driver (fuzz_driver.h) so it runs directly under GCC/Clang
# ASan+UBSan without needing -fsanitize=fuzzer.

add_executable(bro_fuzz_html_css_svg fuzz_html_css_svg.cpp)
target_link_libraries(bro_fuzz_html_css_svg PRIVATE
    bro_engine
    bro_layout
    bro_dom
    bro_render
    bro_util
)
target_include_directories(bro_fuzz_html_css_svg PRIVATE ${bro_SOURCE_DIR}/src)

add_executable(bro_fuzz_json_settings fuzz_json_settings.cpp)
target_link_libraries(bro_fuzz_json_settings PRIVATE
    bro_engine
    bro_util
)
target_include_directories(bro_fuzz_json_settings PRIVATE ${bro_SOURCE_DIR}/src)

add_executable(bro_fuzz_terminal_vt fuzz_terminal_vt.cpp)
target_link_libraries(bro_fuzz_terminal_vt PRIVATE
    bro_terminal
    bro_util
)
target_include_directories(bro_fuzz_terminal_vt PRIVATE ${bro_SOURCE_DIR}/src)

add_executable(bro_fuzz_image_decode fuzz_image_decode.cpp)
target_link_libraries(bro_fuzz_image_decode PRIVATE
    broimage
)
target_include_directories(bro_fuzz_image_decode PRIVATE ${bro_SOURCE_DIR}/src)

add_executable(bro_fuzz_mesh_import fuzz_mesh_import.cpp)
target_link_libraries(bro_fuzz_mesh_import PRIVATE
    bromesh
)
target_include_directories(bro_fuzz_mesh_import PRIVATE ${bro_SOURCE_DIR}/src)

add_executable(bro_fuzz_brokernel fuzz_brokernel.cpp)
target_link_libraries(bro_fuzz_brokernel PRIVATE
    brokernel
)
target_include_directories(bro_fuzz_brokernel PRIVATE ${bro_SOURCE_DIR}/src)

add_executable(bro_fuzz_brolink_wire fuzz_brolink_wire.cpp)
target_link_libraries(bro_fuzz_brolink_wire PRIVATE
    brolink
    bromux
    bropty
)
target_include_directories(bro_fuzz_brolink_wire PRIVATE ${bro_SOURCE_DIR}/src)

add_executable(bro_fuzz_webgl_tile fuzz_webgl_tile.cpp)
target_link_libraries(bro_fuzz_webgl_tile PRIVATE
    bro_webgl
    bro_tile
    bro_util
)
target_include_directories(bro_fuzz_webgl_tile PRIVATE ${bro_SOURCE_DIR}/src)
