# Holding a PDF that was read to PDF/A-2 and PDF/UA-1.
add_library(bro_pdf_check STATIC
    annotations.cpp
    check.cpp
    content.cpp
    fonts.cpp
    rules.cpp
    structure.cpp
    xmp.cpp
)
target_include_directories(bro_pdf_check PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_pdf_check PUBLIC bro_pdf_read)
