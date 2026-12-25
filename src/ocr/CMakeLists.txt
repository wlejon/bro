# Reading the text in pictures: by the machine's own fonts, without a trained model.
add_library(bro_ocr STATIC
    image.cpp
    language.cpp
    layout.cpp
    letters.cpp
    read.cpp
)
target_include_directories(bro_ocr PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_ocr
    PUBLIC bro_gfx bro_pdf_read
    PRIVATE bro_util)
