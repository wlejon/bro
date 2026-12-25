// The solids of a STEP file: its entities, then each solid's faces on their
// surfaces, meshed between their edges and worked out as any other solid is.

#include "cad/files.h"
#include "util/from_chars.h"

#include <cctype>
#include <charconv>
#include <map>
#include <set>
#include <unordered_map>

namespace bro::cad {

namespace {

struct Item {
    enum Kind : uint8_t { None, Ref, Number, Text, Name, List, Entity } kind = None;
    double num = 0;
    int ref = 0;
    std::string text;  // a string, an enumeration's name, or an entity's type
    std::vector<Item> list;

    const Item& operator[](size_t i) const {
        if (i >= list.size()) fail("it has too few values");
        return list[i];
    }
    bool yes() const { return kind == Name && text == "T"; }
};

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s) {}

    // Each instance's entities: one, or the parts of one of several types.
    std::unordered_map<int, std::vector<Item>> run() {
        std::unordered_map<int, std::vector<Item>> all;
        at_ = s_.find("DATA");
        if (s_.compare(0, 9, "ISO-10303") != 0 || at_ == std::string::npos) fail("this is not a STEP file");
        while (at_ < s_.size()) {
            skip();
            if (at_ >= s_.size()) break;
            if (s_[at_] != '#') {
                if (s_.compare(at_, 6, "ENDSEC") == 0 && all.size()) {
                    // Another section of data may follow.
                    at_ = s_.find("DATA", at_);
                    if (at_ == std::string::npos) break;
                }
                past(';');
                continue;
            }
            ++at_;
            const int id = whole();
            skip();
            if (at_ >= s_.size() || s_[at_] != '=') {
                past(';');
                continue;
            }
            ++at_;
            skip();
            std::vector<Item> e;
            if (at_ < s_.size() && s_[at_] == '(') {
                ++at_;
                for (skip(); at_ < s_.size() && s_[at_] != ')'; skip()) e.push_back(value(0));
            } else {
                e.push_back(value(0));
            }
            past(';');
            if (!e.empty()) all.emplace(id, std::move(e));
        }
        return all;
    }

private:
    void skip() {
        while (at_ < s_.size()) {
            if (std::isspace(static_cast<unsigned char>(s_[at_]))) ++at_;
            else if (s_.compare(at_, 2, "/*") == 0) {
                const size_t e = s_.find("*/", at_ + 2);
                at_ = e == std::string::npos ? s_.size() : e + 2;
            } else break;
        }
    }
    void past(char c) {
        for (bool in = false; at_ < s_.size(); ++at_) {
            if (s_[at_] == '\'') in = !in;
            else if (s_[at_] == c && !in) {
                ++at_;
                return;
            }
        }
    }
    int whole() {
        int v = 0;
        const auto r = std::from_chars(s_.data() + at_, s_.data() + s_.size(), v);
        if (r.ec != std::errc()) fail("the STEP file has a number that is not one");
        at_ = static_cast<size_t>(r.ptr - s_.data());
        return v;
    }
    Item value(int deep) {
        if (deep > 60) fail("the STEP file nests too deep");
        skip();
        Item v;
        if (at_ >= s_.size()) fail("the STEP file ends in the middle");
        const char c = s_[at_];
        if (c == '#') {
            ++at_;
            v.kind = Item::Ref;
            v.ref = whole();
        } else if (c == '\'') {
            v.kind = Item::Text;
            for (++at_; at_ < s_.size(); ++at_) {
                if (s_[at_] == '\'') {
                    if (at_ + 1 < s_.size() && s_[at_ + 1] == '\'') ++at_;
                    else break;
                }
                v.text += s_[at_];
            }
            ++at_;
        } else if (c == '.' && at_ + 1 < s_.size() && std::isalpha(static_cast<unsigned char>(s_[at_ + 1]))) {
            v.kind = Item::Name;
            for (++at_; at_ < s_.size() && s_[at_] != '.'; ++at_) v.text += s_[at_];
            ++at_;
        } else if (c == '(') {
            v.kind = Item::List;
            ++at_;
            list(v, deep);
        } else if (c == '$' || c == '*') {
            ++at_;
        } else if (std::isalpha(static_cast<unsigned char>(c)) || c == '!') {
            v.kind = Item::Entity;
            while (at_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[at_])) || s_[at_] == '_' || s_[at_] == '!')) v.text += s_[at_++];
            skip();
            if (at_ < s_.size() && s_[at_] == '(') {
                ++at_;
                list(v, deep);
            }
        } else {
            v.kind = Item::Number;
            if (c == '+') ++at_;
            const auto r = util::from_chars(s_.data() + at_, s_.data() + s_.size(), v.num);
            if (r.ec != std::errc()) fail("the STEP file has a value that is not read");
            at_ = static_cast<size_t>(r.ptr - s_.data());
        }
        return v;
    }
    void list(Item& v, int deep) {
        for (skip(); at_ < s_.size() && s_[at_] != ')'; skip()) {
            if (s_[at_] == ',') {
                ++at_;
                continue;
            }
            v.list.push_back(value(deep + 1));
        }
        ++at_;
    }

    const std::string& s_;
    size_t at_ = 0;
};

