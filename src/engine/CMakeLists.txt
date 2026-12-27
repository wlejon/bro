add_library(bro_engine STATIC
    app_reload.cpp
    source_preflight.cpp
    screen_capture.cpp
    frame_trace.cpp
    engine_frame_trace.cpp
    control.cpp
    control_commands.cpp
    control_input.cpp
    control_record.cpp
    control_record_audio.cpp
    control_view.cpp
    control_view_actions.cpp
    control_inbox.cpp
    agent_inbox.cpp
    agent_view.cpp
    agent_view_json.cpp
    view_document.cpp
    engine.cpp
    engine_accessors.cpp
    host_runtime_bridge.cpp
    audio_output.cpp
    video_output.cpp
    audio_timeline.cpp
    audio_materials.cpp
    audio_material_stop.cpp
    audio_emitter_manager.cpp
    captions.cpp
    locale_prefs.cpp
    power_saver.cpp
    window_placement.cpp
    title_text_painter.cpp
    audio_acoustics.cpp
    audio_acoustics_env.cpp
    audio_dynamics_bridge.cpp
    audio_pair_cache.cpp
    audio_replay.cpp
    scene_audio_sync.cpp
    engine_compositor.cpp
    engine_frame_composite.cpp
    engine_compile_frame.cpp
    engine_init.cpp
    engine_page_load.cpp
    page_scripts.cpp
    classic_scripts.cpp
    engine_init_subsystems.cpp
    page_fonts.cpp
    page_text.cpp
    engine_init_drm.cpp
    engine_run_drm.cpp
    engine_drm_cursor.cpp
    engine_drm_input.cpp
    engine_device_input.cpp
    shell_input_rules.cpp
    click_through.cpp
    hit_region.cpp
    engine_shell_compositor.cpp
    window_frames.cpp
    engine_lifecycle.cpp
    engine_threads.cpp
    engine_frame.cpp
    engine_frame_render.cpp
    engine_idle.cpp
    hang_watchdog.cpp
    engine_memory.cpp
    base_select_input.cpp
    element_activation.cpp
    input_common.cpp
    input_editable.cpp
    edit_tree.cpp
    edit_inline.cpp
    edit_blocks.cpp
    edit_commands.cpp
    edit_transfer.cpp
    edit_insert.cpp
    edit_markup.cpp
    selection_drag.cpp
    caret_moves.cpp
    selection_paint.cpp
    caret_keys.cpp
    input_keyboard.cpp
    focus_order.cpp
    input_mouse.cpp
    input_mouse_move.cpp
    input_text.cpp
    input_terminal.cpp
    input_remote.cpp
    input_terminal_mouse.cpp
    terminal_layers.cpp
    input_wheel_drag.cpp
    drag_drop.cpp
    engine_native_drag.cpp
    action_input.cpp
    input_assist.cpp
    input_assist_engine.cpp
    viewer_style.cpp
    touch_input.cpp
    gamepad.cpp
    headless_api.cpp
    headless_pipeline.cpp
    headless_driver.cpp
    build_compare.cpp
    docs_search.cpp
    key_mapping.cpp
    overflow.cpp
    scrollbar.cpp
    app_loader.cpp
    page_source.cpp
    app_exe.cpp
    app_exe_mac.cpp
    app_exe_win.cpp
    app_init.cpp
    app_install.cpp
    app_manifest.cpp
    app_runtime.cpp
    app_schedule.cpp
    app_update.cpp
    app_update_publish.cpp
    update_fetch.cpp
    update_list.cpp
    config_loader.cpp
    capabilities.cpp
    grant_store.cpp
    install_record.cpp
    app_permissions.cpp
    app_permissions_path.cpp
    permissions_cli.cpp
    launcher.cpp
    replaced_elements.cpp
    replaced_elements_input.cpp
    system_panels.cpp
    system_panels_input.cpp
    splash_status.cpp
    iframe.cpp
    page_navigation.cpp
    sub_document.cpp
    sub_doc_layers.cpp
    view_transitions.cpp
    view_transition_stills.cpp
    scroll_layers.cpp
    window_host.cpp
    window_host_input.cpp
    settings.cpp
    overlay.cpp
    dropdown_overlay.cpp
    datalist_overlay.cpp
    input_datalist.cpp
    title_tooltip.cpp
    input_title_tooltip.cpp
    interest_invokers.cpp
    color_picker_overlay.cpp
    date_picker_overlay.cpp
    control_picker.cpp
    menu_bar.cpp
    inspector_highlight.cpp
    inspector.cpp
    source_watcher.cpp
    frame_composite.cpp
    gpu_canvases.cpp
    canvas_scenes.cpp
    navmesh_subsystem.cpp
    gizmo.cpp
    gizmo_mesh.cpp
    gizmo_routing.cpp
)
target_include_directories(bro_engine BEFORE PRIVATE "${BRO_FENCE_ENGINE_NO_BRONZE_HOST}")
target_include_directories(bro_engine PUBLIC ${bro_SOURCE_DIR}/src)
# engineVersion() (app_exe.cpp) leads with bro's own version.
set_source_files_properties(app_exe.cpp PROPERTIES COMPILE_DEFINITIONS "BRO_VERSION_STRING=\"${PROJECT_VERSION}\"")
# An app executable's Windows half: the Start menu shortcut (COM, the shell's
# property store) in app_exe_win.cpp.
if(WIN32)
    target_link_libraries(bro_engine PRIVATE ole32 shell32 shlwapi propsys version)
