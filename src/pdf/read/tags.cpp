// A document by its tags: the structure tree, whose elements name the marked
// parts of the pages' contents that they are of.

#include "pdf/read/article.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace bro::pdf::read {

namespace {

constexpr int kDeepest = 100;
constexpr size_t kMostElements = 2'000'000;

/// What one marked part of a page says.
struct Piece {
    std::string text;
    std::string rows;      // the same with its lines apart
    gfx::Rect box;
    bool any = false;      // `box` is of something
    int firstLine = -1, lastLine = -1;
    float left = 0, right = 0, size = 0;   // where its first word begins and its last ends
    bool used = false;
};
using Key = std::tuple<int, int, int>;   // page, the form's stream (0: the page's own contents), id

enum class Is : uint8_t { Group, Inline, Paragraph, Heading, List, ListItem, Label, Table, Figure, Formula, Code, Quote, Note, Caption, Artifact };

Is roleOf(const std::string& s) {
    static const std::unordered_map<std::string, Is> all = {
        {"P", Is::Paragraph}, {"H", Is::Heading}, {"H1", Is::Heading}, {"H2", Is::Heading}, {"H3", Is::Heading}, {"H4", Is::Heading}, {"H5", Is::Heading},
        {"H6", Is::Heading}, {"Title", Is::Heading}, {"L", Is::List}, {"LI", Is::ListItem}, {"TOCI", Is::Paragraph}, {"Lbl", Is::Label}, {"Table", Is::Table},
        {"Figure", Is::Figure}, {"Formula", Is::Formula}, {"Code", Is::Code}, {"BlockQuote", Is::Quote}, {"Note", Is::Note}, {"FENote", Is::Note},
        {"Caption", Is::Caption}, {"Artifact", Is::Artifact}, {"Span", Is::Inline}, {"Quote", Is::Inline}, {"Reference", Is::Inline}, {"BibEntry", Is::Paragraph},
        {"Link", Is::Inline}, {"Annot", Is::Inline}, {"Form", Is::Inline}, {"Em", Is::Inline}, {"Strong", Is::Inline}, {"Sub", Is::Inline}, {"Ruby", Is::Inline},
        {"RB", Is::Inline}, {"RT", Is::Inline}, {"RP", Is::Inline}, {"Warichu", Is::Inline}, {"WT", Is::Inline}, {"WP", Is::Inline}};
    if (const auto it = all.find(s); it != all.end()) return it->second;
    if (s.size() > 1 && s[0] == 'H' && std::all_of(s.begin() + 1, s.end(), [](char c) { return c >= '0' && c <= '9'; })) return Is::Heading;
    return Is::Group;
}

class Tags {
public:
    Tags(Document& doc, std::vector<Node>& out) : doc_(doc), out_(out) {}

    bool read(const std::vector<int>& pages, const TextOfPage& textOf) {
        const Object root = doc_.at(doc_.catalog(), "StructTreeRoot");
        if (!root.isDict() || root.dict()["K"].isNull() || doc_.at(doc_.at(doc_.catalog(), "MarkInfo"), "Suspects").boolean()) return false;
        roles_ = doc_.at(root, "RoleMap");
        size_t marked = 0, all = 0, seen = 0;
        for (const int page : pages) {
            const std::shared_ptr<const PageText> t = textOf(page);
            if (!t) break;
            take(page, *t, marked, all);
            // A file without good tags is not read to its end for them.
            if (++seen == 8 && marked * 10 < all * 8) return false;
        }
        if (!all || marked * 10 < all * 8) return false;
        kids(root.dict()["K"], -1, 0);
        flush();
        size_t used = 0;
        for (const auto& [key, piece] : pieces_) used += piece.used ? piece.text.size() : 0;
        return used * 10 >= all * 8;
    }

private:
    /// The words of a page by the marks they are under.
    void take(int page, const PageText& t, size_t& marked, size_t& all) {
        const auto pieceOf = [&](int mark) -> Piece* {
            if (mark < 0 || mark >= static_cast<int>(t.marks.size())) return nullptr;
            const Mark& m = t.marks[static_cast<size_t>(mark)];
            return &pieces_[{page, m.stream, m.id}];
        };
        const auto grow = [](Piece& p, const gfx::Rect& r) {
            p.box = p.any ? gfx::Rect{std::min(p.box.left, r.left), std::min(p.box.top, r.top), std::max(p.box.right, r.right), std::max(p.box.bottom, r.bottom)} : r;
            p.any = true;
        };
        for (size_t l = 0; l < t.lines.size(); ++l)
            for (const int w : t.lines[l].words) {
                const Word& word = t.words[static_cast<size_t>(w)];
                if (word.mark == kArtifact) continue;
                all += word.text.size();
                Piece* const p = pieceOf(word.mark);
                if (!p) continue;
                marked += word.text.size();
                if (p->firstLine < 0) {
                    p->firstLine = static_cast<int>(l);
                    p->left = word.box.left;
                    p->text = p->rows = word.text;
                } else if (p->lastLine == static_cast<int>(l)) {
                    const bool apart = word.leftward || word.box.left - p->right > 0.17f * word.size;
                    p->text += (apart ? " " : "") + word.text;
                    p->rows += (apart ? " " : "") + word.text;
                } else {
                    joinLine(p->text, word.text);
                    p->rows += '\n' + word.text;
                }
                p->lastLine = static_cast<int>(l);
                p->right = word.box.right;
                p->size = word.size;
                grow(*p, word.box);
            }
        for (size_t i = 0; i < t.marks.size(); ++i)
            if (t.marks[i].drawn) grow(*pieceOf(static_cast<int>(i)), t.marks[i].box);
    }