class Reader {
public:
    explicit Reader(const std::string& text) : all_(Parser(text).run()) {}

    StepRead run() {
        StepRead r;
        units(r);
        std::vector<int> ids;
        bool sheets = false;
        for (const auto& [id, e] : all_)
            for (const Item& i : e) {
                if (i.text == "MANIFOLD_SOLID_BREP" || i.text == "BREP_WITH_VOIDS" || i.text == "FACETED_BREP") ids.push_back(id);
                sheets = sheets || i.text == "SHELL_BASED_SURFACE_MODEL";
            }
        std::sort(ids.begin(), ids.end());
        std::map<int, size_t> made;
        const std::map<int, int> colored = colors();
        if (sheets) r.warnings.push_back("the file has open surfaces as well; only solids are read");
        for (const int id : ids) {
            const Item& e = all_.at(id)[0];
            std::string name = !e.list.empty() ? e[0].text : "";
            if (name.empty()) name = nameOf(id);
            try {
                const auto color = colored.find(id);
                r.parts.push_back({name, solid(id), color == colored.end() ? -1 : color->second});
                made.emplace(id, r.parts.size() - 1);
            } catch (const std::runtime_error& x) {
                r.warnings.push_back("solid #" + std::to_string(id) + (name.empty() ? "" : " (" + name + ")") + " is left out: " + x.what());
            }
        }
        if (ids.empty()) r.warnings.push_back("the file has no solids");
        try {
            tree(r, made);
        } catch (const std::runtime_error& x) {
            r.nodes.clear();
            r.warnings.push_back(std::string("the assembly is not read, and each part stands where it was drawn: ") + x.what());
        }
        std::vector<char> used(r.parts.size(), 0);
        for (const StepNode& n : r.nodes)
            for (const size_t k : n.bodies) used[k] = 1;
        for (size_t k = 0; k < used.size(); ++k)
            if (!used[k]) r.nodes.push_back({r.parts[k].name, -1, {}, {k}});
        return r;
    }

private:
    // ---- the assembly ----
    struct Use {
        int parent = 0, child = 0;  // product definitions
        Motion place;
        std::string name;  // of this use of it
    };
    static Motion between(const Frame& from, const Frame& to) {
        const auto go = [&](V3 v) { return to.dir(dot(v, from.x), dot(v, from.y), dot(v, from.z)); };
        Motion m;
        m.x = go({1, 0, 0}), m.y = go({0, 1, 0}), m.z = go({0, 0, 1});
        m.t = to.o - go(from.o);
        return m;
    }
    std::string productOf(int def) const {
        const Item* d = find(def, "PRODUCT_DEFINITION");
        if (!d) d = find(def, "PRODUCT_DEFINITION_WITH_ASSOCIATED_DOCUMENTS");
        if (!d || d->list.size() < 3 || (*d)[2].kind != Item::Ref) return "";
        const Item& form = entity((*d)[2])[0];
        const Item* p = form.list.size() > 2 && form[2].kind == Item::Ref ? find(form[2].ref, "PRODUCT") : nullptr;
        if (!p || p->list.size() < 2) return "";
        return (*p)[1].text.empty() ? (*p)[0].text : (*p)[1].text;
    }

