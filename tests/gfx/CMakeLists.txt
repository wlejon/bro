# bro_gfx_test [cases] [group] [case]: random drawings by src/gfx's GPU half and
# by its CPU half, which are to be the same picture.
add_executable(bro_gfx_test gpu_and_cpu.cpp)
target_link_libraries(bro_gfx_test PRIVATE bro_gfx_gpu bro_gfx broimage::broimage)
