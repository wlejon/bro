find_package(unofficial-libvpx CONFIG REQUIRED)
find_package(Opus CONFIG REQUIRED)
include(${bro_SOURCE_DIR}/cmake/dav1d.cmake)

add_library(bro_video STATIC
    media_backend.cpp
    media_support.cpp
    media_clock.cpp
    media_bytes.cpp
    webm_format.cpp
    webm_demuxer.cpp
    mp4_demuxer.cpp
    mp4_extras.cpp
    webm_writer.cpp
    mp4_writer.cpp
    page_stream.cpp
    page_stream_parser.cpp
    page_stream_source.cpp
    camera_feed.cpp
    video_decoder.cpp
    av1_decoder.cpp
    device_decoder.cpp
    decode_limits.cpp
    vulkan_decoder.cpp
    h264_stream.cpp
    h265_stream.cpp
    h265_parameters.cpp
    audio_decoder.cpp
    audio_reader.cpp
    sound_file_source.cpp
    rgba_to_yuv.cpp
    webm_encoder.cpp
    webm_encoder_codec.cpp
    av1_obu.cpp
    avc_config.cpp
    gif_encoder.cpp
    video_pipeline.cpp
    video_pipeline_sync.cpp
    media_analysis.cpp
    frame_reader.cpp
    picture.cpp
    picture_shape.cpp
    packet_decoders.cpp
    codec_session.cpp
    live_encoders.cpp
    codec_works.cpp
    call_codecs.cpp
    call_h264.cpp
    call_sound_encoder.cpp
    layered_encoder.cpp
    recorder_work.cpp
)
target_include_directories(bro_video PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_video
    PUBLIC bro_util bro_vulkan
    PRIVATE unofficial::libvpx::libvpx
            bro_dav1d
            Opus::opus
)

# H.264 and H.265 are decoded by macOS there, and by the GPU elsewhere
# (vulkan_decoder), as AV1 and VP9 are where it takes them (hw/).
if(APPLE)
    target_sources(bro_video PRIVATE videotoolbox_decoder.cpp)
    target_link_libraries(bro_video PRIVATE "-framework VideoToolbox" "-framework CoreMedia"
                                            "-framework CoreVideo" "-framework CoreFoundation")
else()
    target_sources(bro_video PRIVATE
        hw/av1_frame.cpp
        hw/av1_sequence.cpp
        hw/av1_stream.cpp
        hw/device.cpp
        hw/hardware_decoder.cpp
        hw/session.cpp
        hw/vp9_headers.cpp
        hw/vp9_stream.cpp
    )
endif()

# The cameras (camera_feed), and VideoEncoder's AV1 track, encoded in hardware
# (Media Foundation, VA-API); where brovideo has no AV1 encoder, AV1 is refused
# and VP9 is the encoder.
target_link_libraries(bro_video PUBLIC brovideo)

# AAC, resampling, and the files of sound alone (WAV, FLAC, MP3, Ogg) that no
# media backend opens.
target_link_libraries(bro_video PRIVATE broaudio)
# Its dr_mp3 and dr_flac, packet by packet (packet_decoders).
target_include_directories(bro_video PRIVATE $<TARGET_PROPERTY:broaudio,SOURCE_DIR>/third_party/dr_libs)

# libvpx comes from bro's overlay port (cmake/vcpkg-ports/libvpx), built
# without /GL: upstream's /GL made every link that took vpx.lib a
# link-time-codegen link, never incremental and seconds longer on each C++
# rebuild.

# The smoke tests and tools below are bro's own and none is linked into bro.
# Gated on BRO_BUILD_TESTS so an embedding application does not build them.
if(BRO_BUILD_TESTS)
    # Smoke test: decode a WebM and dump what we saw.
    add_executable(bro_videoinspect tools/video_inspect.cpp)
    target_link_libraries(bro_videoinspect PRIVATE bro_video)

    # Smoke test: encode a synthetic gradient to WebM, decode it back, and
    # report frame counts / sizes / first-pixel sanity check.
    add_executable(bro_videoencodetest tools/video_encode_test.cpp)
    target_link_libraries(bro_videoencodetest PRIVATE bro_video)

    # Smoke test: the media backend registry — precedence, fallthrough when a
    # backend can't decode, and a non-WebM source reaching the pipeline. Uses
    # fake backends, since the built-in can't demonstrate any of that alone.
    add_executable(bro_mediabackendtest tools/media_backend_test.cpp)
    target_link_libraries(bro_mediabackendtest PRIVATE bro_video)

    # The MP4 reader against what ffprobe says of the same files.
    add_executable(bro_mp4_test tools/mp4_test.cpp)
    target_link_libraries(bro_mp4_test PRIVATE bro_video)
    target_compile_definitions(bro_mp4_test PRIVATE BRO_MP4_FIXTURES="${bro_SOURCE_DIR}/tests/video/mp4")

    # A stream of H.264 or H.265 with start codes, decoded in hardware to raw
    # I420: what to hold beside another decoder's, byte for byte.
    add_executable(bro_decodestream tools/decode_stream.cpp)
    target_link_libraries(bro_decodestream PRIVATE bro_video)

    # VP9 and AV1 by the GPU and by the CPU: the same pictures.
    add_executable(bro_hwdecodetest tools/hw_decode_test.cpp)
    target_link_libraries(bro_hwdecodetest PRIVATE bro_video)

    # Unit test: AudioSlavedClock vs FileClock timing accuracy, +200 ppm skew,
    # underruns, seeks & rate changes.
    add_executable(bro_mediaclocktest tools/media_clock_test.cpp)
    target_link_libraries(bro_mediaclocktest PRIVATE bro_video)
endif()

