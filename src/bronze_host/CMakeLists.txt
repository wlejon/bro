# bronze host layer — always configured (bronze is the JS runtime for bro).

# bronze and brass are already targets here: third_party/CMakeLists.txt adds
# both (the ../bronze and ../brass working trees, or their mains) before any sibling, whose bronze bindings link the same runtime, and
# reports which tree each came from.

# One name for "build the compiler", on every generator. `--target bronze`
# works under Ninja and Make and CANNOT work under Visual Studio: the targets
# of an EXCLUDE_FROM_ALL subdirectory are left out of the .sln entirely, and
# MSBuild then reports the honest but unhelpful "Project file does not exist:
# bronze.vcxproj". A target declared HERE is in the solution, and naming
# bronze as its dependency is what pulls bronze.vcxproj in with it — the same
# mechanism that already puts bronze_runtime_shared there, via bro_bronze_host.
if(TARGET bronze AND NOT TARGET bronze-cli)
    add_custom_target(bronze-cli COMMENT "bronze compiler")
    add_dependencies(bronze-cli bronze)
endif()

# --- The binding library ---
# bro's own bronze-compiled JavaScript is NOT in it: that is bro_bronze_js,
# defined below the library, because one of the compiled modules is built
# against a manifest a tool linking THIS library prints.
set(BRO_BRONZE_HOST_SOURCES
    webgl_constants.cpp
    webgl_state.cpp
    webgl_buffers.cpp
    webgl_shaders.cpp
    webgl_textures.cpp
    webgl_framebuffers.cpp
    webgl_queries.cpp
    webgl_transform_feedback.cpp
    webgl_context.cpp
    webgl1.cpp
    webgpu_canvas.cpp
    webgpu_compile.cpp
    webgpu_convert.cpp
    webgpu_descriptors.cpp
    webgpu_device.cpp
    webgpu_encoders.cpp
    webgpu_external.cpp
    webgpu_queue.cpp
    webgpu_resources.cpp
    host_profile.cpp
    host_telemetry.cpp
    app_aot.cpp
    code_cache_build.cpp
    host_context.cpp
    host_runtime_bridge.cpp
    dom_globals.cpp
    dom_window.cpp
    dom_globals_webgl.cpp
    host_gc.cpp
    dom_canvas.cpp
    dom_document.cpp
    host_canvas2d.cpp
    host_canvas2d_font.cpp
    host_canvas2d_paths.cpp
    host_canvas2d_pixels.cpp
    host_canvas2d_element.cpp
    host_canvas2d_settings.cpp
    host_canvas_wide.cpp
    host_canvas2d_matrix.cpp
    host_canvas_gradient.cpp
    host_canvas_pattern.cpp
    host_canvas_source.cpp
    host_canvas_path2d.cpp
    dom_storage.cpp
    dom_gamepad.cpp
    host_element.cpp
    host_element_mutate.cpp
    host_element_style.cpp
    host_element_dataset.cpp
    host_element_forms.cpp
    host_element_validity.cpp
    host_element_geometry.cpp
    host_element_image.cpp
    host_element_interaction.cpp
    host_html_interfaces.cpp
    host_iframe.cpp
    host_global_proto.cpp
    host_template.cpp
    host_dialog.cpp
    host_fullscreen.cpp
    host_matchmedia.cpp
    host_node.cpp
    host_node_insert.cpp
    host_node_query.cpp
    host_character_data.cpp
    host_named_access.cpp
    host_move_before.cpp
    host_node_registry.cpp
    host_node_sweep.cpp
    host_node_sweep_groups.cpp
    host_shadow_dom.cpp
    host_document_or_shadow.cpp
    host_range.cpp
    host_selection.cpp
    host_events.cpp
    host_event_handlers.cpp
    host_location.cpp
    host_history.cpp
    host_fragment.cpp
    host_inserted_scripts.cpp
    host_global_kinds.cpp
    host_list_iteration.cpp
    host_list_proxy.cpp
    host_dom_lists.cpp
    host_element_attrs_ns.cpp
    host_qualified_name.cpp
    host_font_face_set.cpp
    host_dom_events.cpp
    host_dom_events_object.cpp
    host_dom_events_types.cpp
    host_event_classes.cpp
    host_error_events.cpp
    host_rejection_events.cpp
    host_timers.cpp
    host_image.cpp
    host_platform.cpp
    host_parser.cpp
    host_proxy.cpp
    host_anchor_download.cpp
    host_access.cpp
    host_file_path.cpp
    host_file_system.cpp
    host_file_system_paths.cpp
    host_devices.cpp
    host_event_spec.cpp
    host_navigator.cpp
    host_performance.cpp
    host_css_namespace.cpp
    host_css_register.cpp
    host_css_units.cpp
    host_intl.cpp
    host_intl_date.cpp
    intl_names.cpp
    host_keyframes.cpp
    host_web_animations.cpp
    host_web_animations_effect.cpp
    host_scroll_timelines.cpp
    host_brokit.cpp
    host_headless.cpp
    host_headless_input.cpp
    host_headless_frame.cpp
    host_headless_inspect.cpp
    host_headless_scene.cpp
    host_control.cpp
    host_control_ctl.cpp
    host_control_loop.cpp
    host_script_log.cpp
    host_repeatable.cpp
    host_popover.cpp
    host_toggle_events.cpp
    host_focus_delegate.cpp
    host_attr_elements.cpp
    host_offscreen_canvas.cpp
    host_offscreen_webgl.cpp
    host_input_numbers.cpp
    host_headless_test_hooks.cpp
    host_mem_probe.cpp
    host_touch.cpp
    eval.cpp
    eval_jit.cpp
    eval_js_scan.cpp
    eval_reads.cpp
    script_pump.cpp
    host_custom_element_registry.cpp
    host_custom_element_reactions.cpp
    host_imagebitmap.cpp
    bitmap_shape.cpp
    host_worker_msg.cpp
    host_worker_msg_read.cpp
    host_worker.cpp
    host_worker_thread.cpp
    host_worker_scope.cpp
    host_worker_role.cpp
    host_realm_link.cpp
    host_message_ports.cpp
    host_web_locks.cpp
    host_broadcast_channel.cpp
    host_cookies.cpp
    host_permission_status.cpp
    host_presence.cpp
    host_app_badge.cpp
    host_element_internals.cpp
    host_scheduler.cpp
    host_sanitizer.cpp
    host_close_watcher.cpp
    host_navigation.cpp
    host_performance_entries.cpp
    host_speech_synthesis.cpp
    host_form_controls.cpp
    host_indexed_elements.cpp
    host_select_options.cpp
    host_selected_content.cpp
    host_text_selection.cpp
    host_validity_state.cpp
    host_form_element.cpp
    host_form_submission.cpp
    host_trusted_types.cpp
    host_cache_storage.cpp
    host_shared_worker.cpp
    host_service_worker.cpp
    host_service_worker_broker.cpp
    host_service_worker_events.cpp
    host_service_worker_scope.cpp
    host_audio_worklet.cpp
    host_window_open.cpp
    host_window_message.cpp
    host_screen_capture.cpp
    host_window_capture.cpp
    host_compartment.cpp
    host_global_sync.cpp
    host_membrane.cpp
    host_appview.cpp
    host_observer_hooks.cpp
    host_cssom_hooks.cpp
    host_cssom_values.cpp
    host_dom_extras.cpp
    host_traversal.cpp
    host_view_transition.cpp
    host_geometry_hooks.cpp
    host_svg_dom_hooks.cpp
    host_svg_export.cpp
    host_svg_interfaces.cpp
    host_document_node.cpp
    host_document_members.cpp
    host_document_write.cpp
    host_url_reflect.cpp
    host_reflect.cpp
    host_inner_text.cpp
    host_html_globals.cpp
    host_table_elements.cpp
    host_js_modules.cpp
    host_module_groups.cpp
    host_app.cpp
    host_app_instance.cpp
    host_app_update.cpp
    host_app_login.cpp
    host_notification.cpp
    host_media_session.cpp
    host_video_picture.cpp
    host_bro_root.cpp
    host_permissions.cpp
    host_confine.cpp
    host_permission_prompts.cpp
    host_extensions.cpp
    packs/core_media.cpp
    packs/core_compute.cpp
    packs/core_world.cpp
    packs/core_desktop.cpp
    native_time.cpp
    native_paths.cpp
    native_models.cpp
    model_fetch.cpp
    native_cas.cpp
    native_zip.cpp
    native_office.cpp
    native_sheet_book.cpp
    native_sheet_edit.cpp
    ${bro_SOURCE_DIR}/src/office/sheet_edit.cpp
    ${bro_SOURCE_DIR}/src/office/sheet_ask.cpp
    ${bro_SOURCE_DIR}/src/office/archive_io.cpp
    ${bro_SOURCE_DIR}/src/office/archive_zip.cpp
    ${bro_SOURCE_DIR}/src/office/archive_tar.cpp
    ${bro_SOURCE_DIR}/src/office/xml.cpp
    ${bro_SOURCE_DIR}/src/office/sheet_book.cpp
    ${bro_SOURCE_DIR}/src/office/sheet_parts.cpp
    ${bro_SOURCE_DIR}/src/office/number_format.cpp
    ${bro_SOURCE_DIR}/src/office/formula.cpp
    ${bro_SOURCE_DIR}/src/office/calc_engine.cpp
    ${bro_SOURCE_DIR}/src/office/calc_eval.cpp
    ${bro_SOURCE_DIR}/src/office/calc_audit.cpp
    ${bro_SOURCE_DIR}/src/office/calc_distributions.cpp
    ${bro_SOURCE_DIR}/src/office/calc_statistics.cpp
    ${bro_SOURCE_DIR}/src/office/calc_engineering.cpp
    ${bro_SOURCE_DIR}/src/office/calc_math.cpp
    ${bro_SOURCE_DIR}/src/office/calc_bonds.cpp
    ${bro_SOURCE_DIR}/src/office/calc_arrays.cpp
    ${bro_SOURCE_DIR}/src/office/calc_group.cpp
    ${bro_SOURCE_DIR}/src/office/calc_odd.cpp
    ${bro_SOURCE_DIR}/src/office/formula_functions.cpp
    ${bro_SOURCE_DIR}/src/office/formula_scalar.cpp
    ${bro_SOURCE_DIR}/src/office/formula_finance.cpp
    ${bro_SOURCE_DIR}/src/office/formula_text.cpp
    ${bro_SOURCE_DIR}/src/office/formula_lookup.cpp
    native_geo.cpp
    native_geo_ops.cpp
    native_geo_draw.cpp
    ${bro_SOURCE_DIR}/src/geo/bind/native_geo_raster.cpp
    ${bro_SOURCE_DIR}/src/geo/bind/native_geo_net.cpp
    ${bro_SOURCE_DIR}/src/geo/bind/native_geo_map.cpp
    ${bro_SOURCE_DIR}/src/geo/bind/native_geo_mesh.cpp
    native_linalg.cpp
    native_cad.cpp
    native_cad_make.cpp
    native_cad_files.cpp
    native_lottie.cpp
    native_camera.cpp
    native_broadcast.cpp
    native_window.cpp
    native_window_desktop.cpp
    native_settings.cpp
    native_video_output.cpp
    native_dunder_bro.cpp
    native_profiler.cpp
    profile_analyze.cpp
    profile_capture.cpp
    profile_command.cpp
    heap_command.cpp
    profile_compare.cpp
    profile_json.cpp
    profile_text.cpp
    profile_trace.cpp
    slow_run.cpp
    unread_options.cpp
    native_server.cpp
    host_scene_agent.cpp
    host_math_classes.cpp
    host_math_funcs.cpp
    host_math_dot_rows.cpp
    host_gpu.cpp
    host_solve.cpp
    host_solve_opts.cpp
    host_solve_session.cpp
    host_solve_layout.cpp
    host_solve_rewrite.cpp
    host_solve_async.cpp
    host_text.cpp
    host_eye.cpp
    host_eye_marshal.cpp
    host_eye_taste.cpp
    host_eye_creative.cpp
    host_eye_structure.cpp
    host_eye_lookdev.cpp
    host_eye_diagnose.cpp host_eye_why.cpp host_eye_watch.cpp host_eye_style.cpp
    host_eye_marks.cpp
    host_eye_world.cpp
    host_eye_gait.cpp
    host_verify.cpp
    host_verify_audit.cpp
    host_verify_audio_audit.cpp
    host_verify_bundle.cpp
    host_verify_formal.cpp
    host_verify_formal_ext.cpp
    host_verify_kernel.cpp
    host_verify_framegraph.cpp
    host_verify_layout.cpp
    host_verify_layout_cegis.cpp
    host_verify_layout_tree.cpp
    host_verify_layout_content.cpp
    host_verify_layout_model.cpp
    host_verify_layout_checks.cpp
    host_verify_input.cpp
    host_verify_explore.cpp
    host_menu.cpp
    host_video.cpp
    host_video_frame.cpp
    video_frame_init.cpp
    host_media_hooks.cpp
    host_media_capture.cpp
    host_media_play.cpp
    host_media_source.cpp
    host_media_devices.cpp
    host_text_tracks.cpp
    host_media_controls.cpp
    host_element_video.cpp
    host_element_terminal.cpp
    host_element_terminal_view.cpp
    host_media.cpp
    host_table_tensor.cpp
    host_table_ecs.cpp
    host_ocr.cpp
    host_image_encode.cpp
    host_pdf_article.cpp
    host_pdf_edit.cpp
    host_pdf_read.cpp
    host_printing.cpp
    native_pdf_check.cpp
    native_pdf_pages.cpp
    native_pdf_print.cpp
    native_audio.cpp
    native_audio_world.cpp
    native_audio_captions.cpp
    native_locale.cpp
    native_spelling.cpp
    native_dunder_privacy.cpp
    native_dunder_power.cpp
    native_audio_gpu.cpp
    native_audio_acoustics.cpp
    native_audio_output.cpp
    native_dynamics.cpp
    native_dynamics_bodies.cpp
    native_dynamics_bridges.cpp
    native_dynamics_colliders.cpp
    native_dynamics_thin.cpp
    native_dynamics_water.cpp
    native_dynamics_contacts.cpp
    native_dynamics_voxels.cpp
    native_dynamics_splats.cpp
    native_dynamics_table.cpp
    native_dynamics_frames.cpp
    native_dynamics_field_sources.cpp
    native_dynamics_field_queries.cpp
    native_dynamics_scale.cpp
    native_dynamics_struct.cpp
    native_scene_nodes.cpp
    native_scene_lights.cpp
    native_scene_shaders.cpp
    native_scene_shader_args.cpp
    native_scene_lods.cpp
    native_scene_extras.cpp
    native_scene_extras_ops.cpp
    native_scene_option_names.cpp
    native_scene_attach.cpp
    native_scene_core.cpp
    native_scene_lighting.cpp
    native_scene_camera.cpp
    native_scene_env.cpp
    native_scene_pick.cpp
    native_scene_raycast.cpp
    native_scene_capture.cpp
    native_scene_factories.cpp
    native_scene_factories_fx.cpp
    native_scene_particles.cpp
    native_scene_terrain.cpp
    native_scene_tile.cpp
    native_scene_tile_ops.cpp
    native_scene_tile_objects.cpp
    native_scene_anim.cpp
    native_scene_clip.cpp
    native_scene_gizmo.cpp
    native_scene_sdf.cpp
    native_scene_node_anim.cpp
    native_creature.cpp
    native_creature_body.cpp
    native_creature_def.cpp
    native_creature_gait_opt.cpp
    host_kernel_gpu.cpp
    host_building.cpp
    host_kernel_es_loader.cpp
    host_tiles.cpp
    host_tiles_ops.cpp
    host_kernel_tensor.cpp
    host_kernel_tensor_dispatch.cpp
    host_shared_tensor.cpp
    host_diff_tape.cpp
    host_diff_tape_kernel.cpp
    host_diff_tape_nn.cpp
    host_diff_tape_ops.cpp
    host_diff_tape_advanced.cpp
    host_diff_tape_compile.cpp
    host_diff_tape_compile_exec.cpp
    host_diff_tape_raster.cpp
    host_diff_tape_pathtrace.cpp
    host_diff_tape_physics.cpp
    host_diff_tape_critics.cpp
    host_diff_tape_vector_layout.cpp
    host_diff_tape_scene.cpp
    host_diff_tape_scene_ext.cpp
    host_diff_tape_splat_fit.cpp
    host_diff_tape_dynamics.cpp
    host_diff_tape_dom.cpp
    host_diff_tape_synth.cpp
    host_diff_tape_spatial_audio.cpp
    host_diff_tape_skin.cpp
    host_diff_tape_fk.cpp
    host_diff_tape_lora.cpp
    native_ad.cpp
    native_prob.cpp
    native_prob_control.cpp
    native_prob_world_mpc.cpp
    native_prob_shac.cpp
    native_timeline.cpp
    native_timeline_codecs.cpp
    native_timeline_sync.cpp
    native_timeline_match.cpp
    ${bro_SOURCE_DIR}/src/net/match.cpp
    native_score.cpp
    ${bro_SOURCE_DIR}/src/score/player.cpp
    ${bro_SOURCE_DIR}/src/score/soundfont.cpp
    host_diff_tape_losses.cpp
    host_diff_tape_splat.cpp
    host_diff_tape_perceptual.cpp
    host_diff_tape_audio.cpp
    host_tensor_gpu_bridge.cpp
    host_voxeldag.cpp
    host_voxeldag_archetypes.cpp
    ${bro_SOURCE_DIR}/src/cdp/agent_css_js.cpp
    ${bro_SOURCE_DIR}/src/cdp/agent_css_sheets_js.cpp
    ${bro_SOURCE_DIR}/src/cdp/agent_dom_js.cpp
    ${bro_SOURCE_DIR}/src/cdp/agent_geolocation_js.cpp
    ${bro_SOURCE_DIR}/src/cdp/agent_network_js.cpp
    ${bro_SOURCE_DIR}/src/cdp/agent_runtime_js.cpp
    ${bro_SOURCE_DIR}/src/cdp/agent_storage_js.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_agent.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_contexts.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_debugger.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_dialogs.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_emulation.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_frames.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_history.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_host.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_input.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_intercept.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_network.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_page.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_permissions.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_pipe.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_print.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_profile.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_screencast.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_screenshot.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_server.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_storage.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_target.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_text.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_tracing.cpp
    ${bro_SOURCE_DIR}/src/cdp/cdp_windows.cpp
)

