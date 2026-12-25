add_library(bro_util STATIC log.cpp locale_data.cpp string_utils.cpp time.cpp interrupt.cpp asset_mounts.cpp asset_path.cpp object_url.cpp media_file.cpp remote_asset.cpp user_dirs.cpp model_dirs.cpp sha.cpp json_in.cpp exe_dir.cpp process_spawn.cpp storage_file.cpp crash_handler.cpp crash_reports.cpp main_loop_wake.cpp page_pump.cpp parallel.cpp boot_trace.cpp subresource_access.cpp resource_interceptor.cpp load_timing.cpp yuv_to_rgb.cpp)
target_include_directories(bro_util PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_util PUBLIC bromath::bromath)
find_package(Threads REQUIRED)
target_link_libraries(bro_util PUBLIC Threads::Threads)

# The crash handler symbolises its backtrace through DbgHelp.
if(WIN32)
    target_link_libraries(bro_util PUBLIC dbghelp)
else()
    # engineImagePath() asks the loader which file holds the engine (dladdr).
    target_link_libraries(bro_util PUBLIC ${CMAKE_DL_LIBS})
endif()

# The document loader fetches absolute-URL <script>/<link>/module sources.
# libcurl comes in with brokit; without it the cache still works and an
# uncached URL fails with a clear message instead of a mangled path.
if(TARGET libcurl_static)
    target_link_libraries(bro_util PRIVATE libcurl_static)
    target_compile_definitions(bro_util PRIVATE BRO_HAVE_CURL)
endif()

if(BRO_BUILD_TESTS)
    # Crash reports: which logs a launch keeps, and the send.
    add_executable(bro_crash_reports_test tests/test_crash_reports.cpp)
    target_link_libraries(bro_crash_reports_test PRIVATE bro_util)
    target_compile_features(bro_crash_reports_test PRIVATE cxx_std_20)
endif()
