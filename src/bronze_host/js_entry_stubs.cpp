// No-op entry points for bro's bronze-compiled JS modules, linked instead of
// the compiled objects on host architectures brass emits no machine code for
// (BRASS_HOST_BACKEND=OFF), mirroring brokit's fallback entry stubs. On
// x86_64 and AArch64 the executables link bro_bronze_js, the real objects
// from js/, and this file is not in their link.

extern "C" {
void bro_observers_main() {}
void bro_cssom_main() {}
void bro_dom_extras_main() {}
void bro_xpath_main() {}
void bro_view_transition_main() {}
void bro_font_face_main() {}
void bro_interface_tags_main() {}
void bro_attr_main() {}
void bro_geometry_main() {}
void bro_geometry_svg_main() {}
void bro_intl_locale_main() {}
void bro_events_main() {}
void bro_clipboard_main() {}
void bro_file_system_main() {}
void bro_notification_main() {}
void bro_web_locks_main() {}
void bro_element_internals_main() {}
void bro_scheduler_main() {}
void bro_cache_storage_main() {}
void bro_shared_worker_main() {}
void bro_shared_worker_scope_main() {}
void bro_service_worker_main() {}
void bro_service_worker_scope_main() {}
void bro_media_session_main() {}
void bro_image_gpu_main() {}
void bro_eye_why_main() {}
void bro_eye_watch_main() {}
void bro_scene_impostor_main() {}
void bro_webcodecs_main() {}
void bro_media_capture_main() {}
void bro_media_recorder_main() {}
void bro_media_play_main() {}
void bro_media_source_main() {}
void bro_webgpu_main() {}
void bro_lm_main() {}
void bro_rave_main() {}
void bro_gesture_main() {}
void bro_sense_main() {}
void bro_wake_main() {}
void bro_kws_main() {}
void bro_listen_main() {}
void bro_triposplat_main() {}
void bro_diffusion_main() {}
void bro_vision_main() {}
void bro_diar_main() {}
void bro_stt_main() {}
void bro_tts_main() {}
void bro_flora_main() {}
void bro_tensor_main() {}
}
