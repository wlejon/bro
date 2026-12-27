# libbro: the engine as one shared library, and the executables that run it.
#
# libbro.so / libbro.dll / libbro.dylib holds all of bro: the static libraries
# under src/ and the siblings linked into them. bro, bro-headless, bro-server
# and every installed app's own executable (bro-app-stub, stamped per app;
# engine/app_exe.h) are a few lines each that call into it (bro_entry.h), so
# every bro process maps one copy of the engine's code. BUILDING.md, "The
# engine library", has the reasoning.
#
# What crosses the boundary:
#   * everywhere, bro_entry.h's C functions;
#   * on ELF and Mach-O, the whole C++ surface as well: the library is linked
#     from whole archives with default visibility, so an embedder that drives
#     the Engine from C++ (helm) links it like any shared library;
#   * on Windows, the C functions only. The engine's C++ surface (and the
#     siblings inside it) is never annotated for export: a DLL's export table
#     cannot hold it (65535 entries; the Linux library defines ~69k), and an annotated surface is a
#     maintenance burden for every header in eleven repositories. A Windows
#     embedder links the static libraries instead (docs/embedding.md).

# bro's windowed command line (runtime_mains.h: apps, app management, hooks for
# what a host mounts), as a static library too: an embedder that links the
# engine's static libraries runs apps through it (helm on Windows).
add_library(bro_windowed STATIC bro_main.cpp log_echo.cpp)
target_include_directories(bro_windowed BEFORE PRIVATE "${BRO_FENCE_NO_ENGINE_IMPL}")
target_include_directories(bro_windowed PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_windowed PUBLIC bro_engine bro_bronze_host bro_bronze_js bronze::runtime_shared)

add_library(libbro SHARED entry.cpp headless_main.cpp server_main.cpp app_exe_main.cpp)
set_target_properties(libbro PROPERTIES
    OUTPUT_NAME bro
    PREFIX lib
    IMPORT_PREFIX lib
    # Beside the executables, where bronze's runtime is staged too.
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    WINDOWS_EXPORT_ALL_SYMBOLS OFF)
target_compile_definitions(libbro PRIVATE BRO_RUNTIME_BUILD)
target_include_directories(libbro BEFORE PRIVATE "${BRO_FENCE_NO_ENGINE_IMPL}")
target_include_directories(libbro PUBLIC ${bro_SOURCE_DIR}/src)

# Windows: a running bro maps libbro and its executable, and the linker cannot
# overwrite a mapped file. Each link first moves the old one aside and sweeps
# the stale copies nothing runs any more (cmake/move_aside_running.cmake).
function(bro_move_aside_before_link target)
    if(WIN32)
        add_custom_command(TARGET ${target} PRE_LINK
            COMMAND "${CMAKE_COMMAND}" -DFILE=$<TARGET_FILE:${target}>
                    -P "${bro_SOURCE_DIR}/cmake/move_aside_running.cmake"
            VERBATIM)
    endif()
endfunction()
bro_move_aside_before_link(libbro)

# Every static library bro builds under src/ that the engine links. Linked
# normally (which brings each one's own dependencies) and, off Windows, also
# as whole archives so the library carries the full C++ surface rather than
# only what the entry points reach.
set(_bro_engine_archives
    bro_util bro_platform bro_bidi bro_render bro_dom bro_layout
    bro_canvas bro_webgl bro_webgpu bro_wgsl bro_wgsl_spirv bro_audio_inference bro_engine bro_bronze_host bro_bronze_js
    bro_windowed)
set(_bro_optional_core_archives
    bro_tile bro_tilecache brotable bro_terminal bro_a11y bro_compositor bro_dynamics bro_scene
    bro_video bro_eye bro_avif bro_pdf_read bro_pdf_write bro_pdf_edit bro_pdf_check
    bro_ocr
    bro_geo bro_linalg bro_cad bro_lottie broimage brodbus
    brotensor_core brotensor_api bromesh brass)
# With static packs brotensor's own interface whole-archives its backends (kept,
# as static embedders register them through it); naming them here as well would
# load each twice. With shared packs that interface is stripped below.
if(BRO_SHARED_PACKS OR WIN32)
    list(APPEND _bro_optional_core_archives brotensor_cpu brotensor_vulkan brotensor_cuda brotensor_metal)