    void tree(StepRead& r, const std::map<int, size_t>& made) {
        std::map<int, std::vector<int>> reps, alike;  // a definition's shapes; shapes that are one
        std::map<int, int> relationOf;                // a use's relationship of shapes
        std::map<int, const Item*> uses;
        std::vector<int> defs;
        std::vector<int> order;
        for (const auto& [id, e] : all_) order.push_back(id);
        std::sort(order.begin(), order.end());
        for (const int id : order) {
            const std::vector<Item>& e = all_.at(id);
            if (e.empty()) continue;
            const Item& i = e[0];
            if (i.text == "PRODUCT_DEFINITION" || i.text == "PRODUCT_DEFINITION_WITH_ASSOCIATED_DOCUMENTS") defs.push_back(id);
            if (i.text == "NEXT_ASSEMBLY_USAGE_OCCURRENCE") uses.emplace(id, &i);
            if (i.text == "SHAPE_DEFINITION_REPRESENTATION" || i.text == "CONTEXT_DEPENDENT_SHAPE_REPRESENTATION") {
                const bool whole = i.text[0] == 'S';
                const Item* shape = find(i[whole ? 0 : 1].ref, "PRODUCT_DEFINITION_SHAPE");
                if (!shape || shape->list.size() < 3) continue;
                if (whole) reps[(*shape)[2].ref].push_back(i[1].ref);
                else relationOf[(*shape)[2].ref] = i[0].ref;
            }
            const Item* rel = find(id, "REPRESENTATION_RELATIONSHIP");
            if (!rel || rel->list.size() < 4) rel = find(id, "SHAPE_REPRESENTATION_RELATIONSHIP");
            if (rel && rel->list.size() >= 4 && !find(id, "REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION")) {
                alike[(*rel)[2].ref].push_back((*rel)[3].ref);
                alike[(*rel)[3].ref].push_back((*rel)[2].ref);
            }
        }
        // All the shapes that say what a definition looks like.
        const auto shapesOf = [&](int def) {
            std::vector<int> all;
            if (const auto it = reps.find(def); it != reps.end()) all = it->second;
            for (size_t i = 0; i < all.size(); ++i)
                if (const auto it = alike.find(all[i]); it != alike.end())
                    for (const int k : it->second)
                        if (std::find(all.begin(), all.end(), k) == all.end()) all.push_back(k);
            return all;
        };
        std::multimap<int, Use> under;
        std::map<int, bool> isUsed;
        for (const auto& [id, u] : uses) {
            Use one;
            one.parent = (*u)[3].ref;
            one.child = (*u)[4].ref;
            one.name = (*u)[1].text;
            isUsed[one.child] = true;
            const auto rel = relationOf.find(id);
            const Item* by = rel == relationOf.end() ? nullptr : find(rel->second, "REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION");
            const Item* two = by ? find(rel->second, "REPRESENTATION_RELATIONSHIP") : nullptr;
            const Item* t = by && !by->list.empty() ? find(by->list.back().ref, "ITEM_DEFINED_TRANSFORMATION") : nullptr;
            if (t && two && two->list.size() >= 4) {
                // From the child's shape to the parent's, or said the other way about.
                const Frame a = place((*t)[2]), b = place((*t)[3]);
                const std::vector<int> mine = shapesOf(one.parent), its = shapesOf(one.child);
                const auto in = [](const std::vector<int>& v, int k) { return std::find(v.begin(), v.end(), k) != v.end(); };
                const bool turned = in(mine, (*two)[2].ref) && !in(its, (*two)[2].ref);
                one.place = turned ? between(b, a) : between(a, b);
            } else {
                r.warnings.push_back("'" + productOf(one.child) + "' is not said where to be in '" + productOf(one.parent) + "', and stands where it was drawn");
            }
            under.emplace(one.parent, one);
        }
        const auto fill = [&](auto&& self, size_t node, int shape, int deep) -> void {
            if (deep > 40) fail("its shapes go round in a circle");
            const auto it = all_.find(shape);
            if (it == all_.end()) return;
            for (const Item& e : it->second) {
                if (e.list.size() < 2 || e[1].kind != Item::List) continue;
                for (const Item& item : e[1].list) {
                    if (const auto s = made.find(item.ref); s != made.end()) r.nodes[node].bodies.push_back(s->second);
                    const Item* m = item.kind == Item::Ref ? find(item.ref, "MAPPED_ITEM") : nullptr;
                    if (!m || m->list.size() < 3) continue;
                    const Item& map = need((*m)[1], "REPRESENTATION_MAP");
                    if (!find(map[0].ref, "AXIS2_PLACEMENT_3D") || !find((*m)[2].ref, "AXIS2_PLACEMENT_3D")) {
                        r.warnings.push_back("a mapped shape is put in a way that is not read");
                        continue;
                    }
                    r.nodes.push_back({(*m)[0].text, static_cast<int>(node), between(place(map[0]), place((*m)[2])), {}});
                    self(self, r.nodes.size() - 1, map[1].ref, deep + 1);
                }
            }
        };
        const auto emit = [&](auto&& self, int def, int parent, const Motion& at, const std::string& name, int deep) -> void {
            if (deep > 40) fail("its products go round in a circle");
            if (r.nodes.size() > 100000) fail("it has more than 100000 parts");
            r.nodes.push_back({name.empty() ? productOf(def) : name, parent, at, {}});
            const size_t node = r.nodes.size() - 1;
            for (const int s : shapesOf(def)) fill(fill, node, s, 0);
            const auto range = under.equal_range(def);
            for (auto it = range.first; it != range.second; ++it) self(self, it->second.child, static_cast<int>(node), it->second.place, it->second.name, deep + 1);
        };
        for (const int d : defs) {
            if (isUsed.count(d)) continue;
            const size_t from = r.nodes.size();
            emit(emit, d, -1, Motion{}, "", 0);
            bool any = false;
            for (size_t i = from; i < r.nodes.size(); ++i) any = any || !r.nodes[i].bodies.empty();
            if (!any) r.nodes.resize(from);
        }
    }