    std::string roleName(const Object& e) {
        std::string s = doc_.at(e, "S").text();
        for (int i = 0; i < 10; ++i) {
            const Object to = doc_.at(roles_, s);
            if (!to.isName() || to.text() == s) break;
            s = to.text();
        }
        return s;
    }
    int pageFor(const Object& e, int other) {
        const Object& pg = e.dict()["Pg"];
        return pg.isRef() ? doc_.pageOf(pg.ref()) : other;
    }
    std::string words(const Object& e, const char* key) { return textString(doc_.at(e, key).text()); }

    /// An attribute, of whichever owner.
    Object attribute(const Object& e, const char* key) {
        const Object a = doc_.at(e, "A");
        if (a.isDict() || a.isStream()) return doc_.at(a, key);
        for (const Object& i : a.items())
            if (const Object one = doc_.resolve(i); one.dict().has(key)) return doc_.at(one, key);
        return {};
    }

    /// Whether to go into an element: not twice, not for ever.
    bool enter(const Object& raw, int depth) {
        if (depth > kDeepest || ++count_ > kMostElements || (!(count_ & 255) && doc_.budget.spent())) return false;
        return !raw.isRef() || seen_.insert(raw.ref().num).second;
    }

    // ---- What an element says --------------------------------------------------

    struct Said {
        std::string text, rows;
        std::vector<Place> places;
        int page = -1, line = -1;    // of its last word
        float right = 0, size = 0;
    };

    void place(Said& to, int page, const gfx::Rect& r) {
        if (!to.places.empty() && to.places.back().page == page) {
            gfx::Rect& b = to.places.back().box;
            // Down the same column; what goes on at the top of another is a part of its own.
            if (r.top > b.top - 2 * std::max(to.size, 8.0f)) {
                b = {std::min(b.left, r.left), std::min(b.top, r.top), std::max(b.right, r.right), std::max(b.bottom, r.bottom)};
                return;
            }
        }
        to.places.push_back({page, r});
    }

    void leaf(int page, int stream, int id, Said& to, bool silent) {
        const auto it = pieces_.find({page, stream, id});
        if (it == pieces_.end() || it->second.used) return;
        Piece& p = it->second;
        p.used = true;
        if (p.any) place(to, page, p.box);
        if (p.text.empty() || silent) return;
        const bool on = to.page == page && to.line == p.firstLine;
        if (on) {
            const char* const between = p.left - to.right > 0.17f * p.size || p.left < to.right - p.size ? " " : "";
            to.text += between + p.text;
            to.rows += between + p.rows;
        } else {
            joinLine(to.text, p.text);
            to.rows += (to.rows.empty() ? "" : "\n") + p.rows;
        }
        to.page = page;
        to.line = p.lastLine;
        to.right = p.right;
        to.size = p.size;
    }