endif()
# What a sidecar pack alone uses of broaudio (net: calls' playout).
if(BRO_SHARED_PACKS)
    list(APPEND _bro_optional_core_archives broaudio)
endif()
if(NOT BRO_SHARED_PACKS)
    list(APPEND _bro_optional_core_archives bro_net bro_steam brosoundml brolm)
endif()
foreach(_t IN LISTS _bro_optional_core_archives)
    if(TARGET ${_t})
        list(APPEND _bro_engine_archives ${_t})
    endif()
endforeach()
target_link_libraries(libbro PRIVATE ${_bro_engine_archives} brogameagent)
target_link_libraries(libbro PUBLIC bronze::runtime_shared)
if(BRO_SHARED_PACKS AND NOT WIN32 AND TARGET brotensor)
    # libbro whole-archives every brotensor_* backend archive above (-force_load
    # on Mach-O, --whole-archive on ELF); strip WHOLE_ARCHIVE from brotensor's
    # INTERFACE_LINK_LIBRARIES so libbro does not load each archive twice
    # (duplicate symbols on ld64) and sidecar packs (lm, soundml, vision,
    # diffusion) resolve brotensor::* from libbro instead of embedding duplicate
    # Allocator / VulkanInteropRegistrar copies.
    get_target_property(_bt_if_libs brotensor INTERFACE_LINK_LIBRARIES)
    if(_bt_if_libs)
        string(REGEX REPLACE "\\$<LINK_LIBRARY:WHOLE_ARCHIVE,(brotensor_[a-z0-9_]+)>" "\\1" _bt_if_libs "${_bt_if_libs}")
        set_target_properties(brotensor PROPERTIES INTERFACE_LINK_LIBRARIES "${_bt_if_libs}")
    endif()
endif()
if(WIN32)
    target_link_libraries(libbro PRIVATE ws2_32)
elseif(APPLE)
    foreach(_t IN LISTS _bro_engine_archives)
        target_link_options(libbro PRIVATE "LINKER:-force_load,$<TARGET_FILE:${_t}>")
    endforeach()
else()
    set(_bro_whole "")
    foreach(_t IN LISTS _bro_engine_archives)
        list(APPEND _bro_whole "$<TARGET_FILE:${_t}>")
    endforeach()
    # One option, so CMake neither splits nor de-duplicates the bracket.
    string(JOIN "," _bro_whole_csv ${_bro_whole})
    # Keep third-party static libraries private inside libbro.so so an embedder
    # linking system shared libraries (e.g. libavcodec -> libopus/libvpx/libdav1d
    # or OpenSSL libcrypto) never suffers ELF symbol interposition across ABI
    # versions, while bro and its ecosystem siblings stay exported.
    set(_bro_hidden_third_party_libs
        libopus.a libvpx.a libdav1d.a
        libssl.a libcrypto.a libcurl.a libsqlite3.a
        libbro_harfbuzz.a
        libminiz.a libllhttp.a liblibremidi.a
        libdraco.a libmeshoptimizer.a libosqpstatic.a
        libstb_image.a libbasisu_transcoder.a
        libpar_shapes.a libtinygltf.a libvhacd.a libxatlas.a libmanifold_lib.a libopenfbx.a)
    if(BRO_SHARED_PACKS AND TARGET brokit_runtime)
        # brokit_runtime hides all of libbrass.a via --exclude-libs so plain-C
        # brass_* coroutine/EH ABI symbols never interpose over
        # libbronze_runtime_shared.so. For libbro.so we instead hide plain-C
        # brass_* via a version script so sidecar libbro_ext_*.so packs can
        # resolve C++ brass::* from libbro.so instead of duplicating libbrass.a
        # (and its initial-exec STATIC_TLS block).
        get_target_property(_bk_link_opts brokit_runtime INTERFACE_LINK_OPTIONS)
        if(_bk_link_opts)
            list(FILTER _bk_link_opts EXCLUDE REGEX "exclude-libs.*brass")
            set_target_properties(brokit_runtime PROPERTIES INTERFACE_LINK_OPTIONS "${_bk_link_opts}")
        endif()
    endif()
    set(_bro_ver_file "${CMAKE_CURRENT_BINARY_DIR}/libbro_hide_brass_rt.ver")
    file(GENERATE OUTPUT "${_bro_ver_file}" CONTENT "{\n  global:\n    *;\n  local:\n    brass_*;\n};\n")
    set_property(TARGET libbro APPEND PROPERTY LINK_DEPENDS "${_bro_ver_file}")
    string(JOIN ":" _bro_exclude_libs ${_bro_hidden_third_party_libs})
    target_link_options(libbro PRIVATE
        "LINKER:--whole-archive,${_bro_whole_csv},--no-whole-archive"
        "LINKER:--exclude-libs=${_bro_exclude_libs}"
        "LINKER:--version-script,${_bro_ver_file}"
        # Calls inside the library bind inside it: no PLT hop for the
        # engine's own functions, and far fewer symbol lookups at load.
        "LINKER:-Bsymbolic-functions")