add_library(bro_bronze_host STATIC ${BRO_BRONZE_HOST_SOURCES})
target_include_directories(bro_bronze_host BEFORE PRIVATE "${BRO_FENCE_NO_ENGINE_IMPL}")
target_include_directories(bro_bronze_host PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}
    # tinygltf's json.hpp, from the tinygltf tree bromesh resolved.
    $<$<TARGET_EXISTS:tinygltf>:$<TARGET_PROPERTY:tinygltf,INTERFACE_INCLUDE_DIRECTORIES>>
)

# The runtime is a DLL now, and bronze builds it into its own output directory
# (BRONZE_SHARED_RUNTIME_DIR) while bro's executables land in bro's. On Windows
# that is the difference between a program and one that will not start: the
# loader looks beside the .exe, not wherever the link-time import library came
# from. So the runtime gets copied next to the executables.
#
# Copied ONCE, by one custom command every executable depends on — not by a
# POST_BUILD step on each. bro's executables link at the same moment at the
# end of a parallel build, and several copy_if_different's of the same file into the same directory race: the macOS
# copy is clonefile() behind an unlink of the destination, so two of them
# reliably lost the file the third had just put there (ENOENT, and the
# executables deleted as failed). The destination is the one directory every
# bro executable lands in; the function checks that rather than assume it.
set(_bro_bronze_stage_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
if(CMAKE_CONFIGURATION_TYPES)
    string(APPEND _bro_bronze_stage_dir "/$<CONFIG>")
endif()
set(_bro_bronze_stage_stamp "${CMAKE_CURRENT_BINARY_DIR}/bronze_runtime_staged$<CONFIG>.stamp")
if(WIN32)
    add_custom_command(
        OUTPUT "${_bro_bronze_stage_stamp}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_bro_bronze_stage_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:bronze_runtime_shared> "${_bro_bronze_stage_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_LINKER_FILE:bronze_runtime_shared> "${_bro_bronze_stage_dir}"
        COMMAND ${CMAKE_COMMAND} -E touch "${_bro_bronze_stage_stamp}"
        DEPENDS bronze_runtime_shared
        COMMENT "Staging bronze's shared runtime beside bro's executables"
        VERBATIM)
else()
    add_custom_command(
        OUTPUT "${_bro_bronze_stage_stamp}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_bro_bronze_stage_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:bronze_runtime_shared> "${_bro_bronze_stage_dir}"
        COMMAND ${CMAKE_COMMAND} -E touch "${_bro_bronze_stage_stamp}"
        DEPENDS bronze_runtime_shared
        COMMENT "Staging bronze's shared runtime beside bro's executables"
        VERBATIM)
endif()
add_custom_target(bro_bronze_runtime_staged DEPENDS "${_bro_bronze_stage_stamp}")

# A function rather than a property on bro_bronze_host: the dependency and the
# rpath belong to an executable, and a static library is not one.
function(bro_bronze_stage_runtime target)
    get_target_property(_own_dir ${target} RUNTIME_OUTPUT_DIRECTORY)
    if(_own_dir AND NOT _own_dir STREQUAL CMAKE_RUNTIME_OUTPUT_DIRECTORY)
        message(FATAL_ERROR "${target} lands in ${_own_dir}, not where bronze's "
            "runtime is staged (${CMAKE_RUNTIME_OUTPUT_DIRECTORY}); it would not start.")
    endif()
    add_dependencies(${target} bro_bronze_runtime_staged)
    if(BRO_SHARED_PACKS AND TARGET bro_pack_sidecars
       AND NOT target STREQUAL "libbro" AND NOT target MATCHES "^bro_ext_")
        add_dependencies(${target} bro_pack_sidecars)
    endif()
    # ELF and Mach-O need to be TOLD that "beside the executable" is a place to
    # look; only the PE loader searches there by itself. Without this the copy
    # above is enough in the build tree (CMake adds the library's build
    # directory to the rpath) and useless the moment the tree is packaged and
    # moved to another machine — which is precisely what the nightly zip is.
    # APPEND to both rpath properties rather than setting one: the build-tree
    # rpath CMake computes stays, and the relative entry rides along with it.
    if(NOT WIN32)
        if(APPLE)
            set(_bronze_rpath "@loader_path")
        else()
            set(_bronze_rpath "$ORIGIN")
        endif()
        set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "${_bronze_rpath}")
        set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "${_bronze_rpath}")
    endif()
