add_library(bro_net STATIC
    congestion.cpp
    crypto.cpp
    handshake.cpp
    link.cpp
    net_service.cpp
    rollback_session.cpp
    udp_socket.cpp
    bronze_api/net_rollback_api.cpp
    bronze_api/net_capsule_api.cpp
)
target_include_directories(bro_net PUBLIC
    ${bro_SOURCE_DIR}/src
    ${bronze_SOURCE_DIR}/src
)
target_compile_definitions(bro_net PRIVATE BRONZE_EMBED_SHARED)

target_link_libraries(bro_net PUBLIC bro_util bronze_check PRIVATE OpenSSL::Crypto)
if(WIN32)
    target_link_libraries(bro_net PRIVATE ws2_32)
endif()

if(BRO_BUILD_TESTS)
    add_executable(bro_net_link_test ${bro_SOURCE_DIR}/tests/test_net_link.cpp)
    target_link_libraries(bro_net_link_test PRIVATE bro_net)
    target_compile_features(bro_net_link_test PRIVATE cxx_std_20)
    add_test(NAME bro_net_link_test COMMAND bro_net_link_test)

    add_executable(bro_net_service_test ${bro_SOURCE_DIR}/tests/test_net_service.cpp)
    target_link_libraries(bro_net_service_test PRIVATE bro_net)
    target_compile_features(bro_net_service_test PRIVATE cxx_std_20)
    add_test(NAME bro_net_service_test COMMAND bro_net_service_test)

    add_executable(bro_net_rollback_test
        ${bro_SOURCE_DIR}/tests/test_net_rollback.cpp
    )
    target_include_directories(bro_net_rollback_test PRIVATE
        ${bro_SOURCE_DIR}/src
        ${bro_SOURCE_DIR}/src/bronze_host
        ${bronze_SOURCE_DIR}/src
    )
    target_link_libraries(bro_net_rollback_test PRIVATE
        bro_net
        bronze::runtime_shared
        bronze_check
    )
    target_compile_features(bro_net_rollback_test PRIVATE cxx_std_20)
    add_test(NAME bro_net_rollback_test COMMAND bro_net_rollback_test)
endif()
