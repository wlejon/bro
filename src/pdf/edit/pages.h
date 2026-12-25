#pragma once

// The pages of a document: their order, those of another, how they are turned
// and cut, and what the document says of itself.

#include "pdf/edit/objects.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::pdf::edit {

/// The document is these of its pages, from 0, in this order. One named twice
/// is there twice; form fields and bookmarks of those left out go with them.
void arrange(Document& doc, const std::vector<int>& pages);

/// Pages of `from` put before page `at` of `to` (behind its last, at its page
/// count), with their form fields, their bookmarks and the links between them.
void insert(Document& to, Document& from, const std::vector<int>& pages, int at);

/// A document without a page.
std::unique_ptr<Document> blank();
/// An empty page of this size in points, before page `at`.
void insertBlank(Document& doc, int at, double width, double height);

/// `degrees` more than it is, clockwise.
void rotate(Document& doc, int page, int degrees);
/// Only `box` of the page is shown (points from the upright top left), or all of
/// its paper; what is outside of it stays in the file.
void crop(Document& doc, int page, const std::optional<gfx::Rect>& box);

/// Title, Author, Subject, Keywords, Creator, Producer; an empty one is taken out.
void setInformation(Document& doc, const std::vector<std::pair<std::string, std::string>>& entries);

/// Takes away form fields whose every widget is among `widgets` (by number), and
/// those widgets from the others.
void dropWidgets(Document& doc, const std::vector<int>& widgets);

} // namespace bro::pdf::edit
