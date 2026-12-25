# bro.pdf: reading PDFs and writing them, two libraries that share nothing;
# changing one that was read, which is built on both; and holding one to the
# standards for keeping and for access, which is built on reading.
add_subdirectory(read)
add_subdirectory(write)
add_subdirectory(edit)
add_subdirectory(check)