    /// All that is in an element. Figures and formulas within it are put by,
    /// to come behind it.
    void gather(const Object& kid, int page, int depth, Said& to, bool silent) {
        const Object o = doc_.resolve(kid);
        if (o.isInt()) return leaf(page, 0, o.integer(), to, silent);
        if (o.isArray()) {
            for (const Object& k : o.items()) gather(k, page, depth, to, silent);
            return;
        }
        if (!o.isDict()) return;
        page = pageFor(o, page);
        const Object type = doc_.at(o, "Type");
        if (type.isName("MCR")) return leaf(page, o.dict()["Stm"].ref().num, doc_.at(o, "MCID").integer(-1), to, silent);
        if (type.isName("OBJR") || !enter(kid, depth)) return;
        const Is is = roleOf(roleName(o));
        if (is == Is::Artifact) return;
        if (is == Is::Figure) {
            figure(o, page, depth, within_);
            return;
        }
        const std::string own = words(o, "ActualText");
        if (!own.empty() && !silent) {
            Said unheard;
            gather(o.dict()["K"], page, depth + 1, unheard, true);
            for (const Place& p : unheard.places) place(to, p.page, p.box);
            if (unheard.places.empty()) return;   // on none of the pages that are read
            const char* const between = to.text.empty() || to.text.back() == ' ' ? "" : " ";
            to.text += between + own;
            to.rows += between + own;
            to.line = -1;
            return;
        }
        gather(o.dict()["K"], page, depth + 1, to, silent);
    }

    // ---- Elements as nodes -------------------------------------------------------

    void put(Node&& n) {
        if (!caption_.text.empty()) {   // one that stood before what it is of
            if (n.kind == Node::Kind::Table || n.kind == Node::Kind::Figure) {
                if (n.caption.empty()) n.caption = std::move(caption_.text);
                else out_.push_back(paragraph(std::move(caption_)));
            } else {
                out_.push_back(paragraph(std::move(caption_)));
            }
            caption_ = {};
        }
        out_.push_back(std::move(n));
        flushWithin();
    }
    void flushWithin() {
        for (Node& f : within_) {
            if (f.caption.empty()) f.caption = std::exchange(caption_, Said{}).text;
            out_.push_back(std::move(f));
        }
        within_.clear();
    }
    void flush() {
        flushLoose();
        flushWithin();
        if (!caption_.text.empty()) out_.push_back(paragraph(std::move(caption_)));
        caption_ = {};
    }
    static Node paragraph(Said&& s) {
        Node n;
        n.text = std::move(s.text);
        n.places = std::move(s.places);
        return n;
    }
    /// Text that is in a group itself, with no paragraph around it.
    void flushLoose() {
        if (loose_.text.empty()) return;
        Said s = std::move(loose_);
        loose_ = {};
        put(paragraph(std::move(s)));
    }

    void figure(const Object& e, int page, int depth, std::vector<Node>& to) {
        Node n;
        n.kind = Node::Kind::Figure;
        n.alt = words(e, "Alt");
        Said s;
        const Object k = doc_.at(e, "K");
        const auto each = [&](const Object& kid) {
            const Object o = doc_.resolve(kid);
            if (o.isDict() && roleOf(roleName(o)) == Is::Caption && enter(kid, depth)) {
                Said c;
                gather(o.dict()["K"], pageFor(o, page), depth + 1, c, false);
                n.caption = std::move(c.text);
            } else {
                gather(kid, page, depth + 1, s, false);
            }
        };
        if (k.isArray()) for (const Object& kid : k.items()) each(kid);
        else each(e.dict()["K"]);
        n.text = std::move(s.text);
        n.places = std::move(s.places);
        // The file may say itself how large it is, and that its caption is not in it.
        const std::vector<double> b = doc_.numbers(attribute(e, "BBox"));
        const int on = n.places.empty() ? -1 : n.places[0].page;
        if (b.size() >= 4 && on >= 0 && static_cast<size_t>(on) < doc_.pages().size()) {
            const auto f = [&](size_t i) { return static_cast<float>(std::clamp(b[i], -1e6, 1e6)); };
            const Page& p = doc_.pages()[static_cast<size_t>(on)];
            const gfx::Rect r = p.toTopLeft().map(gfx::Rect{f(0), f(1), f(2), f(3)}.sorted()).intersect({0, 0, p.width(), p.height()});
            if (r.width() > 4 && r.height() > 4) n.places = {{on, r}};
        }
        if (!n.places.empty()) to.push_back(std::move(n));
    }

