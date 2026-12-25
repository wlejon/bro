#pragma once

// bro.score's native half: SoundFonts, sampled instruments and the player
// (src/score) as `__bro_score`, which the script modules js/score*.js are
// built on.

namespace bro::bronze_host {

/// The install of the deferred group (host_js_modules.cpp).
void installScoreModule();

}  // namespace bro::bronze_host
