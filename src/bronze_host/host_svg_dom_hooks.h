#pragma once

namespace bro::bronze_host {

/// Puts `svgDom` on `__bro_geometry`, for js/svg_dom.js and
/// js/svg_dom_elements.js to read. After installGeometryHooks.
void installSvgDomHooks();

}  // namespace bro::bronze_host