    // ---- entities ----
    const Item* find(int id, const char* type) const {
        const auto it = all_.find(id);
        if (it == all_.end()) return nullptr;
        for (const Item& i : it->second)
            if (i.text == type) return &i;
        return nullptr;
    }
    const Item& need(const Item& ref, const char* type) const {
        const Item* i = ref.kind == Item::Ref ? find(ref.ref, type) : nullptr;
        if (!i) fail(std::string("a ") + type + " is missing");
        return *i;
    }
    const std::vector<Item>& entity(const Item& ref) const {
        const auto it = all_.find(ref.ref);
        if (ref.kind != Item::Ref || it == all_.end() || it->second.empty()) fail("it names an entity that is not there");
        return it->second;
    }

    void units(StepRead& r) {
        // Of the first context that names its units.
        for (const auto& [id, e] : all_)
            for (const Item& c : e) {
                if (c.text != "GLOBAL_UNIT_ASSIGNED_CONTEXT") continue;
                for (const Item& u : c[0].list) {
                    const double k = unit(u, 0);
                    if (find(u.ref, "LENGTH_UNIT")) mm_ = k * 1000;
                    if (find(u.ref, "PLANE_ANGLE_UNIT")) angle_ = k;
                }
                for (const auto& [i, f] : all_)
                    for (const Item& n : f)
                        if (n.text == "UNCERTAINTY_MEASURE_WITH_UNIT" && !n[0].list.empty() && n[0][0].kind == Item::Number) near_ = std::clamp(n[0][0].num * mm_, 1e-5, 0.01);
                return;
            }
        r.warnings.push_back("the file does not say its units; millimetres are taken");
    }
    double unit(const Item& ref, int deep) const {
        if (deep > 5) return 1;
        if (const Item* s = find(ref.ref, "SI_UNIT")) {
            // Its values come after those of NAMED_UNIT where it stands alone.
            const Item* prefix = nullptr;
            for (const Item& i : s->list)
                if (i.kind == Item::Name && i.text != "METRE" && i.text != "RADIAN" && i.text != "STERADIAN") prefix = &i;
            if (!prefix) return 1;
            static const std::map<std::string, double> k{{"KILO", 1e3}, {"DECI", 1e-1}, {"CENTI", 1e-2}, {"MILLI", 1e-3}, {"MICRO", 1e-6}, {"NANO", 1e-9}};
            const auto it = k.find(prefix->text);
            return it == k.end() ? 1 : it->second;
        }
        if (const Item* c = find(ref.ref, "CONVERSION_BASED_UNIT"); c && !c->list.empty()) {
            const auto& m = entity(c->list.back())[0];
            return m[0].list.empty() ? 1 : m[0][0].num * unit(m[1], deep + 1);
        }
        return 1;
    }
    // The colour that a style leads to, -1 where it has none; `deep` references on,
    // none of them gone to twice.
    int colorIn(const Item& style, int deep, std::set<int>& seen) const {
        if (style.kind == Item::Ref) {
            if (deep > 12 || !seen.insert(style.ref).second) return -1;
            const auto it = all_.find(style.ref);
            if (it == all_.end()) return -1;
            for (const Item& e : it->second)
                if (const int c = colorIn(e, deep + 1, seen); c >= 0) return c;
            return -1;
        }
        if (style.kind == Item::Entity && style.text == "COLOUR_RGB" && style.list.size() > 3) {
            int c = 0;
            for (size_t i = 1; i < 4; ++i) c = c * 256 + static_cast<int>(std::lround(std::clamp(style[i].num, 0.0, 1.0) * 255));
            return c;
        }
        if (style.kind == Item::Entity && style.text == "DRAUGHTING_PRE_DEFINED_COLOUR" && !style.list.empty()) {
            static const std::map<std::string, int> known{{"red", 0xff0000}, {"green", 0x00ff00}, {"blue", 0x0000ff}, {"yellow", 0xffff00}, {"magenta", 0xff00ff}, {"cyan", 0x00ffff}, {"black", 0}, {"white", 0xffffff}};
            const auto it = known.find(style[0].text);
            return it == known.end() ? -1 : it->second;
        }
        for (const Item& k : style.list)
            if (const int c = colorIn(k, deep, seen); c >= 0) return c;
        return -1;
    }
    // The colours of what is styled, by its number.
    std::map<int, int> colors() const {
        std::map<int, int> r;
        for (const auto& [id, e] : all_)
            for (const Item& i : e) {
                if ((i.text != "STYLED_ITEM" && i.text != "OVER_RIDING_STYLED_ITEM") || i.list.size() < 3) continue;
                std::set<int> seen;
                if (const int c = colorIn(i[1], 0, seen); c >= 0) r[i[2].ref] = c;
            }
        return r;
    }
    // The product's name, by way of the representation the solid is in.
    std::string nameOf(int id) const {
        for (const auto& [i, e] : all_)
            for (const Item& r : e) {
                if (r.text != "ADVANCED_BREP_SHAPE_REPRESENTATION" && r.text != "SHAPE_REPRESENTATION") continue;
                if (r.list.size() < 2) continue;
                for (const Item& k : r.list[1].list)
                    if (k.ref == id && !r.list[0].text.empty()) return r.list[0].text;
            }
        return "";
    }