endif()
bro_bronze_stage_runtime(libbro)

# system/ (the menu bar, perf, settings, inspector and splash panels, the
# project manager) beside the library, as a package has it: bro run from any
# directory but the source root finds its panels in the build tree too. A
# mirror, remade whenever a file under system/ changes.
file(GLOB_RECURSE _bro_system_files CONFIGURE_DEPENDS "${bro_SOURCE_DIR}/system/*")
set(_bro_system_stamp "${CMAKE_CURRENT_BINARY_DIR}/system-$<CONFIG>.stamp")
add_custom_command(OUTPUT "${_bro_system_stamp}"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_FILE_DIR:libbro>/system"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${bro_SOURCE_DIR}/system" "$<TARGET_FILE_DIR:libbro>/system"
    COMMAND ${CMAKE_COMMAND} -E touch "${_bro_system_stamp}"
    DEPENDS ${_bro_system_files}
    COMMENT "Mirroring system/ beside libbro")
add_custom_target(bro_system_dir DEPENDS "${_bro_system_stamp}")
add_dependencies(libbro bro_system_dir)

# The executables and the library find libbro and bronze's runtime beside
# themselves, so a packaged copy runs from wherever it is unpacked (the build
# tree's absolute rpath stays for running in place).
if(APPLE)
    set(_bro_origin_rpath "@loader_path")
elseif(NOT WIN32)
    set(_bro_origin_rpath "$ORIGIN")
endif()
if(_bro_origin_rpath)
    set_property(TARGET libbro APPEND PROPERTY BUILD_RPATH "${_bro_origin_rpath}")
    set_property(TARGET libbro APPEND PROPERTY INSTALL_RPATH "${_bro_origin_rpath}")
endif()

# bro::libbro: the library plus the engine's headers and feature definitions,
# for an embedder in this build that drives the Engine from C++ (ELF and
# Mach-O; see above). COMPILE_ONLY carries the usage requirements of the
# static libraries without linking them a second time.
add_library(bro_runtime_usage INTERFACE)
target_link_libraries(bro_runtime_usage INTERFACE bro_engine bro_bronze_host bro_bronze_js)
add_library(bro_libbro INTERFACE)
target_link_libraries(bro_libbro INTERFACE libbro bronze::runtime_shared)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.27)
    target_link_libraries(bro_libbro INTERFACE "$<COMPILE_ONLY:bro_runtime_usage>")
else()
    # COMPILE_ONLY is 3.27's; before it, the same compile usage read off the
    # targets (these properties evaluate through their link interfaces).
    target_include_directories(bro_libbro INTERFACE
        "$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(bro_libbro INTERFACE
        "$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_COMPILE_DEFINITIONS>")
    target_compile_options(bro_libbro INTERFACE
        "$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_COMPILE_OPTIONS>")
endif()
add_library(bro::libbro ALIAS bro_libbro)

# Sidecar capability pack shared libraries (`libbro_ext_<pack>.{so,dylib}`):
# built right after libbro when BRO_SHARED_PACKS=ON so they link libbro cleanly
# and are discovered lazily from util::engineDir() at runtime.
if(BRO_SHARED_PACKS)
    include("${bro_SOURCE_DIR}/src/bronze_host/packs/packs.cmake")
endif()

# bro-config.cmake in the build tree: the same target for an embedder built
# OUTSIDE this tree (helm with -Dbro_DIR=<this build>), so it maps the very
# libbro.so the apps of this build map. Include directories and definitions
# are read off the engine's targets, transitively, at generate time, and
# written as bracket arguments: a definition may carry quotes
# (NAME="1.1.1").
set(_bro_cfg_dir "${CMAKE_BINARY_DIR}")
if(CMAKE_CONFIGURATION_TYPES)
    set(_bro_cfg_file "${_bro_cfg_dir}/bro-config-$<CONFIG>.cmake")
