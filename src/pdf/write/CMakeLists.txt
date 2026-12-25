# Writing PDFs: a document cut into pages, each drawn as PDF operators.
add_library(bro_pdf_write STATIC
    archive.cpp
    canvas_vectors.cpp
    content.cpp
    doc.cpp
    fields.cpp
    fonts.cpp
    images.cpp
    labels.cpp
    leaders.cpp
    margin_boxes.cpp
    marks.cpp
    page_content.cpp
    page_css.cpp
    page_floats.cpp
    paginate.cpp
    painter.cpp
    painter_conic.cpp
    painter_filter.cpp
    painter_glyph.cpp
    painter_marks.cpp
    painter_picture.cpp
    painter_shading.cpp
    painter_text.cpp
    pdf_renderer.cpp
    picture_files.cpp
    print.cpp
    screen_pages.cpp
    script.cpp
    subset.cpp
    tags.cpp
)
target_include_directories(bro_pdf_write PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_pdf_write
    PUBLIC bro_gfx bro_gfx_gpu bro_render bro_dom bro_layout bro_canvas htmlayout
    PRIVATE miniz broimage::broimage bro_harfbuzz bro_util)
