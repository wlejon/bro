#pragma once
// Script elements inserted by script run (host_inserted_scripts.cpp): an
// inline classic script at once, one with a src on a later task, then `load`
// or `error`.

namespace bro::dom { class Element; }

namespace bro::bronze_host {

// `root` was just connected (hostInsertNode): run every classic script in it,
// root included, that has not started. In tree order with them, an option or a
// <selectedcontent> in it does its part (host_selected_content.h).
void runInsertedScripts(dom::Element* root);

// From now on a <link rel=stylesheet> put in a document after its parse, or
// given another href, loads its sheet on a later task, then fires `load` or
// `error` (Document::setSheetLoader).
void installSheetLoader();

}  // namespace bro::bronze_host