    V3 point(const Item& ref) const {
        const Item& p = need(ref, "CARTESIAN_POINT")[1];
        return V3{p[0].num, p[1].num, p.list.size() > 2 ? p[2].num : 0} * mm_;
    }
    V3 direction(const Item& ref) const {
        const Item& p = need(ref, "DIRECTION")[1];
        return norm(V3{p[0].num, p[1].num, p.list.size() > 2 ? p[2].num : 0});
    }
    Frame place(const Item& ref) const {
        const Item& p = need(ref, "AXIS2_PLACEMENT_3D");
        const V3 z = p.list.size() > 2 && p[2].kind == Item::Ref ? direction(p[2]) : V3{0, 0, 1};
        const V3 x = p.list.size() > 3 && p[3].kind == Item::Ref ? direction(p[3]) : square(z);
        return Frame::make(point(p[1]), x, z);
    }

    // ---- curves ----
    static std::vector<double> knots(const Item& m, const Item& k) {
        std::vector<double> r;
        for (size_t i = 0; i < k.list.size(); ++i) r.insert(r.end(), static_cast<size_t>(std::clamp(m[i].num, 0.0, 100.0)), k[i].num);
        return r;
    }
    bool spline(const Item& ref, NurbsCurve& out) const {
        if (const Item* c = find(ref.ref, "B_SPLINE_CURVE_WITH_KNOTS")) {
            const Item* b = find(ref.ref, "B_SPLINE_CURVE");
            const size_t skip = b ? 0 : 1;  // the values stand together in a simple instance
            const Item& head = b ? *b : *c;
            out.degree = wholeOf(head[skip].num);
            for (const Item& p : head[skip + 1].list) out.points.push_back(point(p));
            const size_t k = b ? 0 : 6;
            out.knots = knots((*c)[k], (*c)[k + 1]);
            out.weights.assign(out.points.size(), 1);
            if (const Item* w = find(ref.ref, "RATIONAL_B_SPLINE_CURVE"))
                for (size_t i = 0; i < out.weights.size(); ++i) out.weights[i] = (*w)[0][i].num;
            if (out.degree < 1 || out.knots.size() != out.points.size() + static_cast<size_t>(out.degree) + 1) fail("a spline's knots and points do not go together");
            return true;
        }
        return false;
    }
    struct Geometry {
        CurveKind kind = CurveKind::Line;
        Curve c;
    };
    Geometry curve(const Item& ref) const {
        const Item& e = entity(ref)[0];
        Geometry g;
        if (e.text == "SURFACE_CURVE" || e.text == "SEAM_CURVE" || e.text == "INTERSECTION_CURVE" || e.text == "TRIMMED_CURVE") return curve(e[1]);
        if (e.text == "LINE") {
            g.c = Curve::line(point(e[1]), direction(need(e[2], "VECTOR")[1]));
        } else if (e.text == "CIRCLE" || e.text == "ELLIPSE") {
            g.c.kind = e.text == "CIRCLE" ? CurveKind::Circle : CurveKind::Ellipse;
            g.c.f = place(e[1]);
            g.c.r = e[2].num * mm_;
            g.c.r2 = e.text == "CIRCLE" ? g.c.r : e[3].num * mm_;
        } else {
            NurbsCurve n;
            if (!spline(ref, n)) fail("a curve of the kind " + e.text + " is not read");
            g.c.kind = CurveKind::Nurbs;
            g.c.n = std::make_shared<const NurbsCurve>(std::move(n));
        }
        g.kind = g.c.kind;
        return g;
    }
    static NurbsCurve asSpline(const Curve& c, double reach) {
        if (c.kind == CurveKind::Line) return NurbsCurve::line(c.at(-reach), c.at(reach));
        if (c.kind == CurveKind::Nurbs) return *c.n;
        if (c.kind == CurveKind::Circle) return NurbsCurve::arc(c.f, c.r, 0, kTau);
        fail("an ellipse that is swept is not read");
    }

