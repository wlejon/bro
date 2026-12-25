#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace bro::dom {

// What of an element is animated: itself, its ::before or ::after, or one of
// the document element's ::view-transition pseudo-elements. Those last carry a
// name each page picks (::view-transition-group(card)), so their ids are
// given out as the names are met, from FirstViewTransition up.
enum class PseudoId : uint32_t { None, Before, After, FirstViewTransition = 16 };

inline bool isViewTransitionPseudo(PseudoId p) { return p >= PseudoId::FirstViewTransition; }

// The pseudo-element as script spells it ("::before",
// "::view-transition-old(card)"), "" for None. The string lives forever.
const char* pseudoName(PseudoId p);

// The id of a ::view-transition pseudo-element as script spells it, None when
// the text is not one. (Main thread only, as animations are.)
PseudoId viewTransitionPseudo(std::string_view text);

// The id of `part` ("view-transition-group") of the group `name`; an empty
// name is ::view-transition itself.
PseudoId viewTransitionPseudo(std::string_view part, std::string_view name);

} // namespace bro::dom
