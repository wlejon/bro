#include "pdf/read/article.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::pdf::read {

namespace {

bool isLetter(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && c < 0x2000); }
bool isLower(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 0xDF && c < 0x2000 && isLetter(c) && foldCase(c) == c); }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

char32_t firstOf(std::string_view s) {
    const std::u32string t = fromUtf8(s.substr(0, 8));
    return t.empty() ? 0 : t[0];
}

/// An item without its mark; `number` gets the mark where it is a number.
std::string unmarked(const std::string& text, std::string& number) {
    size_t i = text[0] == '(' ? 1 : 0;
    const size_t from = i;
    while (i < text.size() && isDigit(text[i])) ++i;
    if (i > from) number = text.substr(from, i - from);
    else {   // one character, of however many bytes
        ++i;
        while (i < text.size() && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) ++i;
    }
    if (!number.empty() && i < text.size() && (text[i] == '.' || text[i] == ')')) ++i;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
    return text.substr(i);
}

enum class Caption : uint8_t { None, Figure, Table };

/// "Figure 3: ...", "Tab. 1.2 ...": but not a sentence that begins so.
Caption captionOf(const Paragraph& p) {
    if (p.table >= 0) return Caption::None;
    static constexpr std::pair<const char*, Caption> kWords[] = {
        {"figure", Caption::Figure}, {"fig", Caption::Figure}, {"abbildung", Caption::Figure}, {"abb", Caption::Figure}, {"figura", Caption::Figure},
        {"chart", Caption::Figure}, {"exhibit", Caption::Figure}, {"scheme", Caption::Figure}, {"plate", Caption::Figure}, {"diagram", Caption::Figure},
        {"graph", Caption::Figure}, {"image", Caption::Figure}, {"photo", Caption::Figure}, {"map", Caption::Figure}, {"\xE5\x9B\xBE", Caption::Figure},
        {"\xE5\x9B\xB3", Caption::Figure}, {"table", Caption::Table}, {"tab", Caption::Table}, {"tabelle", Caption::Table}, {"tableau", Caption::Table},
        {"tabla", Caption::Table}, {"\xE8\xA1\xA8", Caption::Table}};
    const std::string& s = p.text;
    std::string word;
    size_t i = 0;
    for (; i < s.size() && i < 12 && (static_cast<unsigned char>(s[i]) >= 0x80 || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z')); ++i)
        word.push_back(s[i] >= 'A' && s[i] <= 'Z' ? static_cast<char>(s[i] + 32) : s[i]);
    const auto it = std::find_if(std::begin(kWords), std::end(kWords), [&](const auto& w) { return word == w.first; });
    if (it == std::end(kWords)) return Caption::None;
    while (i < s.size() && (s[i] == '.' || s[i] == ' ' || s[i] == '\t')) ++i;
    const size_t from = i;
    while (i < s.size() && i < from + 10 && (isDigit(s[i]) || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] == '.' && i + 1 < s.size() && isDigit(s[i + 1])) || s[i] == '-')) ++i;
    if (i == from || std::none_of(s.begin() + static_cast<std::ptrdiff_t>(from), s.begin() + static_cast<std::ptrdiff_t>(i), [](char c) { return isDigit(c) || c == 'I' || c == 'V' || c == 'X'; }))
        return Caption::None;
    if (i < s.size() && s[i] >= 'a' && s[i] <= 'h') ++i;   // "2a"
    if (i >= s.size() || s[i] == '.' || s[i] == ':' || s[i] == '|' || s[i] == ')') return it->second;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return i < s.size() && isLower(firstOf(std::string_view(s).substr(i))) ? Caption::None : it->second;
}

float overlap(float a0, float a1, float b0, float b1) { return std::min(a1, b1) - std::max(a0, b0); }
/// How far apart, up or across; below 0 where they overlap.
float gapDown(const gfx::Rect& a, const gfx::Rect& b) { return -overlap(a.top, a.bottom, b.top, b.bottom); }
float gapAcross(const gfx::Rect& a, const gfx::Rect& b) { return -overlap(a.left, a.right, b.left, b.right); }

/// A page put into nodes, by how it is set.
class Setting {
public:
    Setting(const Styles& styles, std::vector<Node>& out) : styles_(styles), out_(out) {}

