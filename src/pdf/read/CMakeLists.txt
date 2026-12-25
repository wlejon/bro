# Reading PDFs: the file format, drawing pages through src/gfx, and their text.
if(NOT TARGET OpenSSL::Crypto)
    find_package(OpenSSL REQUIRED GLOBAL)
endif()

add_library(bro_pdf_read STATIC
    article.cpp
    chart.cpp
    cmap.cpp
    color.cpp
    compare.cpp
    crypt.cpp
    document.cpp
    encoding.cpp
    fax.cpp
    figures.cpp
    file.cpp
    filters.cpp
    font.cpp
    function.cpp
    icc.cpp
    image.cpp
    info.cpp
    interp.cpp
    interp_paint.cpp
    interp_text.cpp
    jbig2.cpp
    jbig2_huffman.cpp
    jpx.cpp
    jpx_block.cpp
    object.cpp
    program.cpp
    scan.cpp
    shading.cpp
    structure.cpp
    svg.cpp
    tables.cpp
    tags.cpp
    text.cpp
    type1.cpp
)
target_include_directories(bro_pdf_read PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_pdf_read
    PUBLIC bro_gfx
    PRIVATE bro_harfbuzz broimage::broimage OpenSSL::Crypto bro_util)
