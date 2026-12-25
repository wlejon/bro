# Modular runtime capability packs (`bro_ext_<pack>`).
#
# Included in one of two places depending on BRO_SHARED_PACKS:
#   - BRO_SHARED_PACKS=OFF (Windows and static embedders): included from
#     src/bronze_host/CMakeLists.txt; builds STATIC libraries linked into
#     bro_bronze_host with -DBRO_STATIC_PACK_<UPPER>=1.
#   - BRO_SHARED_PACKS=ON (Linux/macOS shared libbro): included from
#     src/runtime/CMakeLists.txt right after libbro; builds lazy-loaded SHARED
#     sidecar libraries (libbro_ext_<pack>.so / .dylib) beside libbro.

set(_bro_pack_root "${bro_SOURCE_DIR}/src/bronze_host")
set(_bro_built_shared_packs "")

function(bro_define_pack pack)
    cmake_parse_arguments(P "" "UPPER" "SOURCES;LIBS;SHARED_DEPS;WHOLE_LIBS;EXCLUDE_LIBS;WIN_LIBS" ${ARGN})
    if(NOT "${pack}" IN_LIST BRO_ENABLED_PACKS)
        return()
    endif()

    set(_target "bro_ext_${pack}")
    if(BRO_SHARED_PACKS)
        add_library(${_target} SHARED ${P_SOURCES})
        set_target_properties(${_target} PROPERTIES
            OUTPUT_NAME "bro_ext_${pack}"
            PREFIX "lib"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
            ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
        )
        target_compile_definitions(${_target} PRIVATE BRO_PACK_SHARED=1 BRONZE_EMBED_SHARED)
        target_include_directories(${_target} BEFORE PRIVATE "${BRO_FENCE_NO_ENGINE_IMPL}")
        target_include_directories(${_target} PRIVATE
            "${bro_SOURCE_DIR}/src"
            "${_bro_pack_root}"
            $<$<TARGET_EXISTS:tinygltf>:$<TARGET_PROPERTY:tinygltf,INTERFACE_INCLUDE_DIRECTORIES>>
        )
        target_link_libraries(${_target} PRIVATE
            libbro
            bronze::runtime_shared
            ${P_SHARED_DEPS}
            ${P_LIBS}
        )
        if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.27)
            target_link_libraries(${_target} PRIVATE "$<COMPILE_ONLY:bro_runtime_usage>")
        else()
            # No COMPILE_ONLY before 3.27 (the minimum is 3.24): the engine's
            # headers and definitions read off its targets, as bro-config does,
            # or a pack's sources miss htmlayout's css/cascade.h and the rest.
            target_include_directories(${_target} BEFORE PRIVATE "${BRO_FENCE_NO_ENGINE_IMPL}")
        target_include_directories(${_target} PRIVATE
                "$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_INCLUDE_DIRECTORIES>")
            target_compile_definitions(${_target} PRIVATE
                "$<TARGET_PROPERTY:bro_runtime_usage,INTERFACE_COMPILE_DEFINITIONS>")
        endif()
        if(APPLE)
            set(_rpath "@loader_path")
            foreach(_w IN LISTS P_WHOLE_LIBS)
                if(TARGET ${_w})
                    target_link_options(${_target} PRIVATE "LINKER:-force_load,$<TARGET_FILE:${_w}>")
                endif()
            endforeach()
        else()
            set(_rpath "$ORIGIN")
            if(P_WHOLE_LIBS)
                set(_wfiles "")
                foreach(_w IN LISTS P_WHOLE_LIBS)
                    if(TARGET ${_w})
                        list(APPEND _wfiles "$<TARGET_FILE:${_w}>")
                    endif()
                endforeach()
                if(_wfiles)
                    string(JOIN "," _wcsv ${_wfiles})
                    target_link_options(${_target} PRIVATE "LINKER:--whole-archive,${_wcsv},--no-whole-archive")
                endif()
            endif()
            if(P_EXCLUDE_LIBS)
                string(JOIN ":" _excsv ${P_EXCLUDE_LIBS})
                target_link_options(${_target} PRIVATE "LINKER:--exclude-libs=${_excsv}")
            endif()
            # What is missing is missing here, not when an app first needs the pack.
            target_link_options(${_target} PRIVATE "LINKER:-Bsymbolic-functions")
            # clang's sanitizer runtime is the executable's, and undefined here.
            if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR BRO_SANITIZE STREQUAL "OFF")
                target_link_options(${_target} PRIVATE "LINKER:--no-undefined")
            endif()
        endif()
        set_property(TARGET ${_target} APPEND PROPERTY BUILD_RPATH "${_rpath}")
        set_property(TARGET ${_target} APPEND PROPERTY INSTALL_RPATH "${_rpath}")

        list(APPEND _bro_built_shared_packs ${_target})
        set(_bro_built_shared_packs "${_bro_built_shared_packs}" PARENT_SCOPE)
    else()
        add_library(${_target} STATIC ${P_SOURCES})
        target_include_directories(${_target} BEFORE PRIVATE "${BRO_FENCE_NO_ENGINE_IMPL}")
        target_include_directories(${_target} PRIVATE
            "${bro_SOURCE_DIR}/src"
            "${_bro_pack_root}"
            $<$<TARGET_EXISTS:tinygltf>:$<TARGET_PROPERTY:tinygltf,INTERFACE_INCLUDE_DIRECTORIES>>
        )
        target_link_libraries(${_target} PUBLIC ${P_LIBS})
        # (brotensor_core: host_worker_msg.h carries tensors between threads.)
        target_link_libraries(${_target} PRIVATE bro_engine bronze::runtime_shared brokit_api brotensor_core Vulkan::Vulkan)
        if(WIN32 AND P_WIN_LIBS)
            target_link_libraries(${_target} PRIVATE ${P_WIN_LIBS})
        endif()
        target_link_libraries(bro_bronze_host PUBLIC ${_target})
        target_compile_definitions(bro_bronze_host PRIVATE "BRO_STATIC_PACK_${P_UPPER}=1")
    endif()