endfunction()
# broimage is named explicitly rather than inherited: host_image.cpp includes
# broimage/decode.h directly, and a dependency that only works because someone
# else happens to link it is one refactor away from a broken build.
#
# bronze::runtime_shared and NOT bronze::embed + bronze::runtime, which is the
# one link mistake this layer cannot survive: the static archives carry their
# own copy of state bronze documents as "process-wide, owned by ONE translation
# unit" (runtime/rt_state.h), so a process holding both has two heaps and two
# key registries. A value the loaded module allocated
# would be an address in a semispace bro's collector is free to reuse. embed is
# INSIDE the shared image — the host↔runtime boundary is a C++ one no export
# list could carry — so this one target supplies both halves.
#
# `brass_gc_write_barrier` has one definition in the process: bronze's shared
# runtime. brass's own barrier is `brass_default_gc_write_barrier`, reached
# only through an engine's symbol table, so no link order is load-bearing.
find_package(Vulkan REQUIRED)
target_link_libraries(bro_bronze_host
    PUBLIC bro_engine bro_eye bro_pdf_check bro_pdf_edit bro_pdf_read bro_pdf_write bro_webgl bro_webgpu bro_wgsl_spirv brotable::brotable broimage::broimage bronze::runtime_shared bronze::cli Vulkan::Vulkan
)