else()
    set(_bro_cfg_file "${_bro_cfg_dir}/bro-config-build.cmake")
endif()
set(_bro_export_bronze_cli "")
if(TARGET bronze)
    set(_bro_export_bronze_cli "if(NOT TARGET bronze)
    add_executable(bronze IMPORTED)
    set_target_properties(bronze PROPERTIES IMPORTED_LOCATION \"$<TARGET_FILE:bronze>\")
endif()
")
endif()
# bromux, the persistent-session server a terminal starts from beside its own
# executable (bromux's client.cpp): an embedder built outside this tree copies
# it beside its executables, as this build's are.
if(TARGET bromux_cli)
    string(APPEND _bro_export_bronze_cli "if(NOT TARGET bro::bromux)
    add_executable(bro::bromux IMPORTED)
    set_target_properties(bro::bromux PROPERTIES IMPORTED_LOCATION \"$<TARGET_FILE:bromux_cli>\")
endif()
")
endif()
set(_bro_brass_backend "OFF")
if(BRASS_HOST_BACKEND)
    set(_bro_brass_backend "ON")
endif()
set(_bro_vcpkg_installed "")
if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET
   AND EXISTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    set(_bro_vcpkg_installed "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
elseif(DEFINED VCPKG_TARGET_TRIPLET
       AND EXISTS "${CMAKE_BINARY_DIR}/vcpkg_installed/${VCPKG_TARGET_TRIPLET}")
    set(_bro_vcpkg_installed "${CMAKE_BINARY_DIR}/vcpkg_installed/${VCPKG_TARGET_TRIPLET}")
endif()
set(_bro_export_packs "")
if(TARGET brolm)
    if(BRO_SHARED_PACKS AND TARGET bro_ext_lm)
        string(APPEND _bro_export_packs "if(NOT TARGET bro::ext_lm)
    add_library(bro::ext_lm SHARED IMPORTED)
    set_target_properties(bro::ext_lm PROPERTIES
        IMPORTED_LOCATION \"$<TARGET_FILE:bro_ext_lm>\"
        IMPORTED_IMPLIB \"$<TARGET_LINKER_FILE:bro_ext_lm>\")
endif()
if(NOT TARGET brolm)
    add_library(brolm INTERFACE IMPORTED)
    set_target_properties(brolm PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${brolm_SOURCE_DIR}/include]==]
        INTERFACE_LINK_LIBRARIES \"bro::ext_lm;bro::libbro;brotensor::brotensor\")
endif()
")
    else()
        string(APPEND _bro_export_packs "if(NOT TARGET brolm)
    add_library(brolm INTERFACE IMPORTED)
    set_target_properties(brolm PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${brolm_SOURCE_DIR}/include]==]
        INTERFACE_LINK_LIBRARIES \"bro::libbro;brotensor::brotensor\")
endif()
")
    endif()
    string(APPEND _bro_export_packs "if(NOT TARGET brolm::brolm)
    add_library(brolm::brolm INTERFACE IMPORTED)
    set_target_properties(brolm::brolm PROPERTIES INTERFACE_LINK_LIBRARIES \"brolm\")
endif()
set(BRO_BROLM_SOURCE_DIR \"${brolm_SOURCE_DIR}\")
")
endif()
if(TARGET brosoundml)
    if(BRO_SHARED_PACKS AND TARGET bro_ext_soundml)
        string(APPEND _bro_export_packs "if(NOT TARGET bro::ext_soundml)
    add_library(bro::ext_soundml SHARED IMPORTED)
    set_target_properties(bro::ext_soundml PROPERTIES
        IMPORTED_LOCATION \"$<TARGET_FILE:bro_ext_soundml>\"
        IMPORTED_IMPLIB \"$<TARGET_LINKER_FILE:bro_ext_soundml>\")
endif()
if(NOT TARGET brosoundml)
    add_library(brosoundml INTERFACE IMPORTED)
    set_target_properties(brosoundml PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${brosoundml_SOURCE_DIR}/include]==]
        INTERFACE_LINK_LIBRARIES \"bro::ext_soundml;brolm::brolm;bro::libbro;brotensor::brotensor\")
endif()
")
    else()
        string(APPEND _bro_export_packs "if(NOT TARGET brosoundml)
    add_library(brosoundml INTERFACE IMPORTED)
    set_target_properties(brosoundml PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${brosoundml_SOURCE_DIR}/include]==]
        INTERFACE_LINK_LIBRARIES \"bro::libbro;brotensor::brotensor\")
endif()
")
    endif()
    string(APPEND _bro_export_packs "if(NOT TARGET brosoundml::brosoundml)
    add_library(brosoundml::brosoundml INTERFACE IMPORTED)
    set_target_properties(brosoundml::brosoundml PROPERTIES INTERFACE_LINK_LIBRARIES \"brosoundml\")
endif()
set(BRO_BROSOUNDML_SOURCE_DIR \"${brosoundml_SOURCE_DIR}\")
")
endif()
set(_bro_export_brodbus "")
if(TARGET brodbus)
    set(_bro_export_brodbus "if(NOT TARGET brodbus)
    add_library(brodbus INTERFACE IMPORTED)
    set_target_properties(brodbus PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${brodbus_SOURCE_DIR}/include]==]
        INTERFACE_LINK_LIBRARIES \"bro::libbro\")
endif()
if(NOT TARGET brodbus::brodbus)
    add_library(brodbus::brodbus INTERFACE IMPORTED)
    set_target_properties(brodbus::brodbus PROPERTIES INTERFACE_LINK_LIBRARIES \"brodbus\")
endif()
set(BRO_BRODBUS_SOURCE_DIR \"${brodbus_SOURCE_DIR}\")
")
endif()
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.27)
    set(_bro_cfg_inc "[==[$<REMOVE_DUPLICATES:$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_INCLUDE_DIRECTORIES>>]==]")
    set(_bro_cfg_def "[==[$<REMOVE_DUPLICATES:$<FILTER:$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_COMPILE_DEFINITIONS>,EXCLUDE,^VK_NO_PROTOTYPES(=1)?$>>]==]")
else()
    set(_bro_cfg_inc "[==[$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_INCLUDE_DIRECTORIES>]==]")
    set(_bro_cfg_def "[==[$<FILTER:$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_COMPILE_DEFINITIONS>,EXCLUDE,^VK_NO_PROTOTYPES(=1)?$>]==]")
endif()
set(_bro_cfg_content
"# Generated by bro (src/runtime/CMakeLists.txt): the engine library of the
# build tree at ${CMAKE_BINARY_DIR}.
if(NOT TARGET brass)
    add_library(brass INTERFACE IMPORTED)
    set_target_properties(brass PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[$<TARGET_PROPERTY:brass,INTERFACE_INCLUDE_DIRECTORIES>]==])
endif()
if(NOT TARGET bronze_runtime_shared)
    add_library(bronze_runtime_shared SHARED IMPORTED)
    set_target_properties(bronze_runtime_shared PROPERTIES
        IMPORTED_LOCATION \"$<TARGET_FILE:bronze_runtime_shared>\"
        IMPORTED_IMPLIB \"$<TARGET_LINKER_FILE:bronze_runtime_shared>\"
        INTERFACE_INCLUDE_DIRECTORIES [==[$<TARGET_PROPERTY:bronze_runtime_shared,INTERFACE_INCLUDE_DIRECTORIES>]==])
endif()
if(NOT TARGET bronze::runtime_shared)
    add_library(bronze::runtime_shared INTERFACE IMPORTED)
    set_target_properties(bronze::runtime_shared PROPERTIES
        INTERFACE_LINK_LIBRARIES \"bronze_runtime_shared\")
endif()
if(NOT TARGET bronze::embed)
    add_library(bronze::embed INTERFACE IMPORTED)
    set_target_properties(bronze::embed PROPERTIES
        INTERFACE_LINK_LIBRARIES \"bronze_runtime_shared\"
        INTERFACE_INCLUDE_DIRECTORIES [==[$<TARGET_PROPERTY:bronze_runtime_shared,INTERFACE_INCLUDE_DIRECTORIES>]==])
endif()
${_bro_export_bronze_cli}if(NOT TARGET bromath)
    add_library(bromath INTERFACE IMPORTED)
    set_target_properties(bromath PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${bromath_SOURCE_DIR}/include]==])
endif()
if(NOT TARGET bromath::bromath)
    add_library(bromath::bromath INTERFACE IMPORTED)
    set_target_properties(bromath::bromath PROPERTIES INTERFACE_LINK_LIBRARIES \"bromath\")
endif()
if(NOT TARGET bro::libbro)
    add_library(bro::libbro SHARED IMPORTED)
    set_target_properties(bro::libbro PROPERTIES
        IMPORTED_LOCATION \"$<TARGET_FILE:libbro>\"
        IMPORTED_IMPLIB \"$<TARGET_LINKER_FILE:libbro>\"
        INTERFACE_INCLUDE_DIRECTORIES ${_bro_cfg_inc}
        INTERFACE_COMPILE_DEFINITIONS ${_bro_cfg_def}
        INTERFACE_LINK_LIBRARIES \"$<TARGET_FILE:bronze_runtime_shared>\")
endif()
if(NOT TARGET broimage)
    add_library(broimage INTERFACE IMPORTED)
    set_target_properties(broimage PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${broimage_SOURCE_DIR}/include]==]
        INTERFACE_LINK_LIBRARIES \"bro::libbro\")
endif()
if(NOT TARGET broimage::broimage)
    add_library(broimage::broimage INTERFACE IMPORTED)
    set_target_properties(broimage::broimage PROPERTIES INTERFACE_LINK_LIBRARIES \"broimage\")
endif()
if(NOT TARGET bro_video)
    add_library(bro_video INTERFACE IMPORTED)
    set_target_properties(bro_video PROPERTIES INTERFACE_LINK_LIBRARIES \"bro::libbro\")
endif()
if(NOT TARGET brotensor)
    add_library(brotensor INTERFACE IMPORTED)
    set_target_properties(brotensor PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES [==[${brotensor_SOURCE_DIR}/include]==]
        INTERFACE_LINK_LIBRARIES \"bro::libbro\")
endif()
if(NOT TARGET brotensor::brotensor)
    add_library(brotensor::brotensor INTERFACE IMPORTED)
    set_target_properties(brotensor::brotensor PROPERTIES INTERFACE_LINK_LIBRARIES \"brotensor\")
endif()
${_bro_export_packs}${_bro_export_brodbus}set(BRO_SOURCE_DIR \"${bro_SOURCE_DIR}\")
set(BRO_BINARY_DIR \"${CMAKE_BINARY_DIR}\")
set(BRO_RUNTIME_DIR \"$<TARGET_FILE_DIR:libbro>\")
set(BRO_VERSION \"${PROJECT_VERSION}\")
set(BRO_BRASS_HOST_BACKEND ${_bro_brass_backend})
set(BRO_ENABLED_PACKS \"${BRO_ENABLED_PACKS}\")
set(BRO_SHARED_PACKS ${BRO_SHARED_PACKS})
set(BRO_BRONZE_SOURCE_DIR \"${bronze_SOURCE_DIR}\")
set(BRO_BRASS_SOURCE_DIR \"${BRASS_ROOT}\")
set(BRO_BROMATH_SOURCE_DIR \"${bromath_SOURCE_DIR}\")
set(BRO_BROIMAGE_SOURCE_DIR \"${broimage_SOURCE_DIR}\")
set(BRO_BROTENSOR_SOURCE_DIR \"${brotensor_SOURCE_DIR}\")
set(BRO_VCPKG_INSTALLED_DIR \"${_bro_vcpkg_installed}\")")
file(GENERATE OUTPUT "${_bro_cfg_file}" CONTENT "${_bro_cfg_content}" TARGET libbro)
if(CMAKE_CONFIGURATION_TYPES)
    file(WRITE "${_bro_cfg_dir}/bro-config.cmake"
"# Generated by bro: picks the configuration the embedder builds (BRO_CONFIG,
# default Release).
if(NOT DEFINED BRO_CONFIG)
    set(BRO_CONFIG Release)
endif()
include(\"\${CMAKE_CURRENT_LIST_DIR}/bro-config-\${BRO_CONFIG}.cmake\")
")
else()
    file(WRITE "${_bro_cfg_dir}/bro-config.cmake"
"# Generated by bro.
include(\"\${CMAKE_CURRENT_LIST_DIR}/bro-config-build.cmake\")
")
endif()

# ---- the executables ------------------------------------------------------------

if(BRO_BUILD_EXECUTABLES)
    function(bro_add_runtime_exe name entry)
        add_executable(${name} ${ARGN} exe_main.cpp)
        target_compile_definitions(${name} PRIVATE BRO_EXE_ENTRY=${entry} BRO_RUNTIME_SHARED)
        target_link_libraries(${name} PRIVATE libbro)
        target_include_directories(${name} PRIVATE ${bro_SOURCE_DIR}/src)
        bro_move_aside_before_link(${name})
        bro_bronze_stage_runtime(${name})
        if(_bro_origin_rpath)
            set_property(TARGET ${name} APPEND PROPERTY BUILD_RPATH "${_bro_origin_rpath}")
            set_property(TARGET ${name} APPEND PROPERTY INSTALL_RPATH "${_bro_origin_rpath}")
        endif()
        if(MSVC)
            # The main thread's stack is the executable's to declare: 8 MB.
            target_link_options(${name} PRIVATE /STACK:8388608)
            # Common-Controls v6 and the Windows 10/11 compatibility section.
            target_sources(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bro.manifest)
        endif()
    endfunction()

    # WIN32 = /SUBSYSTEM:WINDOWS: no console window on double-click (the
    # engine borrows the parent's console when started from one).
    bro_add_runtime_exe(bro bro_run_windowed WIN32)
    bro_add_runtime_exe(bro-headless bro_run_headless)
    bro_add_runtime_exe(bro-server bro_run_server)
    if(MSVC)
        # GUI subsystem but keep int main() as the entry point.
        target_link_options(bro PRIVATE /ENTRY:mainCRTStartup)
    endif()

    # bro-app-stub: the template every installed app's executable is copied
    # from (app_stub.cpp). It links nothing of bro's: it loads libbro at run
    # time from the path stamped into it.
    add_executable(bro-app-stub WIN32 app_stub.cpp)
    target_include_directories(bro-app-stub PRIVATE ${bro_SOURCE_DIR}/src)
    target_link_libraries(bro-app-stub PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(bro-app-stub libbro)
    if(MSVC)
        target_link_options(bro-app-stub PRIVATE /STACK:8388608 /ENTRY:mainCRTStartup)
        target_sources(bro-app-stub PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bro.manifest)
    endif()

    # bro-launcher: what a person starts of an app that updates itself; it
    # picks the version to run (update_launcher.cpp). It links nothing of
    # bro's, and its runtime is its own: it lies outside every version's DLLs.
    if(WIN32)
        add_executable(bro-launcher WIN32 update_launcher.cpp)
        target_include_directories(bro-launcher PRIVATE ${bro_SOURCE_DIR}/src)
        target_compile_features(bro-launcher PRIVATE cxx_std_20)
        set_property(TARGET bro-launcher PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_link_libraries(bro-launcher PRIVATE shell32 user32)
        add_dependencies(bro-launcher libbro)
        if(MSVC)
            target_sources(bro-launcher PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bro.manifest)
        endif()
    endif()
endif()

if(BRO_BUILD_TESTS)
    # Engines one after another on one thread, without a GPU and with one. Built over the
    # engine's static libraries, as an embedder's own program is.
    add_executable(bro_two_engines_test ${bro_SOURCE_DIR}/tests/unit/test_two_engines.cpp)
    add_executable(bro_engines_with_gpu_test ${bro_SOURCE_DIR}/tests/unit/test_engines_with_gpu.cpp)
    foreach(test bro_two_engines_test bro_engines_with_gpu_test)
        target_link_libraries(${test} PRIVATE bro_runtime_usage bronze::runtime_shared)
        target_compile_features(${test} PRIVATE cxx_std_20)
    endforeach()
    # brotensor's archives call each other. Its own interface has each linked
    # whole, which is taken off above when libbro holds them; ELF linkers go
    # over an archive once, so here they are gone over until nothing is missing.
    if(BRO_SHARED_PACKS AND NOT WIN32 AND NOT APPLE)
        set(_brotensor_parts)
        foreach(part brotensor_core brotensor_cpu brotensor_vulkan brotensor_cuda)
            if(TARGET ${part})
                list(APPEND _brotensor_parts ${part})
            endif()
        endforeach()
        list(JOIN _brotensor_parts "," _brotensor_parts)
        foreach(test bro_two_engines_test bro_engines_with_gpu_test)
            target_link_libraries(${test} PRIVATE "$<LINK_GROUP:RESCAN,${_brotensor_parts}>")
        endforeach()
    endif()
endif()
