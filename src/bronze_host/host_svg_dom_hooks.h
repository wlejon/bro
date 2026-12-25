#pragma once

namespace bro::bronze_host {

/// Puts `svgDom` on `__bro_geometry`, for js/svg_dom.js and
/// js/svg_dom_elements.js to read. After installGeometryHooks.
void installSvgDomHooks();

/// `bro.svg` (js/svg_export.js), with `svgExport` on `__bro_geometry`
/// (host_svg_export.cpp).
void installSvgExportModule();

}  // namespace bro::bronze_host