    void table(const Object& e, int page, int depth) {
        Node n;
        n.kind = Node::Kind::Table;
        Said whole;
        std::vector<int> under;   // rows that a cell above still takes, by column
        const auto row = [&](const Object& r, int at) {
            const Object cells = doc_.at(r, "K");
            const std::vector<Object> one{r.dict()["K"]};
            std::vector<Node::Cell> made;
            const auto covered = [&] {
                while (made.size() < under.size() && under[made.size()] > 0) {
                    --under[made.size()];
                    made.push_back({"", 0, 0, false});
                }
            };
            for (const Object& c : cells.isArray() ? cells.items() : one) {
                const Object cell = doc_.resolve(c);
                if (!cell.isDict() || !enter(c, depth + 2)) continue;
                covered();
                Said s;
                gather(cell.dict()["K"], pageFor(cell, at), depth + 3, s, false);
                for (const Place& p : s.places) place(whole, p.page, p.box);
                Node::Cell out;
                out.header = roleName(cell) == "TH";
                out.text = std::move(s.text);
                out.across = std::clamp(attribute(cell, "ColSpan").integer(1), 1, 1000);
                out.down = std::clamp(attribute(cell, "RowSpan").integer(1), 1, 100'000);
                const int across = out.across, down = out.down;
                const size_t from = made.size();
                made.push_back(std::move(out));
                for (int i = 1; i < across; ++i) made.push_back({"", 0, 0, false});
                if (under.size() < made.size()) under.resize(made.size(), 0);
                for (size_t i = from; i < made.size(); ++i) under[i] = std::max(under[i], down - 1);
                if (made.size() > 10'000) break;
            }
            covered();
            if (!made.empty()) n.rows.push_back(std::move(made));
        };
        const std::function<void(const Object&, int, int)> rows = [&](const Object& kid, int at, int level) {
            const Object o = doc_.resolve(kid);
            if (o.isArray()) {
                for (const Object& k : o.items()) rows(k, at, level);
                return;
            }
            if (!o.isDict() || level > 4 || !enter(kid, depth)) return;
            at = pageFor(o, at);
            const std::string role = roleName(o);
            if (role == "TR") row(o, at);
            else if (role == "Caption") {
                Said c;
                gather(o.dict()["K"], at, depth + 1, c, false);
                n.caption = std::move(c.text);
            } else rows(o.dict()["K"], at, level + 1);
        };
        rows(e.dict()["K"], page, 0);
        size_t widest = 0;
        bool any = false;
        for (const auto& r : n.rows) {
            widest = std::max(widest, r.size());
            for (const Node::Cell& c : r) any = any || !c.text.empty();
        }
        if (!any || widest * n.rows.size() > 2'000'000) return;
        for (auto& r : n.rows) r.resize(widest);
        n.places = std::move(whole.places);
        put(std::move(n));
    }

    void list(const Object& kid, int page, int depth, int level) {
        const Object o = doc_.resolve(kid);
        if (o.isArray()) {
            for (const Object& k : o.items()) list(k, page, depth, level);
            return;
        }
        if (!o.isDict() || doc_.at(o, "Type").isName("MCR") || !enter(kid, depth)) return;
        page = pageFor(o, page);
        const Is is = roleOf(roleName(o));
        if (is != Is::ListItem) {
            if (is == Is::List) list(o.dict()["K"], page, depth + 1, level + 1);
            else element(o, is, roleName(o), page, depth);
            return;
        }
        Node n;
        n.kind = Node::Kind::Item;
        n.level = std::min(level, 20);
        Said label, body;
        std::vector<std::pair<Object, int>> inner;   // lists in it, which come behind its words
        const std::function<void(const Object&, int, int)> parts = [&](const Object& raw, int at, int deep) {
            const Object p = doc_.resolve(raw);
            if (p.isArray()) {
                for (const Object& k : p.items()) parts(k, at, deep);
                return;
            }
            const Is role = p.isDict() && !doc_.at(p, "Type").isName("MCR") ? roleOf(roleName(p)) : Is::Inline;
            if (role == Is::List) inner.emplace_back(raw, pageFor(p, at));
            else if (role == Is::Label && enter(raw, depth + 1)) gather(p.dict()["K"], pageFor(p, at), depth + 2, label, false);
            else if (role == Is::Group && deep < 6 && enter(raw, depth + 1)) parts(p.dict()["K"], pageFor(p, at), deep + 1);   // LBody
            else gather(raw, at, depth + 2, body, false);
        };
        parts(o.dict()["K"], page, 0);
        n.places = label.places;
        for (const Place& p : body.places) n.places.push_back(p);
        if (n.places.size() > 1 && n.places[0].page == n.places[1].page && std::fabs(n.places[0].box.top - n.places[1].box.top) < 20) {
            n.places[1].box = n.places[0].box.join(n.places[1].box);
            n.places.erase(n.places.begin());
        }
        for (const char c : label.text) if (c >= '0' && c <= '9') n.mark.push_back(c);
        n.text = std::move(body.text);
        if (n.text.empty()) std::swap(n.text, label.text);
        if (!n.text.empty()) put(std::move(n));
        for (const auto& [raw, at] : inner) {
            const Object l = doc_.resolve(raw);
            if (enter(raw, depth + 1)) list(l.dict()["K"], at, depth + 2, level + 1);
        }
    }

    void element(const Object& e, Is is, const std::string& role, int page, int depth) {
        const Object& inside = e.dict()["K"];
        if (is == Is::Artifact) return;
        if (is == Is::Group && words(e, "ActualText").empty()) {
            const int section = role == "Sect" || role == "Art" ? 1 : 0;
            flushLoose();
            sections_ += section;
            kids(inside, page, depth + 1);
            flushLoose();
            sections_ -= section;
            return;
        }
        if (is == Is::Inline || is == Is::Label) {
            gather(inside, page, depth + 1, loose_, false);
            return;
        }
        flushLoose();
        if (is == Is::Table) return table(e, page, depth);
        if (is == Is::List || is == Is::ListItem) return list(inside, page, depth + 1, 0);
        if (is == Is::Figure) {
            std::vector<Node> one;
            figure(e, page, depth, one);
            for (Node& n : one) put(std::move(n));
            return;
        }
        Said s;
        const std::string own = words(e, "ActualText");
        gather(inside, page, depth + 1, s, !own.empty());
        if (!own.empty() && !s.places.empty()) s.text = s.rows = own;
        if (is == Is::Caption) {
            // Of what stands right before it, or else of what comes.
            if (!out_.empty() && (out_.back().kind == Node::Kind::Figure || out_.back().kind == Node::Kind::Table) && out_.back().caption.empty() && within_.empty())
                out_.back().caption = std::move(s.text);
            else caption_ = std::move(s);
            return;
        }
        Node n;
        n.alt = words(e, "Alt");
        switch (is) {
        case Is::Heading:
            n.kind = Node::Kind::Section;
            n.level = role == "Title" ? 1 : role.size() > 1 ? std::clamp(std::atoi(role.c_str() + 1), 1, 20) : std::max(1, sections_);
            break;
        case Is::Formula: n.kind = Node::Kind::Formula; break;
        case Is::Code: n.kind = Node::Kind::Code; break;
        case Is::Quote: n.kind = Node::Kind::Quote; break;
        case Is::Note: n.kind = Node::Kind::Note; break;
        default: break;
        }
        n.text = std::move(is == Is::Code ? s.rows : s.text);
        n.places = std::move(s.places);
        if (n.text.empty() && (n.alt.empty() || n.places.empty())) {
            flushWithin();   // a paragraph around nothing but a figure
            return;
        }
        put(std::move(n));
    }

    void kids(const Object& kid, int page, int depth) {
        const Object o = doc_.resolve(kid);
        if (o.isArray()) {
            for (const Object& k : o.items()) kids(k, page, depth);
            return;
        }
        if (o.isInt()) return leaf(page, 0, o.integer(), loose_, false);
        if (!o.isDict()) return;
        page = pageFor(o, page);
        const Object type = doc_.at(o, "Type");
        if (type.isName("MCR")) return leaf(page, o.dict()["Stm"].ref().num, doc_.at(o, "MCID").integer(-1), loose_, false);
        if (type.isName("OBJR") || !enter(kid, depth)) return;
        const std::string role = roleName(o);
        element(o, roleOf(role), role, page, depth);
    }

    Document& doc_;
    std::vector<Node>& out_;
    Object roles_;
    std::map<Key, Piece> pieces_;
    std::unordered_set<int> seen_;
    size_t count_ = 0;
    int sections_ = 0;
    Said loose_, caption_;
    std::vector<Node> within_;   // figures inside of what is being gathered
};

} // namespace

bool readTags(Document& doc, const std::vector<int>& pages, const TextOfPage& textOf, std::vector<Node>& out) {
    if (Tags(doc, out).read(pages, textOf)) return true;
    out.clear();
    return false;
}

} // namespace bro::pdf::read
