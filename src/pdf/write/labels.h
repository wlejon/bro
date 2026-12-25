#pragma once

// Page labels: the numbers a reader shows for the pages, which are those the
// pages themselves say.

#include "pdf/write/paginate.h"

#include <string>
#include <vector>

namespace bro::pdf::write {

/// The number tree's object body, by what counter(page) is on each sheet and
/// the style a margin box writes it in; empty where that is 1, 2, 3, ...
std::string pageLabels(const std::vector<Sheet>& sheets);

} // namespace bro::pdf::write