    void page(int number, const PageOf& page, float width) {
        text_ = page.text.get();
        const std::vector<Paragraph>& all = text_->paragraphs;
        figures_.clear();
        skip_.assign(all.size(), false);
        role_.clear();
        for (const Paragraph& p : all) role_.push_back(blockOf(page, p, styles_));
        captionOfTable_.assign(text_->tables.size(), -1);
        findFigures(width, page.height);
        findTableCaptions();

        // Each figure where its caption stands, or before what comes below it.
        std::vector<std::vector<size_t>> before(all.size() + 1);
        for (size_t f = 0; f < figures_.size(); ++f) {
            const Figure& fig = figures_[f];
            size_t at = all.size();
            if (fig.caption >= 0) at = static_cast<size_t>(fig.caption);
            else
                for (size_t i = 0; i < all.size() && at == all.size(); ++i)
                    if (!skip_[i] && all[i].box.top >= fig.box.bottom - 3 && gapAcross(all[i].box, fig.box) < 0) at = i;
            before[at].push_back(f);
        }
        for (size_t i = 0; i <= all.size(); ++i) {
            for (const size_t f : before[i]) putFigure(number, figures_[f]);
            if (i < all.size() && !skip_[i]) put(number, page, i);
        }
    }

private:
    struct Figure {
        gfx::Rect box;
        int caption = -1;
        std::string words;
    };

