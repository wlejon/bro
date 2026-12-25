# Changing PDFs: pages, forms, annotations, redaction, signatures' facts and
# the file written back. What is read stays with pdf/read, and new fonts and
# numbers are written with pdf/write.
if(NOT TARGET OpenSSL::Crypto)
    find_package(OpenSSL REQUIRED GLOBAL)
endif()

add_library(bro_pdf_edit STATIC
    annotations.cpp
    cutter.cpp
    forms.cpp
    objects.cpp
    pages.cpp
    redact.cpp
    save.cpp
    sign.cpp
    signatures.cpp
    since.cpp
    typeset.cpp
)
target_include_directories(bro_pdf_edit PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_pdf_edit
    PUBLIC bro_pdf_read bro_render
    PRIVATE bro_pdf_write broimage::broimage OpenSSL::Crypto)
