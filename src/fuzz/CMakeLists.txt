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