    void findFigures(float width, float height) {
        const std::vector<Paragraph>& all = text_->paragraphs;
        std::vector<gfx::Rect> parts = figuresOf(*text_, width, height);
        const auto running = [&](size_t i) { return role_[i].role == Role::Header || role_[i].role == Role::Footer; };
        const auto bodyBetween = [&](const gfx::Rect& a, const gfx::Rect& b) {   // what is read stands between them
            const gfx::Rect gap{std::max(a.left, b.left), std::min(a.bottom, b.bottom), std::min(a.right, b.right), std::max(a.top, b.top)};
            return std::any_of(all.begin(), all.end(), [&](const Paragraph& p) { return p.text.size() > 60 && gap.contains(p.box.center().x, p.box.center().y); });
        };
        for (size_t i = 0; i < all.size(); ++i) {
            if (running(i) || captionOf(all[i]) != Caption::Figure) continue;
            const gfx::Rect& cap = all[i].box;
            int nearest = -1;
            float least = 60;
            for (size_t k = 0; k < parts.size(); ++k) {
                if (gapAcross(parts[k], cap) >= 0) continue;
                // Captions stand below more often than above.
                const float d = parts[k].center().y < cap.center().y ? std::max(0.0f, cap.top - parts[k].bottom) : std::max(0.0f, parts[k].top - cap.bottom) + 15;
                if (d < least && !bodyBetween(parts[k], cap)) {
                    least = d;
                    nearest = static_cast<int>(k);
                }
            }
            Figure f;
            f.caption = static_cast<int>(i);
            if (nearest >= 0) {
                f.box = parts[static_cast<size_t>(nearest)];
                const bool above = f.box.center().y < cap.center().y;
                parts.erase(parts.begin() + nearest);
                // The rest of it: what is near, on the same side of the caption.
                for (bool more = true; more;) {
                    more = false;
                    for (size_t k = 0; k < parts.size(); ++k) {
                        const gfx::Rect& o = parts[k];
                        if ((o.center().y < cap.center().y) != above) continue;
                        const float down = gapDown(f.box, o), across = gapAcross(f.box, o);
                        if (!((across < 0 && down < 30) || (down < 0 && across < 40)) || bodyBetween(f.box, o)) continue;
                        // Not over another column than the caption's.
                        if (cap.width() > 0.3f * width && cap.width() < 0.6f * width && gapAcross(o, cap) >= 0) continue;
                        f.box = f.box.join(o);
                        parts.erase(parts.begin() + static_cast<std::ptrdiff_t>(k));
                        more = true;
                        break;
                    }
                }
            } else {   // drawn in a way that leaves no trace: the room above the caption
                float top = 0;
                for (size_t k = 0; k < all.size(); ++k)
                    if (k != i && gapAcross(all[k].box, cap) < 0 && all[k].box.bottom <= cap.top + 1) top = std::max(top, all[k].box.bottom);
                if (cap.top - top < 60 || top <= 0) continue;
                f.box = {cap.left, top + 4, cap.right, cap.top - 4};
            }
            figures_.push_back(std::move(f));
        }
        for (const gfx::Rect& r : parts) {
            const bool picture = std::any_of(text_->pictures.begin(), text_->pictures.end(), [&](const Collected::Picture& p) { return r.contains(p.box.center().x, p.box.center().y); });
            // Rules and marks at the page's edges are its dress.
            if (r.bottom < height * 0.08f || r.top > height * 0.93f) continue;
            if (picture ? r.width() >= 40 && r.height() >= 40 : r.width() >= 100 && r.height() >= 80) figures_.push_back({r, -1, {}});
        }
        // The words in them, and those that stand around a plot.
        for (Figure& f : figures_)
            for (int round = 0; round < 2; ++round)
                for (size_t i = 0; i < all.size(); ++i) {
                    const Paragraph& p = all[i];
                    if (skip_[i] || static_cast<int>(i) == f.caption || captionOf(p) != Caption::None) continue;
                    const bool inside = f.box.contains(p.box.center().x, p.box.center().y) && p.box.width() <= f.box.width() * 1.1f;
                    const bool label = p.table < 0 && p.text.size() < 40 && p.size <= styles_.body && role_[i].role != Role::Heading && !p.item && gapAcross(p.box, f.box) < 12 && gapDown(p.box, f.box) < 12 &&
                                       (p.size < styles_.body * 0.95f || std::none_of(p.text.begin(), p.text.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }));
                    if (!inside && !label) continue;
                    skip_[i] = true;
                    f.box = f.box.join(p.box);
                    f.words += (f.words.empty() ? "" : "\n") + p.text;
                }
    }

    void findTableCaptions() {
        const std::vector<Paragraph>& all = text_->paragraphs;
        for (size_t i = 0; i < all.size(); ++i) {
            if (skip_[i] || captionOf(all[i]) != Caption::Table) continue;
            int nearest = -1;
            float least = 50;
            for (size_t t = 0; t < text_->tables.size(); ++t) {
                const gfx::Rect& box = text_->tables[t].box;
                if (captionOfTable_[t] >= 0 || gapAcross(box, all[i].box) >= 0) continue;
                const float d = box.center().y > all[i].box.center().y ? std::max(0.0f, box.top - all[i].box.bottom) : std::max(0.0f, all[i].box.top - box.bottom) + 15;
                if (d < least) {
                    least = d;
                    nearest = static_cast<int>(t);
                }
            }
            if (nearest < 0) continue;
            // Only where the table itself will be put.
            if (std::none_of(all.begin(), all.end(), [&](const Paragraph& p) { return p.table == nearest; })) continue;
            captionOfTable_[static_cast<size_t>(nearest)] = static_cast<int>(i);
            skip_[i] = true;
        }
    }

    void putFigure(int number, Figure& f) {
        Node n;
        n.kind = Node::Kind::Figure;
        n.text = std::move(f.words);
        if (f.caption >= 0) {
            n.caption = text_->paragraphs[static_cast<size_t>(f.caption)].text;
            skip_[static_cast<size_t>(f.caption)] = true;
        }
        n.places.push_back({number, f.box});
        out_.push_back(std::move(n));
    }

    /// At the foot of its column, small, and begun by what it is referred to by.
    bool isNote(const PageOf& page, size_t i) const {
        const Paragraph& p = text_->paragraphs[i];
        if (p.size > styles_.body * 0.93f || p.box.top < page.height * 0.45f || p.text.empty()) return false;
        const char32_t c = firstOf(p.text);
        if (!((c >= '0' && c <= '9') || c == '*' || c == 0x2020 || c == 0x2021 || c == 0xA7 || c == 0xB9 || c == 0xB2 || c == 0xB3)) return false;
        for (size_t k = i + 1; k < text_->paragraphs.size(); ++k) {
            const Paragraph& o = text_->paragraphs[k];
            if (o.column == p.column && o.box.top > p.box.top && o.size > styles_.body * 0.95f && role_[k].role != Role::Footer) return false;
        }
        return true;
    }

    /// "2.3.1 Results": how many numbers.
    static int numbered(const std::string& s) {
        int depth = 0;
        size_t i = 0;
        while (i < s.size() && isDigit(s[i])) {
            while (i < s.size() && isDigit(s[i])) ++i;
            ++depth;
            if (i < s.size() && s[i] == '.') ++i;
        }
        return depth && i < s.size() && s[i] == ' ' ? depth : 0;
    }

    void put(int number, const PageOf& page, size_t i) {
        const Paragraph& p = text_->paragraphs[i];
        const Block is = role_[i];
        if (is.role == Role::Header || is.role == Role::Footer || p.text.empty()) return;
        const bool edge = p.box.bottom < page.height * 0.11f || p.box.top > page.height * 0.89f;
        if (edge && p.text.size() < 12 && std::none_of(p.text.begin(), p.text.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c & 0x80); })) return;   // its number
        Node n;
        n.places.push_back({number, p.box});
        switch (is.role) {
        case Role::Heading: {
            n.kind = Node::Kind::Section;
            n.text = p.text;
            n.level = is.level;
            const int depth = numbered(p.text);
            if (depth == 1) chapter_ = is.level;
            else if (depth > 1 && chapter_) n.level = std::min(chapter_ + depth - 1, 6);
            open_ = -1;
            break;
        }
        case Role::Item:
            n.kind = Node::Kind::Item;
            n.text = unmarked(p.text, n.mark);
            open_ = static_cast<int>(out_.size());
            break;
        case Role::Table: {
            if (p.table >= static_cast<int>(text_->tables.size())) return;
            const Table& t = text_->tables[static_cast<size_t>(p.table)];
            n.kind = Node::Kind::Table;
            n.places[0].box = t.box;
            if (const int c = captionOfTable_[static_cast<size_t>(p.table)]; c >= 0) n.caption = text_->paragraphs[static_cast<size_t>(c)].text;
            for (const auto& row : t.rows) {
                n.rows.emplace_back();
                for (const Table::Cell& c : row) n.rows.back().push_back({c.text, c.across, c.down, false});
            }
            break;
        }
        default:
            if (isNote(page, i)) {
                n.kind = Node::Kind::Note;
                n.text = p.text;
                break;
            }
            if (goesOn(number, p)) {
                Node& before = out_[static_cast<size_t>(open_)];
                joinLine(before.text, p.text);
                before.places.push_back(n.places[0]);
                column_ = p.column;
                return;
            }
            n.text = p.text;
            open_ = static_cast<int>(out_.size());
        }
        if (open_ == static_cast<int>(out_.size())) {
            size_ = p.size;
            column_ = p.column;
        }
        out_.push_back(std::move(n));
    }

    /// Whether this is the rest of a paragraph that broke off in the column or on the page before.
    bool goesOn(int number, const Paragraph& p) const {
        if (open_ < 0) return false;
        const Node& before = out_[static_cast<size_t>(open_)];
        if (before.text.empty() || p.text.find('\n') != std::string::npos || std::fabs(p.size - size_) > 0.1f * size_) return false;
        if (before.places.back().page == number && column_ == p.column) return false;
        const char last = before.text.back();
        const bool divided = last == '-', ended = last == '.' || last == '!' || last == '?' || last == ':' || last == ';';
        return divided || (!ended && isLower(firstOf(p.text)));
    }

    const Styles& styles_;
    std::vector<Node>& out_;
    const PageText* text_ = nullptr;
    std::vector<Figure> figures_;
    std::vector<bool> skip_;       // paragraphs that are part of something else
    std::vector<Block> role_;
    std::vector<int> captionOfTable_;
    int open_ = -1;                // in out_: the paragraph that may go on
    int column_ = 0;
    float size_ = 0;
    int chapter_ = 0;              // the level of a heading numbered with one number
};