# brokit_api supplies the Node half (require(), fs, path, os, child_process,
# process) and the web half (fetch, URL, Blob, encoding, AbortController,
# WebSocket, streams, crypto, indexedDB, ...) of the realm; host_brokit.cpp
# installs both and says which installers it skips in favour of bro's own.
target_link_libraries(bro_bronze_host PUBLIC
    brokit_api broimage_api brogameagent brogameagent_api broaudio_api
    brokernel brokernel_api brotable_api bro_tilecache brotensor_api
    bromesh_api brothemes brothemes_api
    brosearch brosearch_api brodisplays brodisplays_api brocompositor brocompositor_api
    broa11y broa11y_api brocas::brocas bro_geo bro_linalg bro_cad bro_lottie
    bro_ocr
)
# brokit's deflate, for src/office/archive_*.cpp.
target_link_libraries(bro_bronze_host PRIVATE miniz)
# The DevTools endpoint's sockets (src/cdp/cdp_server.cpp).
if(WIN32)
    target_link_libraries(bro_bronze_host PRIVATE ws2_32)
endif()

# host_runtime_bridge.cpp hands the engine its JavaScript half from a static
# initializer, and nothing else names a symbol in it: a program linking this
# archive (ffmpeg-bro, helm on Windows) would drop the object and run apps with
# no scripts at all. Asking for the symbol at the link keeps it.
if(MSVC)
    target_link_options(bro_bronze_host INTERFACE
        "LINKER:/INCLUDE:?registerHostRuntimeBridge@bronze_host@bro@@YAXXZ")
