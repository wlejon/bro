// No-op entry points for bro's bronze-compiled JS modules, linked instead of
// the compiled objects on host architectures brass emits no machine code for
// (BRASS_HOST_BACKEND=OFF), mirroring brokit's fallback entry stubs. On
// x86_64 and AArch64 the executables link bro_bronze_js, the real objects
// from js/, and this file is not in their link.

extern "C" {
void bro_observers_main() {}
void bro_cssom_main() {}
void bro_interface_tags_main() {}
void bro_attr_main() {}
void bro_geometry_main() {}
void bro_geometry_svg_main() {}
void bro_intl_locale_main() {}
void bro_events_main() {}
void bro_clipboard_main() {}
void bro_notification_main() {}
void bro_net_sync_main() {}
void bro_image_gpu_main() {}
void bro_vision_wildlife_main() {}
void bro_vision_wildlife_bursts_main() {}
void bro_scene_impostor_main() {}
void bro_chrono_main() {}
void bro_chrono_strobe_main() {}
void bro_chrono_see_main() {}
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
