# Standalone / libFuzzer-compatible fuzz harnesses for untrusted input parsers.
# Built when -DBRO_BUILD_FUZZERS=ON. By default each binary embeds a deterministic
# corpus + mutation driver (fuzz_driver.h) so it runs directly under GCC/Clang
# ASan+UBSan without needing -fsanitize=fuzzer. Set -DBRO_FUZZ_LIBFUZZER=ON
# with Clang to link real coverage-guided libFuzzer (-fsanitize=fuzzer).

option(BRO_FUZZ_LIBFUZZER "Link fuzz harnesses with Clang libFuzzer (-fsanitize=fuzzer)" OFF)

function(bro_add_fuzzer target source)
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE ${ARGN})
    target_include_directories(${target} PRIVATE ${bro_SOURCE_DIR}/src)
    if(BRO_FUZZ_LIBFUZZER)
        target_compile_definitions(${target} PRIVATE BRO_FUZZ_LIBFUZZER=1)
        target_compile_options(${target} PRIVATE -fsanitize=fuzzer)
        target_link_options(${target} PRIVATE -fsanitize=fuzzer)
    endif()
endfunction()

bro_add_fuzzer(bro_fuzz_html_css_svg fuzz_html_css_svg.cpp
    bro_engine
    bro_layout
    bro_dom
    bro_render
    bro_util
)

bro_add_fuzzer(bro_fuzz_json_settings fuzz_json_settings.cpp
    bro_engine
    bro_util
)

bro_add_fuzzer(bro_fuzz_terminal_vt fuzz_terminal_vt.cpp
    bro_terminal
    bro_util
)

bro_add_fuzzer(bro_fuzz_image_decode fuzz_image_decode.cpp
    broimage
)

bro_add_fuzzer(bro_fuzz_mesh_import fuzz_mesh_import.cpp
    bromesh
)

bro_add_fuzzer(bro_fuzz_brokernel fuzz_brokernel.cpp
    brokernel
)

bro_add_fuzzer(bro_fuzz_brolink_wire fuzz_brolink_wire.cpp
    brolink
    bromux
    bropty
)

bro_add_fuzzer(bro_fuzz_webgl_tile fuzz_webgl_tile.cpp
    bro_webgl
    bro_tile
    bro_util
)

bro_add_fuzzer(bro_fuzz_bronze_search fuzz_bronze_search.cpp
    bronze_parse
    bronze_lex
    bronze_regex
    bronze_support
    brosearch
)

bro_add_fuzzer(bro_fuzz_bronze_json_lower fuzz_bronze_json_lower.cpp
    bronze_lower
    bronze_il
    bronze_parse
    bronze_lex
    bronze_json
    bronze_regex
    bronze_support
)

bro_add_fuzzer(bro_fuzz_audio_video fuzz_audio_video.cpp
    broaudio
    bro_video
    bro_util
)

bro_add_fuzzer(bro_fuzz_table_box3d fuzz_table_box3d.cpp
    brotable
    box3d
)

# bro.office's readers are sources of bro_bronze_host; here they are built alone.
file(GLOB _bro_office_sources CONFIGURE_DEPENDS ${bro_SOURCE_DIR}/src/office/*.cpp)
bro_add_fuzzer(bro_fuzz_office fuzz_office.cpp
    bro_gfx
    bro_util
    miniz
)
target_sources(bro_fuzz_office PRIVATE ${_bro_office_sources})

bro_add_fuzzer(bro_fuzz_pdf fuzz_pdf.cpp
    bro_pdf_read
)

bro_add_fuzzer(bro_fuzz_fonts fuzz_fonts.cpp
    bro_gfx
)

bro_add_fuzzer(bro_fuzz_rtc fuzz_rtc.cpp
    bro_net
)

bro_add_fuzzer(bro_fuzz_cad fuzz_cad.cpp
    bro_cad
)

bro_add_fuzzer(bro_fuzz_wasm fuzz_wasm.cpp
    bronze_wasm_text
    bronze_wasm
)

bro_add_fuzzer(bro_fuzz_linalg fuzz_linalg.cpp
    bro_linalg
)

bro_add_fuzzer(bro_fuzz_ocr fuzz_ocr.cpp
    bro_ocr
)

bro_add_fuzzer(bro_fuzz_avif_encode fuzz_avif_encode.cpp
    bro_avif
    broimage
)