elseif(APPLE)
    target_link_options(bro_bronze_host INTERFACE
        "LINKER:-u,__ZN3bro11bronze_host25registerHostRuntimeBridgeEv")
else()
    target_link_options(bro_bronze_host INTERFACE
        "LINKER:-u,_ZN3bro11bronze_host25registerHostRuntimeBridgeEv")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(bro_bronze_host PUBLIC broseat broseat_api)
endif()
bro_pch(bro_bronze_host <embed/embed_bind.h>)

# --- bro's own JavaScript, compiled by bronze at build time: bro_bronze_js ---
# Defined before packs/packs.cmake so static pack targets (bro_ext_net,
# bro_ext_vision) can link their per-pack compiled JS archives directly.
if(NOT BRASS_HOST_BACKEND)
    message(STATUS "bro: bronze_host built with no-op JS entries (brass has no code generator for this target)")
    add_library(bro_bronze_js STATIC js_entry_stubs.cpp)
    if("net" IN_LIST BRO_ENABLED_PACKS)
        add_library(bro_bronze_js_net STATIC packs/js_entry_stubs_net.cpp)
    endif()
    if("vision" IN_LIST BRO_ENABLED_PACKS)
        add_library(bro_bronze_js_vision STATIC packs/js_entry_stubs_vision.cpp)
    endif()
