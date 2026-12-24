#include "engine/page_source.h"

#include "html/parser.h"
#include "util/string_utils.h"

#include <sstream>

namespace bro::engine {

namespace {

namespace html = htmlayout::html;

std::string attrOf(const html::Node& n, std::string_view name) {
    const std::string* v = n.attr(name);
    return v ? *v : std::string();
}

std::string textOf(const html::Node& n) {
    std::string out;
    for (const html::Node* c = n.firstChild; c; c = c->next) {
        if (c->type == html::NodeType::Text) out += c->text;
    }
    return out;
}

// rel is a list: `stylesheet`, and not one that is off until chosen.
bool isStylesheet(const html::Node& link) {
    std::istringstream words(util::toLower(attrOf(link, "rel")));
    bool sheet = false;
    for (std::string w; words >> w;) {
        if (w == "alternate") return false;
        sheet = sheet || w == "stylesheet";
    }
    return sheet;
}

}  // namespace

PageSource readPageSource(std::string_view text) {
    const html::Tree tree = html::parse(text);
    PageSource out;
    bool haveBase = false;
    // Every node in document order; a template's contents are no children of it.
    for (const html::Node* n = tree.root; n;) {
        if (n->type == html::NodeType::Element) {
            const bool svg = n->ns == html::Ns::Svg;
            if (n->ns == html::Ns::Html && n->name == "base" && !haveBase && n->attr("href")) {
                out.base = attrOf(*n, "href");
                haveBase = true;
            } else if (n->ns == html::Ns::Html && n->name == "link" && isStylesheet(*n)) {
                if (std::string href = util::trim(attrOf(*n, "href")); !href.empty()) {
                    out.items.push_back({PageItem::Kind::StyleLink, std::move(href), {}, {}, n->line});
                }
            } else if (n->ns == html::Ns::Html && n->name == "style") {
                out.items.push_back({PageItem::Kind::Style, {}, textOf(*n), {}, n->line});
            } else if ((n->ns == html::Ns::Html || svg) && n->name == "script") {
                PageItem item{PageItem::Kind::Script, util::trim(attrOf(*n, svg ? "href" : "src")), {},
                              util::trim(util::toLower(attrOf(*n, "type"))), n->line};
                if (item.url.empty()) item.text = textOf(*n);
                // `nomodule` is the copy for browsers without modules.
                const bool fallback = n->attr("nomodule") && item.type != "module";
                if (!fallback && (!item.url.empty() || !item.text.empty())) out.items.push_back(std::move(item));
            }
        }
        if (n->firstChild) {
            n = n->firstChild;
            continue;
        }
        while (n && !n->next) n = n->parent;
        if (n) n = n->next;
    }
    return out;
}

}  // namespace bro::engine
