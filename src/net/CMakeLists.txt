add_library(bro_net STATIC
    congestion.cpp
    crypto.cpp
    handshake.cpp
    link.cpp
    net_service.cpp
    capsule.cpp
    tcp_socket.cpp
    udp_socket.cpp
    rtc/connection.cpp
    rtc/link.cpp
    rtc/link_stats.cpp
    rtc/media/allocation.cpp
    rtc/media/bandwidth.cpp
    rtc/media/call_media.cpp
    rtc/media/call_receive.cpp
    rtc/media/call_stats.cpp
    rtc/media/dependency_descriptor.cpp
    rtc/media/fec.cpp
    rtc/media/frame_buffer.cpp
    rtc/media/frame_tap.cpp
    rtc/media/media_types.cpp
    rtc/media/pacer.cpp
    rtc/media/rtx.cpp
    rtc/media/tones.cpp
    rtc/media/twcc.cpp
    rtc/media/video_descriptor.cpp
    rtc/media/video_units.cpp
    rtc/names.cpp
    rtc/session/data_transport.cpp
    rtc/session/jsep.cpp
    rtc/session/jsep_apply.cpp
    rtc/session/jsep_create.cpp
    rtc/session/reassembly.cpp
    rtc/session/sctp_association.cpp
    rtc/session/sctp_congestion.cpp
    rtc/session/sctp_packet.cpp
    rtc/session/sctp_receive.cpp
    rtc/session/sctp_transmit.cpp
    rtc/session/sdp_parse.cpp
    rtc/session/sdp_write.cpp
    rtc/transport/address_watch.cpp
    rtc/transport/dtls.cpp
    rtc/transport/ice_agent.cpp
    rtc/transport/ice_candidate.cpp
    rtc/transport/ice_gathering.cpp
    rtc/transport/peer_transport.cpp
    rtc/transport/rtp.cpp
    rtc/transport/rtp_session.cpp
    rtc/transport/server_stream.cpp
    rtc/transport/srtp.cpp
    rtc/transport/stun.cpp
    rtc/transport/transport_host.cpp
    rtc/transport/turn_client.cpp
    rtc/transport/turn_stream.cpp
    bronze_api/net_capsule_api.cpp
)
target_include_directories(bro_net PUBLIC
    ${bro_SOURCE_DIR}/src
    ${bronze_SOURCE_DIR}/src
)
target_compile_definitions(bro_net PRIVATE BRONZE_EMBED_SHARED)

target_link_libraries(bro_net PUBLIC bro_util bronze_check PRIVATE OpenSSL::SSL OpenSSL::Crypto)
if(WIN32)
    target_link_libraries(bro_net PRIVATE ws2_32 iphlpapi)
endif()

if(BRO_BUILD_TESTS)
    # The promises of a game played together, tried on the code itself.
    add_executable(bro_match_promises ${bro_SOURCE_DIR}/tests/unit/test_match_promises.cpp match.cpp)
    target_include_directories(bro_match_promises PRIVATE ${bro_SOURCE_DIR}/src)
    target_compile_features(bro_match_promises PRIVATE cxx_std_20)
    add_test(NAME bro_match_promises COMMAND bro_match_promises)

    # Data channels over a bad link, descriptions, and offers and answers.
    add_executable(bro_rtc_session_test ${bro_SOURCE_DIR}/tests/unit/test_rtc_session.cpp)
    target_link_libraries(bro_rtc_session_test PRIVATE bro_net)
    target_compile_features(bro_rtc_session_test PRIVATE cxx_std_20)
    add_test(NAME bro_rtc_session_test COMMAND bro_rtc_session_test)

    add_executable(bro_rtc_transport_test ${bro_SOURCE_DIR}/tests/unit/test_rtc_transport.cpp)
    target_link_libraries(bro_rtc_transport_test PRIVATE bro_net)
    target_compile_features(bro_rtc_transport_test PRIVATE cxx_std_20)
    add_test(NAME bro_rtc_transport_test COMMAND bro_rtc_transport_test)

    # Calls over a network that loses, delays and narrows, by numbers.
    add_executable(bro_rtc_call_test ${bro_SOURCE_DIR}/tests/unit/test_rtc_call.cpp)
    target_link_libraries(bro_rtc_call_test PRIVATE bro_net)
    target_compile_features(bro_rtc_call_test PRIVATE cxx_std_20)
    add_test(NAME bro_rtc_call_test COMMAND bro_rtc_call_test)

    # The parts of one: packets, repairs, pictures, the rate, and TURN over TCP and TLS.
    add_executable(bro_rtc_media_test ${bro_SOURCE_DIR}/tests/unit/test_rtc_media.cpp)
    target_link_libraries(bro_rtc_media_test PRIVATE bro_net OpenSSL::SSL OpenSSL::Crypto)
    target_compile_features(bro_rtc_media_test PRIVATE cxx_std_20)
    add_test(NAME bro_rtc_media_test COMMAND bro_rtc_media_test)

    add_executable(bro_net_link_test ${bro_SOURCE_DIR}/tests/test_net_link.cpp)
    target_link_libraries(bro_net_link_test PRIVATE bro_net)
    target_compile_features(bro_net_link_test PRIVATE cxx_std_20)
    add_test(NAME bro_net_link_test COMMAND bro_net_link_test)

    add_executable(bro_net_service_test ${bro_SOURCE_DIR}/tests/test_net_service.cpp)
    target_link_libraries(bro_net_service_test PRIVATE bro_net)
    target_compile_features(bro_net_service_test PRIVATE cxx_std_20)
    add_test(NAME bro_net_service_test COMMAND bro_net_service_test)

    add_executable(bro_net_capsule_test
        ${bro_SOURCE_DIR}/tests/test_net_capsule.cpp
    )
    target_include_directories(bro_net_capsule_test PRIVATE
        ${bro_SOURCE_DIR}/src
        ${bro_SOURCE_DIR}/src/bronze_host
        ${bronze_SOURCE_DIR}/src
    )
    target_link_libraries(bro_net_capsule_test PRIVATE
        bro_net
        bronze::runtime_shared
        bronze_check
    )
    target_compile_features(bro_net_capsule_test PRIVATE cxx_std_20)
    add_test(NAME bro_net_capsule_test COMMAND bro_net_capsule_test)
endif()
