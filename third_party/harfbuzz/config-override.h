// HarfBuzz's mutex (HAVE_CONFIG_OVERRIDE_H) as a std::mutex, the same on every
// platform.
#pragma once

#include <mutex>

// What its sources declare extern "C" themselves, which the namespace it is in
// (bro_hb.h) does not tell from another HarfBuzz's.
#define hb_ucd_get_unicode_funcs bro_hb_ucd_get_unicode_funcs
#define _hb_ot_shape bro_hb_ot_shape_
#define _hb_ot_shaper_face_data_create bro_hb_ot_shaper_face_data_create
#define _hb_ot_shaper_face_data_destroy bro_hb_ot_shaper_face_data_destroy
#define _hb_ot_shaper_font_data_create bro_hb_ot_shaper_font_data_create
#define _hb_ot_shaper_font_data_destroy bro_hb_ot_shaper_font_data_destroy

using hb_mutex_impl_t = std::mutex;
#define HB_MUTEX_IMPL_INIT UNUSED
#define hb_mutex_impl_init(M) HB_STMT_START { new (M) hb_mutex_impl_t; } HB_STMT_END
#define hb_mutex_impl_lock(M) (M)->lock()
#define hb_mutex_impl_unlock(M) (M)->unlock()
#define hb_mutex_impl_finish(M) HB_STMT_START { (M)->~hb_mutex_impl_t(); } HB_STMT_END