    // ---- surfaces ----
    // The surface, and -1 where its normal is the other way than the file means.
    std::pair<Surface, int> surface(const Item& ref) const {
        const Item& e = entity(ref)[0];
        const std::string& t = e.text;
        if (t == "PLANE") {
            const Frame f = place(e[1]);
            return {Surface::plane(f.o, f.z), 1};
        }
        if (t == "CYLINDRICAL_SURFACE" || t == "SPHERICAL_SURFACE" || t == "CONICAL_SURFACE" || t == "TOROIDAL_SURFACE" || t == "DEGENERATE_TOROIDAL_SURFACE") {
            const Frame f = place(e[1]);
            const double r = e[2].num * mm_;
            if (t[0] == 'C' && t[1] == 'Y') return {Surface::cylinder(f.o, f.z, r), 1};
            if (t[0] == 'S') return {Surface::sphere(f.o, r, f.z), 1};
            if (t[0] == 'C') return {Surface::cone(f.o, f.z, r, e[3].num * angle_), 1};
            return {Surface::torus(f.o, f.z, r, e[3].num * mm_), 1};
        }
        if (find(ref.ref, "B_SPLINE_SURFACE_WITH_KNOTS")) return {Surface::nurbs(splineSurface(ref)), 1};
        if (t == "SURFACE_OF_LINEAR_EXTRUSION") {
            const Curve c = curve(e[1]).c;
            const V3 d = direction(need(e[2], "VECTOR")[1]);
            const double reach = reach_;
            if (c.kind == CurveKind::Line) return {Surface::plane(c.f.o, cross(c.f.x, d)), 1};
            if (c.kind == CurveKind::Circle && std::abs(dot(c.f.z, d)) > 1 - 1e-9) return {Surface::cylinder(c.f.o, d, c.r), dot(c.f.z, d) > 0 ? 1 : -1};
            NurbsCurve n = asSpline(c, reach);
            for (V3& p : n.points) p += d * -reach;
            return {Surface::nurbs(NurbsSurface::extruded(n, d * (2 * reach))), 1};
        }
        if (t == "SURFACE_OF_REVOLUTION") {
            const Curve c = curve(e[1]).c;
            const Item& ax = need(e[2], "AXIS1_PLACEMENT");
            const V3 o = point(ax[1]), z = ax.list.size() > 2 && ax[2].kind == Item::Ref ? direction(ax[2]) : V3{0, 0, 1};
            const double mid = c.kind == CurveKind::Nurbs ? (c.n->from() + c.n->to()) / 2 : 0.3;
            const V3 p = c.at(mid), n = cross(cross(z, p - o), c.tangent(mid));
            Surface s;
            const auto on = [&](V3 q) { return o + z * dot(q - o, z); };
            if (c.kind == CurveKind::Line) {
                const V3 a = c.at(0), b = c.at(1), d = c.f.x;
                const double up = dot(d, z), ra = len(a - on(a)), rb = len(b - on(b));
                if (std::abs(dot(cross(d, z), a - o)) > 1e-6 * (1 + ra)) fail("a line turned about an axis it is askew to is not read");
                if (std::abs(up) < 1e-9) s = Surface::plane(a, z);
                else if (std::abs(ra - rb) < 1e-9) s = Surface::cylinder(o, z, ra);
                else s = Surface::cone(on(a), z, ra, std::atan((rb - ra) / up));
            } else if (c.kind == CurveKind::Circle && std::abs(dot(c.f.z, z)) < 1e-9 && std::abs(dot(c.f.o - o, c.f.z)) < 1e-6) {
                const double major = len(c.f.o - on(c.f.o));
                s = major < 1e-6 ? Surface::sphere(c.f.o, c.r, z) : Surface::torus(on(c.f.o), z, major, c.r);
            } else {
                return {Surface::nurbs(NurbsSurface::revolved(asSpline(c, reach_), o, z, kTau)), -1};
            }
            return {s, dot(s.normal(p), n) >= 0 ? 1 : -1};
        }
        fail("a surface of the kind " + t + " is not read");
    }
    NurbsSurface splineSurface(const Item& ref) const {
        const Item& c = *find(ref.ref, "B_SPLINE_SURFACE_WITH_KNOTS");
        const Item* b = find(ref.ref, "B_SPLINE_SURFACE");
        const size_t skip = b ? 0 : 1, k = b ? 0 : 8;
        const Item& head = b ? *b : c;
        NurbsSurface s;
        s.du = wholeOf(head[skip].num);
        s.dv = wholeOf(head[skip + 1].num);
        const Item& grid = head[skip + 2];
        s.nu = grid.list.size();
        s.nv = s.nu ? grid[0].list.size() : 0;
        const Item* w = find(ref.ref, "RATIONAL_B_SPLINE_SURFACE");
        for (size_t i = 0; i < s.nu; ++i)
            for (size_t j = 0; j < s.nv; ++j) {
                s.points.push_back(point(grid[i][j]));
                s.weights.push_back(w ? (*w)[0][i][j].num : 1);
            }
        s.ku = knots(c[k], c[k + 2]);
        s.kv = knots(c[k + 1], c[k + 3]);
        if (s.du < 1 || s.dv < 1 || s.ku.size() != s.nu + static_cast<size_t>(s.du) + 1 || s.kv.size() != s.nv + static_cast<size_t>(s.dv) + 1) fail("a spline surface's knots and points do not go together");
        s.prepare();
        return s;
    }