endfunction()

bro_define_pack(flora
    UPPER FLORA
    SOURCES "${_bro_pack_root}/packs/pack_flora.cpp"
    LIBS broflora broflora_api
)

bro_define_pack(lm
    UPPER LM
    SOURCES "${_bro_pack_root}/packs/pack_lm.cpp"
    LIBS brolm brolm_api
    WHOLE_LIBS brolm
)

bro_define_pack(soundml
    UPPER SOUNDML
    SOURCES "${_bro_pack_root}/packs/pack_soundml.cpp"
    LIBS brosoundml brosoundml_api
    SHARED_DEPS bro_ext_lm
    WHOLE_LIBS brosoundml
)

bro_define_pack(vision
    UPPER VISION
    SOURCES
        "${_bro_pack_root}/packs/pack_vision.cpp"
        "${_bro_pack_root}/host_vision_jobs.cpp"
        "${_bro_pack_root}/host_vision_ops.cpp"
        "${_bro_pack_root}/host_vision_sam.cpp"
        "${_bro_pack_root}/host_vision_sam2.cpp"
        "${_bro_pack_root}/host_vision_generative.cpp"
        "${_bro_pack_root}/host_vision_annotators.cpp"
    LIBS brovisionml brovisionml_api bro_bronze_js_vision
)

bro_define_pack(diffusion
    UPPER DIFFUSION
    SOURCES
        "${_bro_pack_root}/packs/pack_diffusion.cpp"
        "${_bro_pack_root}/native_motion.cpp"
    LIBS brodiffusion brodiffusion_api
    SHARED_DEPS bro_ext_lm bro_ext_vision
)

bro_define_pack(net
    UPPER NET
    SOURCES
        "${_bro_pack_root}/packs/pack_net.cpp"
        "${_bro_pack_root}/native_net.cpp"
        "${_bro_pack_root}/host_steam.cpp"
        "${_bro_pack_root}/host_rtc.cpp"
        "${_bro_pack_root}/host_rtc_receive.cpp"
        "${_bro_pack_root}/host_rtc_send.cpp"
        "${_bro_pack_root}/host_rtc_transform.cpp"
    LIBS bro_net bro_steam bro_bronze_js_net
    EXCLUDE_LIBS
        libssl.a libcrypto.a
)

if(NOT APPLE)
    bro_define_pack(remote
        UPPER REMOTE
        SOURCES
            "${_bro_pack_root}/packs/pack_remote.cpp"
            "${_bro_pack_root}/host_remote.cpp"
            "${_bro_pack_root}/host_remote_view.cpp"
        LIBS broremote broremote_api
        WIN_LIBS d3d11 dxgi
    )
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    bro_define_pack(wl
        UPPER WL
        SOURCES "${_bro_pack_root}/packs/pack_wl.cpp"
        LIBS browl browl_api
    )
endif()

if(BRO_SHARED_PACKS)
    set(BRO_SHARED_PACK_TARGETS "${_bro_built_shared_packs}" CACHE INTERNAL "Built sidecar pack shared targets")
    if(NOT TARGET bro_pack_sidecars)
        add_custom_target(bro_pack_sidecars ALL)
    endif()
    if(_bro_built_shared_packs)
        add_dependencies(bro_pack_sidecars ${_bro_built_shared_packs})
    endif()
else()
    set(BRO_SHARED_PACK_TARGETS "" CACHE INTERNAL "Built sidecar pack shared targets")
endif()