else()
    set(BRO_JS_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
    file(MAKE_DIRECTORY "${BRO_JS_GEN_DIR}")
    set(BRO_JS_MODULE_GLOBALS "${CMAKE_CURRENT_SOURCE_DIR}/js/module.globals")
    set(BRO_COMPILED_JS_OBJECTS "")

    # bro_compile_js(<name> <entry_symbol> [out_var]):
    # js/<name>.js -> generated/<name>.o, entered through <entry_symbol>.
    set(BRO_JS_HARVEST_DIR "" CACHE PATH "Optional directory to harvest .tfb profiles from bro_bronze_js")
    set(BRO_JS_PROFILE_DIR "" CACHE PATH "Optional directory of <module>.tfb harvest profiles for bro_bronze_js")
    set(_bro_effective_profile_dir "${BRO_JS_PROFILE_DIR}")
    if(NOT BRO_JS_HARVEST_DIR AND NOT _bro_effective_profile_dir AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/js/profiles")
        file(GLOB _bro_checked_in_tfbs "${CMAKE_CURRENT_SOURCE_DIR}/js/profiles/*.tfb")
        if(_bro_checked_in_tfbs)
            set(_bro_effective_profile_dir "${CMAKE_CURRENT_SOURCE_DIR}/js/profiles")
            message(STATUS "bro: using checked-in PGO profiles for bro_bronze_js from ${_bro_effective_profile_dir}")
        endif()
    endif()
    if(BRO_JS_HARVEST_DIR)
        file(MAKE_DIRECTORY "${BRO_JS_HARVEST_DIR}")
    endif()
    function(bro_compile_js JS_FILE ENTRY_SYMBOL)
        if(ARGC GREATER 2)
            set(_out_var "${ARGV2}")
        else()
            set(_out_var "BRO_COMPILED_JS_OBJECTS")
        endif()
        set(INPUT  "${CMAKE_CURRENT_SOURCE_DIR}/js/${JS_FILE}.js")
        set(OUTPUT "${BRO_JS_GEN_DIR}/${JS_FILE}.o")
        set(EXTRA_ARGS "")
        set(EXTRA_DEPS "")
        if(BRO_JS_HARVEST_DIR)
            list(APPEND EXTRA_ARGS --harvest-out "${BRO_JS_HARVEST_DIR}/${JS_FILE}.tfb")
        elseif(_bro_effective_profile_dir AND EXISTS "${_bro_effective_profile_dir}/${JS_FILE}.tfb")
            list(APPEND EXTRA_ARGS --feedback-in "${_bro_effective_profile_dir}/${JS_FILE}.tfb")
            list(APPEND EXTRA_DEPS "${_bro_effective_profile_dir}/${JS_FILE}.tfb")
        endif()
        add_custom_command(
            OUTPUT  "${OUTPUT}"
            COMMAND $<TARGET_FILE:bronze> build "${INPUT}" --emit-obj
                    --host-globals "${BRO_JS_MODULE_GLOBALS}"
                    ${EXTRA_ARGS}
                    --entry-symbol=${ENTRY_SYMBOL} -o "${OUTPUT}"
            DEPENDS bronze "${INPUT}" "${BRO_JS_MODULE_GLOBALS}" ${EXTRA_DEPS}
            COMMENT "bronze compile js/${JS_FILE}.js -> ${JS_FILE}.o (${ENTRY_SYMBOL})"
            VERBATIM
        )
        set_source_files_properties("${OUTPUT}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
        list(APPEND ${_out_var} "${OUTPUT}")
        set(${_out_var} "${${_out_var}}" PARENT_SCOPE)
    endfunction()

    bro_compile_js(observers  bro_observers_main)
    bro_compile_js(cssom_text bro_cssom_text_main)
    bro_compile_js(cssom_style bro_cssom_style_main)
    bro_compile_js(cssom_rules bro_cssom_rules_main)
    bro_compile_js(cssom_sheets bro_cssom_sheets_main)
    bro_compile_js(dom_extras bro_dom_extras_main)
    bro_compile_js(xpath      bro_xpath_main)
    bro_compile_js(traversal  bro_traversal_main)
    bro_compile_js(view_transition bro_view_transition_main)
    bro_compile_js(web_animations bro_web_animations_main)
    bro_compile_js(font_face  bro_font_face_main)
    bro_compile_js(attr       bro_attr_main)
    bro_compile_js(geometry   bro_geometry_main)
    bro_compile_js(svg_dom    bro_svg_dom_main)
    bro_compile_js(svg_dom_elements bro_svg_dom_elements_main)
    bro_compile_js(svg_export bro_svg_export_main)
    bro_compile_js(lottie     bro_lottie_main)
    bro_compile_js(lottie_write bro_lottie_write_main)
    bro_compile_js(lottie_record bro_lottie_record_main)
    bro_compile_js(geo        bro_geo_main)
    bro_compile_js(geo_view   bro_geo_view_main)
    bro_compile_js(geo_raster bro_geo_raster_main)
    bro_compile_js(geo_net    bro_geo_net_main)
    bro_compile_js(geo_map    bro_geo_map_main)
    bro_compile_js(geo_mesh   bro_geo_mesh_main)
    bro_compile_js(linalg     bro_linalg_main)
    bro_compile_js(cad        bro_cad_main)
    bro_compile_js(cad_sketch bro_cad_sketch_main)
    bro_compile_js(cad_part   bro_cad_part_main)
    bro_compile_js(cad_drawing bro_cad_drawing_main)
    bro_compile_js(cad_assembly bro_cad_assembly_main)
    bro_compile_js(intl_locale bro_intl_locale_main)
    bro_compile_js(interface_tags bro_interface_tags_main)
    bro_compile_js(events     bro_events_main)
    bro_compile_js(common_events bro_common_events_main)
    bro_compile_js(worker_scope bro_worker_scope_main)
    bro_compile_js(clipboard  bro_clipboard_main)
    bro_compile_js(keyboard   bro_keyboard_main)
    bro_compile_js(file_system bro_file_system_main)
    bro_compile_js(notification bro_notification_main)
    bro_compile_js(web_locks  bro_web_locks_main)
    bro_compile_js(broadcast_channel bro_broadcast_channel_main)
    bro_compile_js(cookie_store bro_cookie_store_main)
    bro_compile_js(permission_status bro_permission_status_main)
    bro_compile_js(presence   bro_presence_main)
    bro_compile_js(screen_orientation bro_screen_orientation_main)
    bro_compile_js(element_internals bro_element_internals_main)
    bro_compile_js(scheduler  bro_scheduler_main)
    bro_compile_js(sanitizer  bro_sanitizer_main)
    bro_compile_js(close_watcher bro_close_watcher_main)
    bro_compile_js(navigation bro_navigation_main)
    bro_compile_js(performance_entries bro_performance_entries_main)
    bro_compile_js(speech_synthesis bro_speech_synthesis_main)
    bro_compile_js(trusted_types bro_trusted_types_main)
    bro_compile_js(cache_storage bro_cache_storage_main)
    bro_compile_js(shared_worker bro_shared_worker_main)
    bro_compile_js(shared_worker_scope bro_shared_worker_scope_main)
    bro_compile_js(service_worker bro_service_worker_main)
    bro_compile_js(service_worker_scope bro_service_worker_scope_main)
    bro_compile_js(media_session bro_media_session_main)
    bro_compile_js(image_gpu  bro_image_gpu_main)
    bro_compile_js(latex      bro_latex_main)
    bro_compile_js(eye_why    bro_eye_why_main)
    bro_compile_js(eye_watch  bro_eye_watch_main)
    bro_compile_js(pdf_view   bro_pdf_view_main)
    bro_compile_js(office_package bro_office_package_main)
    bro_compile_js(office_sheet_parts bro_office_sheet_parts_main)
    bro_compile_js(office_sheet bro_office_sheet_main)
    bro_compile_js(office_math bro_office_math_main)
    bro_compile_js(office_doc bro_office_doc_main)
    bro_compile_js(office_doc_more bro_office_doc_more_main)
    bro_compile_js(office_doc_read bro_office_doc_read_main)
    bro_compile_js(office_doc_keep bro_office_doc_keep_main)
    bro_compile_js(office_slides bro_office_slides_main)
    bro_compile_js(office_slides_keep bro_office_slides_keep_main)
    bro_compile_js(office_slides_motion bro_office_slides_motion_main)
    bro_compile_js(office_slides_chart bro_office_slides_chart_main)
    bro_compile_js(office_sheet_rules bro_office_sheet_rules_main)
    bro_compile_js(office_sheet_charts bro_office_sheet_charts_main)
    bro_compile_js(office_sheet_pivot bro_office_sheet_pivot_main)
    bro_compile_js(office_sheet_edit bro_office_sheet_edit_main)
    bro_compile_js(office_sheet_shown bro_office_sheet_shown_main)
    bro_compile_js(office_formats bro_office_formats_main)
    bro_compile_js(office_compound bro_office_compound_main)
    bro_compile_js(office_odf bro_office_odf_main)
    bro_compile_js(office_odf_chart bro_office_odf_chart_main)
    bro_compile_js(office_ods_rules bro_office_ods_rules_main)
    bro_compile_js(office_ods bro_office_ods_main)
    bro_compile_js(office_xls bro_office_xls_main)
    bro_compile_js(office_markdown bro_office_markdown_main)
    bro_compile_js(office_odt bro_office_odt_main)
    bro_compile_js(office_rtf bro_office_rtf_main)
    bro_compile_js(office_epub bro_office_epub_main)
    bro_compile_js(office_doc_binary bro_office_doc_binary_main)
    bro_compile_js(office_mail bro_office_mail_main)
    bro_compile_js(office_odp bro_office_odp_main)
    bro_compile_js(office_ppt bro_office_ppt_main)
    bro_compile_js(calendar bro_calendar_main)
    bro_compile_js(score_model bro_score_model_main)
    bro_compile_js(score_text bro_score_text_main)
    bro_compile_js(score_abc bro_score_abc_main)
    bro_compile_js(score_midi bro_score_midi_main)
    bro_compile_js(score_xml  bro_score_xml_main)
    bro_compile_js(score_theory bro_score_theory_main)
    bro_compile_js(score_counterpoint bro_score_counterpoint_main)
    bro_compile_js(score_perform bro_score_perform_main)
    bro_compile_js(score_instruments bro_score_instruments_main)
    bro_compile_js(score_play bro_score_play_main)
    bro_compile_js(score_glyphs bro_score_glyphs_main)
    bro_compile_js(score_engrave bro_score_engrave_main)
    bro_compile_js(score_view bro_score_view_main)
    bro_compile_js(score      bro_score_main)
    bro_compile_js(scene_impostor bro_scene_impostor_main)
    bro_compile_js(webcodecs_data bro_webcodecs_data_main)
    bro_compile_js(codecs     bro_codecs_main)
    bro_compile_js(image_decoder bro_image_decoder_main)
    bro_compile_js(media_capabilities bro_media_capabilities_main)
    bro_compile_js(media_capture bro_media_capture_main)
    bro_compile_js(media_recorder bro_media_recorder_main)
    bro_compile_js(media_play bro_media_play_main)
    bro_compile_js(media_tracks bro_media_tracks_main)
    bro_compile_js(media_source bro_media_source_main)
    bro_compile_js(media_devices bro_media_devices_main)
    bro_compile_js(webvtt     bro_webvtt_main)
    bro_compile_js(text_tracks bro_text_tracks_main)
    bro_compile_js(cue_display bro_cue_display_main)
    bro_compile_js(media_controls bro_media_controls_main)
    bro_compile_js(webgpu     bro_webgpu_main)
    bro_compile_js(devices    bro_devices_main)
    bro_compile_js(devices_ports bro_devices_ports_main)
    bro_compile_js(devices_midi bro_devices_midi_main)
    bro_compile_js(devices_bluetooth bro_devices_bluetooth_main)

    add_library(bro_bronze_js STATIC ${BRO_COMPILED_JS_OBJECTS})
    # Nothing in it is C++; the archiver still has to be told which one to be.
    set_target_properties(bro_bronze_js PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(bro_bronze_js INTERFACE bronze::runtime_shared)

    if("net" IN_LIST BRO_ENABLED_PACKS)
        set(BRO_NET_JS_OBJECTS "")
        bro_compile_js(net_sync bro_net_sync_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_objects bro_rtc_objects_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_config bro_rtc_config_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_transports bro_rtc_transports_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_channels bro_rtc_channels_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_dtmf bro_rtc_dtmf_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_transform bro_rtc_transform_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_media bro_rtc_media_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_stats bro_rtc_stats_main BRO_NET_JS_OBJECTS)
        bro_compile_js(rtc_connection bro_rtc_connection_main BRO_NET_JS_OBJECTS)
        add_library(bro_bronze_js_net STATIC ${BRO_NET_JS_OBJECTS})
        set_target_properties(bro_bronze_js_net PROPERTIES LINKER_LANGUAGE CXX)
        target_link_libraries(bro_bronze_js_net INTERFACE bronze::runtime_shared)
    endif()
    if("vision" IN_LIST BRO_ENABLED_PACKS)
        set(BRO_VISION_JS_OBJECTS "")
        bro_compile_js(vision_wildlife        bro_vision_wildlife_main        BRO_VISION_JS_OBJECTS)
        bro_compile_js(vision_wildlife_bursts bro_vision_wildlife_bursts_main BRO_VISION_JS_OBJECTS)
        add_library(bro_bronze_js_vision STATIC ${BRO_VISION_JS_OBJECTS})
        set_target_properties(bro_bronze_js_vision PROPERTIES LINKER_LANGUAGE CXX)
        target_link_libraries(bro_bronze_js_vision INTERFACE bronze::runtime_shared)
    endif()
endif()

# In static pack mode (Windows, or embedders linking bro_bronze_host directly),
# build the enabled bro_ext_<pack> targets as STATIC libraries and link them
# into bro_bronze_host here. In shared pack mode (Linux/macOS shared libbro),
# src/runtime/CMakeLists.txt includes packs/packs.cmake right after libbro so
# each pack builds as a lazy-loaded sidecar libbro_ext_<pack>.{so,dylib}.
if(NOT BRO_SHARED_PACKS)
    include("${CMAKE_CURRENT_SOURCE_DIR}/packs/packs.cmake")
endif()

if(NOT APPLE AND "remote" IN_LIST BRO_ENABLED_PACKS AND BRO_BUILD_TESTS)
    # The viewer end of a hosted session: spawns the bro-headless beside
    # it on tests/remote (a native test in tests/run_tests.sh).
    add_executable(bro_remote_host_test tests/test_remote_host.cpp)
    target_link_libraries(bro_remote_host_test PRIVATE broremote)
    target_compile_definitions(bro_remote_host_test PRIVATE
        BRO_REMOTE_TEST_DIR="${bro_SOURCE_DIR}/tests/remote")
endif()

if(BRO_BUILD_TESTS)
    # HostClass keeps a constructor and prototype per realm: two realms on one
    # thread, each with its own (tests/test_host_class_realm.cpp). Built from
    # the class's own sources over the shared runtime, not the whole layer.
    add_executable(bro_host_class_realm_test
        ${bro_SOURCE_DIR}/tests/test_host_class_realm.cpp
        host_profile.cpp
    )
    target_include_directories(bro_host_class_realm_test PRIVATE
        ${bro_SOURCE_DIR}/src
        ${bronze_SOURCE_DIR}/src
    )
    target_link_libraries(bro_host_class_realm_test PRIVATE bronze::runtime_shared)
    target_compile_features(bro_host_class_realm_test PRIVATE cxx_std_20)
    add_test(NAME bro_host_class_realm_test COMMAND bro_host_class_realm_test)

    add_executable(bro_host_context_test
        ${bro_SOURCE_DIR}/tests/test_host_context.cpp
        host_context.cpp
    )
    target_include_directories(bro_host_context_test PRIVATE
        ${bro_SOURCE_DIR}/src
    )
    target_compile_features(bro_host_context_test PRIVATE cxx_std_20)
    add_test(NAME bro_host_context_test COMMAND bro_host_context_test)

    add_executable(bro_bind_test
        ${bro_SOURCE_DIR}/tests/test_embed_bind.cpp
    )
    target_include_directories(bro_bind_test PRIVATE
        ${bronze_SOURCE_DIR}/src
    )
    target_link_libraries(bro_bind_test PRIVATE bronze::runtime_shared)
    target_compile_features(bro_bind_test PRIVATE cxx_std_20)
    add_test(NAME bro_bind_test COMMAND bro_bind_test)
endif()

# --- No app targets here, deliberately ---
# An app is a directory whose page scripts the engine compiles (ahead of time
# for an installed app, docs/apps.md), so there is no app-shaped input to this
# build and nothing here for an app author to configure.