    // ---- solids ----
    struct Made {
        Maker m;
        std::map<int, uint32_t> corner;
        std::map<int, std::vector<uint32_t>> edge;  // along the edge, both ends
    };
    uint32_t vertex(Made& k, const Item& ref) const {
        const auto [it, fresh] = k.corner.try_emplace(ref.ref, 0);
        if (fresh) it->second = k.m.vert(point(need(ref, "VERTEX_POINT")[1]));
        return it->second;
    }
    const std::vector<uint32_t>& edge(Made& k, const Item& ref) const {
        const auto [it, fresh] = k.edge.try_emplace(ref.ref);
        std::vector<uint32_t>& r = it->second;
        if (!fresh) return r;
        const Item& e = need(ref, "EDGE_CURVE");
        const uint32_t a = vertex(k, e[1]), b = vertex(k, e[2]);
        r.push_back(a);
        const Curve c = curve(e[3]).c;
        const bool forward = e[4].yes();
        const V3 pa = k.m.b.p[a], pb = k.m.b.p[b];
        if (c.turns()) {
            const double t0 = c.nearest(pa);
            double t1 = forward ? turnFrom(c.nearest(pb), t0) : turnFrom(c.nearest(pb), t0) - kTau;
            if (a == b || std::abs(t1 - t0) < 1e-9 || std::abs(t1 - t0) > kTau - 1e-9) t1 = t0 + (forward ? kTau : -kTau);
            // Counted as everything else is, so that what coincides has like facets.
            const double phase = c.kind == CurveKind::Circle ? phaseAbout(c) : 0;
            const auto t = stations(t0, t1, phase);
            for (size_t i = 1; i + 1 < t.size(); ++i) r.push_back(k.m.vert(c.at(t[i])));
        } else if (c.kind == CurveKind::Nurbs) {
            double t0 = c.n->nearest(pa), t1 = c.n->nearest(pb);
            if (a == b || (c.n->closed() && (forward ? t1 <= t0 : t0 <= t1))) {
                // Through where it closes: only whole ones are met with.
                t0 = forward ? c.n->from() : c.n->to();
                t1 = forward ? c.n->to() : c.n->from();
            }
            const int n = std::clamp(4 * (static_cast<int>(c.n->points.size()) - c.n->degree), 8, 400);
            for (int i = 1; i < n; ++i) r.push_back(k.m.vert(c.at(t0 + (t1 - t0) * i / n)));
        }
        r.push_back(b);
        return r;
    }
    static double phaseAbout(const Curve& c) {
        const Frame f = Frame::axis({}, c.f.z);
        return std::atan2(dot(c.f.x, f.y), dot(c.f.x, f.x));
    }