/// Sections with what is under them, items in lists.
void nest(std::vector<Node>& flat, size_t& at, Node& into) {
    while (at < flat.size()) {
        Node& n = flat[at];
        if (n.kind == Node::Kind::Section) {
            if (into.kind == Node::Kind::Section && n.level <= into.level) return;
            ++at;
            Node section = std::move(n);
            nest(flat, at, section);
            into.children.push_back(std::move(section));
        } else if (n.kind == Node::Kind::Item) {
            Node list;
            list.kind = Node::Kind::List;
            list.places = n.places;
            for (; at < flat.size() && flat[at].kind == Node::Kind::Item; ++at) {
                if (!list.children.empty() && flat[at].level == 0 && flat[at].mark == "1") break;   // another begins
                list.children.push_back(std::move(flat[at]));
            }
            into.children.push_back(std::move(list));
        } else {
            into.children.push_back(std::move(n));
            ++at;
        }
    }
}

// ---- Markdown ---------------------------------------------------------------

std::string escaped(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '*' || c == '_' || c == '`' || c == '\\' || c == '<' || c == '[' || c == ']') out.push_back('\\');
        if (i == 0 && (c == '#' || c == '>' || c == '+' || c == '-')) out.push_back('\\');
        if (c == '\n') out += "  ";   // rows of what stands wide apart keep their lines
        out.push_back(c == '\t' ? ' ' : c);
    }
    return out;
}

/// On one line.
std::string flat(std::string s) {
    for (char& c : s) if (c == '\n' || c == '\t') c = ' ';
    return s;
}

class Writer {
public:
    explicit Writer(const std::function<std::string(const Node&)>& link) : link_(link) {}

