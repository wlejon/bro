#pragma once

// leader() in generated content: its string repeated until what follows it in
// the content ends where the line does, as the dots of a table of contents.

namespace bro::dom { struct PagedContent; }
namespace bro::render { class Renderer; }

namespace bro::pdf::write {

/// Counts from the layout there is how often each leader fits, and what is
/// left over. True when that has changed: the document is to be laid out again.
bool fillLeaders(dom::PagedContent& paged, render::Renderer& shaper);

} // namespace bro::pdf::write