    void face(Made& k, const Item& ref, bool flip) const {
        const Item* f = find(ref.ref, "ADVANCED_FACE");
        if (!f) f = &need(ref, "FACE_SURFACE");
        auto [s, way] = surface((*f)[2]);
        const int sense = ((*f)[3].yes() ? 1 : -1) * way * (flip ? -1 : 1);
        std::vector<std::vector<uint32_t>> rings;
        for (const Item& bref : (*f)[1].list) {
            const Item* b = find(bref.ref, "FACE_OUTER_BOUND");
            if (!b) b = &need(bref, "FACE_BOUND");
            const Item& loop = entity((*b)[1])[0];
            if (loop.text == "VERTEX_LOOP") continue;
            const bool along = (*b)[2].yes() != flip;
            std::vector<uint32_t> ring;
            if (loop.text == "POLY_LOOP") {
                for (const Item& p : loop[1].list) {
                    const auto [it, fresh] = k.corner.try_emplace(p.ref, 0);
                    if (fresh) it->second = k.m.vert(point(p));
                    ring.push_back(it->second);
                }
            } else {
                std::vector<std::pair<const Item*, bool>> way2;
                for (const Item& oref : loop[1].list) {
                    const Item& o = need(oref, "ORIENTED_EDGE");
                    // There and back again along a seam to a pole or a tip is no border.
                    if (!way2.empty() && way2.back().first->ref == o[3].ref && way2.back().second != o[4].yes()) way2.pop_back();
                    else way2.emplace_back(&o[3], o[4].yes());
                }
                while (way2.size() > 1 && way2.front().first->ref == way2.back().first->ref && way2.front().second != way2.back().second) {
                    way2.pop_back();
                    way2.erase(way2.begin());
                }
                for (const auto& [e, forward] : way2) {
                    std::vector<uint32_t> v = edge(k, *e);
                    if (!forward) std::reverse(v.begin(), v.end());
                    ring.insert(ring.end(), v.begin(), v.end() - 1);
                }
            }
            if (ring.size() < 2) continue;
            if (!along) std::reverse(ring.begin(), ring.end());
            rings.push_back(std::move(ring));
        }
        // Its names, with ';' between them.
        const uint32_t id = k.m.face(s, sense, "");
        const std::string& said = (*f)[0].text;
        for (size_t from = 0; from < said.size();) {
            const size_t to = std::min(said.find(';', from), said.size());
            if (to > from) k.m.b.faces[id].tags.push_back(said.substr(from, to - from));
            from = to + 1;
        }
        if (rings.empty()) {
            whole(k, s, sense, id);
            return;
        }
        std::vector<std::array<uint32_t, 3>> tri;
        meshFace(s, sense, rings, k.m.b.p, tri);
        for (const auto& t : tri) k.m.tri(t[0], t[1], t[2], id);
    }
    // A ball or a ring, all of it.
    static void whole(Made& k, const Surface& s, int sense, uint32_t id) {
        const bool ball = s.kind == SurfaceKind::Sphere;
        if (!ball && s.kind != SurfaceKind::Torus) fail(std::string("a ") + s.name() + " face has no border");
        const int rows = ball ? kTurn / 2 : kTurn;
        std::vector<std::vector<uint32_t>> at(static_cast<size_t>(rows) + 1);
        for (int j = 0; j <= rows; ++j) {
            const double v = ball ? -kPi / 2 + j * kStep : j * kStep;
            if (ball && (j == 0 || j == rows)) {
                at[static_cast<size_t>(j)].assign(kTurn, k.m.vert(s.at(0, v)));
                continue;
            }
            if (!ball && j == rows) {
                at[static_cast<size_t>(j)] = at[0];
                continue;
            }
            for (int i = 0; i < kTurn; ++i) at[static_cast<size_t>(j)].push_back(k.m.vert(s.at(i * kStep, v)));
        }
        for (size_t j = 0; j < static_cast<size_t>(rows); ++j)
            for (size_t i = 0; i < static_cast<size_t>(kTurn); ++i) {
                const size_t n = (i + 1) % static_cast<size_t>(kTurn);
                if (sense > 0) k.m.quad(at[j][i], at[j][n], at[j + 1][n], at[j + 1][i], id);
                else k.m.quad(at[j][n], at[j][i], at[j + 1][i], at[j + 1][n], id);
            }
    }

    Body solid(int id) {
        const Item& e = all_.at(id)[0];
        reach_ = 0;
        Made k;
        const auto shell = [&](const Item& ref, bool flip) {
            const Item& s = need(ref, "CLOSED_SHELL");
            for (const Item& f : s[1].list) face(k, f, flip);
        };
        // How far the solid reaches, for what is swept without an end.
        if (reach_ == 0) reach_ = std::max(extent(e[1]), 1.0);
        shell(e[1], false);
        if (e.text == "BREP_WITH_VOIDS")
            for (const Item& v : e[2].list) {
                const Item& o = need(v, "ORIENTED_CLOSED_SHELL");
                shell(o[2], !o[3].yes());
            }
        k.m.b.tol = near_;
        return k.m.done("solid");
    }
    double extent(const Item& shell) const {
        Bounds b;
        for (const Item& f : need(shell, "CLOSED_SHELL")[1].list) {
            const Item* g = find(f.ref, "ADVANCED_FACE");
            if (!g) continue;
            for (const Item& bound : (*g)[1].list) {
                const Item& loop = entity(entity(bound)[0][1])[0];
                if (loop.text != "EDGE_LOOP") continue;
                for (const Item& o : loop[1].list) {
                    const Item* c = find(need(o, "ORIENTED_EDGE")[3].ref, "EDGE_CURVE");
                    if (!c) continue;
                    b.add(point(need((*c)[1], "VERTEX_POINT")[1]));
                    b.add(point(need((*c)[2], "VERTEX_POINT")[1]));
                }
            }
        }
        return 2 * b.size();
    }

    std::unordered_map<int, std::vector<Item>> all_;
    double mm_ = 1, angle_ = 1, near_ = 1e-5, reach_ = 0;
};

}  // namespace

StepRead readStep(const std::string& text) { return Reader(text).run(); }

}  // namespace bro::cad