    void write(const Node& n) {
        switch (n.kind) {
        case Node::Kind::Section:
            next();
            out.append(static_cast<size_t>(std::clamp(n.level, 1, 6)), '#');
            out += ' ' + escaped(flat(n.text));
            break;
        case Node::Kind::List: {
            next();
            bool first = true;
            for (const Node& i : n.children) {
                if (!std::exchange(first, false)) out.push_back('\n');
                out.append(static_cast<size_t>(std::clamp(i.level, 0, 20)) * 3, ' ');
                out += (i.mark.empty() ? "- " : i.mark + ". ") + escaped(flat(i.text));
            }
            return;
        }
        case Node::Kind::Table: table(n); break;
        case Node::Kind::Figure:
            next();
            out += "![" + escaped(flat(!n.caption.empty() ? n.caption : n.alt)) + "](" + link_(n) + ")";
            break;
        case Node::Kind::Quote:
            next();
            out += "> " + escaped(flat(n.text));
            break;
        case Node::Kind::Code:
            next();
            out += "```\n" + n.text + "\n```";
            break;
        case Node::Kind::Formula:
            next();
            out += escaped(flat(n.alt.empty() ? n.text : n.alt));
            break;
        default:
            if (n.text.empty()) break;
            next();
            out += escaped(n.text);
        }
        for (const Node& c : n.children) write(c);
    }

    std::string out;

private:
    void next() { if (!out.empty()) out += "\n\n"; }

    void table(const Node& n) {
        if (!n.caption.empty()) {
            next();
            out += escaped(flat(n.caption));
        }
        next();
        for (size_t r = 0; r < n.rows.size(); ++r) {
            out += r ? "\n|" : "|";
            for (const Node::Cell& c : n.rows[r]) {
                out.push_back(' ');
                for (const char ch : c.text) {
                    if (ch == '|') out += "\\|";
                    else if (ch == '\n') out += "<br>";
                    else out.push_back(ch);
                }
                out += " |";
            }
            if (r) continue;
            out += "\n|";
            for (size_t c = 0; c < n.rows[r].size(); ++c) out += " --- |";
        }
    }

    const std::function<std::string(const Node&)>& link_;
};

} // namespace

const char* nameOf(Node::Kind k) {
    switch (k) {
    case Node::Kind::Document: return "document";
    case Node::Kind::Section: return "section";
    case Node::Kind::List: return "list";
    case Node::Kind::Item: return "item";
    case Node::Kind::Table: return "table";
    case Node::Kind::Figure: return "figure";
    case Node::Kind::Note: return "note";
    case Node::Kind::Quote: return "quote";
    case Node::Kind::Code: return "code";
    case Node::Kind::Formula: return "formula";
    default: return "paragraph";
    }
}

void joinLine(std::string& text, std::string_view more) {
    if (more.empty()) return;
    if (!text.empty()) {
        const std::u32string before = fromUtf8(std::string_view(text).substr(text.size() > 16 ? text.size() - 16 : 0));
        const size_t k = before.size();
        if (k > 1 && (before[k - 1] == '-' || before[k - 1] == 0x2010) && isLetter(before[k - 2]) && isLower(firstOf(more))) text.resize(text.size() - (before[k - 1] == '-' ? 1 : 3));
        else text.push_back(' ');
    }
    text += more;
}

Article readArticle(Document& doc, const std::vector<int>& pages, const TextOfPage& textOf, const Styles& styles, bool useTags) {
    Article out;
    out.root.kind = Node::Kind::Document;
    std::vector<Node> flat;
    out.tagged = useTags && readTags(doc, pages, textOf, flat);
    if (!out.tagged) {
        Setting setting(styles, flat);
        for (const int n : pages) {
            const std::shared_ptr<const PageText> text = textOf(n);
            if (!text || static_cast<size_t>(n) >= doc.pages().size()) break;
            const Page& page = doc.pages()[static_cast<size_t>(n)];
            setting.page(n, {text, page.height()}, page.width());
        }
    }
    size_t at = 0;
    nest(flat, at, out.root);
    return out;
}

Node articleOfPage(const PageOf& page, float width, const Styles& styles) {
    Node root;
    root.kind = Node::Kind::Document;
    if (!page.text) return root;
    std::vector<Node> flat;
    Setting(styles, flat).page(0, page, width);
    size_t at = 0;
    nest(flat, at, root);
    return root;
}

std::string markdown(const Node& root,const std::function<std::string(const Node& figure)>& link) {
    Writer w(link);
    w.write(root);
    return std::move(w.out);
}

} // namespace bro::pdf::read
