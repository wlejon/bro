# Linear algebra in double precision, dense and sparse, on the CPU (bro.linalg).
add_library(bro_linalg STATIC
    kernels.cpp
    blas.cpp
    factor.cpp
    qr.cpp
    eigen.cpp
    eigen_general.cpp
    sparse.cpp
    order.cpp
    sparse_cholesky.cpp
    sparse_lu.cpp
    precondition.cpp
    krylov.cpp
    sparse_eigen.cpp
    bounded.cpp
)

target_include_directories(bro_linalg PUBLIC ${bro_SOURCE_DIR}/src)
target_compile_features(bro_linalg PUBLIC cxx_std_20)
target_link_libraries(bro_linalg PUBLIC bro_util)

if(MSVC)
    target_compile_options(bro_linalg PRIVATE /MP /permissive- /utf-8)
endif()

if(BRO_BUILD_TESTS)
    add_executable(bro_linalg_test ${bro_SOURCE_DIR}/tests/unit/test_linalg.cpp)
    target_link_libraries(bro_linalg_test PRIVATE bro_linalg)
endif()