endif()
target_link_libraries(bro_engine PUBLIC bro_platform bro_render bro_dom bro_layout bro_canvas bro_webgl bro_webgpu bro_audio_inference broaudio bro_util bro_dynamics bro_scene brogameagent bro_a11y bro_compositor)
# The source watcher behind the edit loop (source_watcher.cpp) is brokit's
# FsWatcher, the same one behind fs.watch.
target_link_libraries(bro_engine PRIVATE brokit_api)
# The files of an update are packed with zlib (update_list.cpp).
target_link_libraries(bro_engine PRIVATE miniz)
# brotensor's workers are joined as the engine ends (engine_lifecycle.cpp).
target_link_libraries(bro_engine PRIVATE brotensor_core)
bro_pch(bro_engine)
# The agent view asks the apps' control endpoints for their views (brolink IPC).
target_link_libraries(bro_engine PRIVATE brolink)

if(BRO_BUILD_TESTS)
    # The reload preflight alone: it needs the manifest reader and nothing
    # else of the engine.
    add_executable(bro_source_preflight_test
        tests/test_source_preflight.cpp source_preflight.cpp app_loader.cpp page_source.cpp
        ../bronze_host/eval_js_scan.cpp)
    target_include_directories(bro_source_preflight_test PRIVATE ${bro_SOURCE_DIR}/src)
    target_link_libraries(bro_source_preflight_test PRIVATE bro_util htmlayout)
    target_compile_features(bro_source_preflight_test PRIVATE cxx_std_20)

    # The agent view's text model: lines, revisions, diffs (pure).
    add_executable(bro_agent_view_test tests/test_agent_view.cpp agent_view.cpp agent_view_json.cpp)
    target_include_directories(bro_agent_view_test PRIVATE ${bro_SOURCE_DIR}/src)
    target_compile_features(bro_agent_view_test PRIVATE cxx_std_20)

    # State-space model checker for Vulkan ticket/frame deferral, DOM/Layout
    # dirty bits, WebGL2 ring/channel/thread, and
    # AppPermissions security boundaries (#79).
    add_executable(bro_state_model_test
        ${bro_SOURCE_DIR}/tests/unit/test_state_machines.cpp
        ${bro_SOURCE_DIR}/tests/unit/test_runtime_protocol_models.cpp
        ${bro_SOURCE_DIR}/src/scene/vulkan/frame/scene_frame_graph_verify.cpp
    )
    target_include_directories(bro_state_model_test PRIVATE
        ${bro_SOURCE_DIR}/src
        ${bronze_SOURCE_DIR}/src
    )
    target_link_libraries(bro_state_model_test PRIVATE
        bro_engine bro_tilecache bronze_check htmlayout)
    target_compile_features(bro_state_model_test PRIVATE cxx_std_20)
endif()
