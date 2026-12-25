#pragma once
#include "bronze_host/host_builder.h"

namespace bro::bronze_host {

// Selectors and declarations read and written back, on `__bro_cssom`.
void defineCssomValueHooks(ObjectBuilder& cssom);

}  // namespace bro::bronze_host
