#include "pdf/edit/forms.h"

#include "pdf/edit/typeset.h"
#include "pdf/write/content.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace bro::pdf::edit {

namespace {

enum Flag { Multiline = 1 << 12, Password = 1 << 13, Radio = 1 << 15, Button = 1 << 16, Combo = 1 << 17, Edit = 1 << 18, Many = 1 << 21, Comb = 1 << 24 };

struct Entry {
    std::string name;
    int num = 0;                 // of the object that has the value
    Dict all;                    // what holds for it, from itself and those above
    std::vector<int> widgets;    // where it is shown
};

void collect(Document& doc, const Object& raw, const std::string& prefix, Dict all, std::unordered_set<int>& seen, std::vector<Entry>& out, int depth) {
    if (!raw.isRef() || depth > 32 || out.size() > 50'000 || doc.budget.spent() || !seen.insert(raw.ref().num).second) return;
    const Object node = doc.resolve(raw);
    if (!node.isDict()) return;
    for (const char* key : {"FT", "Ff", "V", "Opt", "MaxLen", "DA", "Q"}) if (node.dict().has(key)) all.add(key, doc.at(node, key));
    all.settle();
    std::string name = prefix;
    if (node.dict().has("T")) name += (prefix.empty() ? "" : ".") + read::textString(doc.at(node, "T").text());
    const Object kids = doc.at(node, "Kids");
    bool fields = false;
    for (const Object& k : kids.items()) fields = fields || doc.resolve(k).dict().has("T");
    if (fields) {
        for (const Object& k : kids.items()) collect(doc, k, name, all, seen, out, depth + 1);
        return;
    }
    Entry e{name, raw.ref().num, std::move(all), {}};
    for (const Object& k : kids.items()) if (k.isRef()) e.widgets.push_back(k.ref().num);
    if (kids.items().empty()) e.widgets.push_back(e.num);
    out.push_back(std::move(e));
}

/// The name of the state in which a button is on, or "".
std::string onState(Document& doc, int widget) {
    const Object looks = doc.at(doc.at(doc.load({widget, 0}), "AP"), "N");
    if (looks.isDict()) for (const auto& [key, v] : looks.dict().entries()) if (key != "Off") return key;
    return "";
}

std::vector<std::pair<std::string, std::string>> optionsOf(Document& doc, const Entry& e) {   // stored, shown
    std::vector<std::pair<std::string, std::string>> out;
    for (const Object& o : doc.list(e.all["Opt"])) {
        const std::vector<Object> two = doc.list(o);
        if (two.size() >= 2) out.emplace_back(read::textString(two[0].text()), read::textString(two[1].text()));
        else out.emplace_back(read::textString(o.text()), read::textString(o.text()));
    }
    return out;
}

void setInk(std::string& out, const gfx::Color& c, const char* op) {
    write::putNums(out, {c.r, c.g, c.b});
    out += op;
    out += '\n';
}

/// A widget's box as its appearance is drawn: upright, from (0, 0).
struct Frame {
    float width = 0, height = 0;
    Dict form;             // of the appearance, without resources
    std::string under;     // its background and border
    float border = 0;
};

Frame frameOf(Document& doc, const Object& widget) {
    Frame f;
    const std::vector<double> r = doc.numbers(widget.dict()["Rect"]);
    if (r.size() >= 4) {
        f.width = static_cast<float>(std::min(std::fabs(r[2] - r[0]), 1e5));
        f.height = static_cast<float>(std::min(std::fabs(r[3] - r[1]), 1e5));
    }
    const Object look = doc.at(widget, "MK");
    const int turn = ((doc.at(look, "R").integer() % 360) + 360) % 360;
    if (turn == 90 || turn == 270) std::swap(f.width, f.height);
    const double w = f.width, h = f.height;
    const Object matrix = turn == 90 ? numbersOf({0, 1, -1, 0, h, 0}) : turn == 180 ? numbersOf({-1, 0, 0, -1, w, h})
                          : turn == 270 ? numbersOf({0, -1, 1, 0, 0, w}) : Object();
    f.form = with(Dict(), {{"Type", nameOf("XObject")}, {"Subtype", nameOf("Form")}, {"BBox", numbersOf({0, 0, w, h})}, {"Matrix", matrix}});
    bool filled = false, lined = false;
    const gfx::Color back = colourOf(doc, look.dict()["BG"], filled), line = colourOf(doc, look.dict()["BC"], lined);
    if (filled) {
        setInk(f.under, back, "rg");
        write::putNums(f.under, {0, 0, w, h});
        f.under += "re f\n";
    }
    if (lined) {
        const Object style = doc.at(widget, "BS");
        const double b = std::clamp(doc.at(style, "W").number(1), 0.0, 20.0);
        f.border = static_cast<float>(b);
        if (b > 0) {
            setInk(f.under, line, "RG");
            f.under += write::num(b) + " w ";
            write::putNums(f.under, {b / 2, b / 2, w - b, h - b});
            f.under += "re S\n";
        }
    }
    return f;
}

/// The font, size and colour its default appearance sets.
Typesetter::Look lookOf(Document& doc, const Object& form, const Entry& e) {
    Typesetter::Look look;
    const TextLook set = textLook(doc, e.all["DA"].text());
    look.size = set.size;
    look.color = set.color;
    look.ownName = set.font;
    const Object fonts = doc.at(doc.at(form, "DR"), "Font");
    look.ownFont = fonts.dict()[look.ownName];
    if (look.ownFont.isNull()) return look;
    look.own = read::Font::load(doc, look.ownFont);
    look.bold = look.own->bold();
    look.italic = look.own->italic();
    const std::string& name = look.own->name();
    if (name.find("Times") != std::string::npos) look.family = "Times New Roman";
    else if (name.find("Cour") != std::string::npos) look.family = "Courier New";
    return look;
}

class Filler {
public:
    explicit Filler(Document& doc) : doc_(doc), form_(formOf(doc)), type_(doc) {}

    std::vector<Entry> entries() {
        std::vector<Entry> out;
        std::unordered_set<int> seen;
        const Object fields = doc_.at(form_, "Fields");
        const Dict above = with(Dict(), {{"DA", doc_.at(form_, "DA")}, {"Q", doc_.at(form_, "Q")}});
        for (const Object& f : fields.items()) collect(doc_, f, "", above, seen, out, 0);
        return out;
    }

    /// What is to be done, once it is known that all of it can be.
    using Step = std::pair<const Entry*, FieldValue>;
    void check(Step& step) {
        const Entry& e = *step.first;
        FieldValue& v = step.second;
        const Object& kind = e.all["FT"];
        const int flags = e.all["Ff"].integer();
        const auto refuse = [&](const std::string& why) { throw Refused{"the field \"" + e.name + "\" " + why}; };
        if (kind.isName("Tx")) {
            if (v.on || v.text.size() > 1) refuse("takes one text");
            const int most = e.all["MaxLen"].integer();
            if (most > 0 && !v.text.empty() && read::fromUtf8(v.text[0]).size() > static_cast<size_t>(most)) refuse("holds at most " + std::to_string(most) + " characters");
        } else if (kind.isName("Ch")) {
            if (v.on) refuse("takes one of its options");
            if (v.text.size() > 1 && !(flags & Many)) refuse("takes only one of its options");
            const auto options = optionsOf(doc_, e);
            for (std::string& t : v.text) {
                auto it = std::find_if(options.begin(), options.end(), [&](const auto& o) { return o.first == t; });
                if (it == options.end()) it = std::find_if(options.begin(), options.end(), [&](const auto& o) { return o.second == t; });
                if (it != options.end()) t = it->first;
                else if (!((flags & Combo) && (flags & Edit))) {
                    std::string all;
                    for (size_t i = 0; i < options.size() && i < 20; ++i) all += (i ? ", \"" : "\"") + options[i].first + "\"";
                    refuse("has no option \"" + t + "\": it has " + (all.empty() ? "none" : all));
                }
            }
        } else if (kind.isName("Btn") && !(flags & Button)) {
            if (v.on && !(flags & Radio)) return;
            if (v.on) refuse("is a group of buttons: name the one that is to be on, or null");
            if (v.text.empty()) return;
            std::string all;
            const std::vector<Object> shown = doc_.list(e.all["Opt"]);
            for (size_t i = 0; i < e.widgets.size(); ++i) {
                const std::string state = stateOf(e, i), said = read::textString(state);
                if (said == v.text[0] || state == v.text[0] || (i < shown.size() && read::textString(shown[i].text()) == v.text[0])) {
                    v.text = {state};
                    v.on = true;
                    return;
                }
                all += (i ? ", \"" : "\"") + said + "\"";
            }
            refuse("cannot be \"" + v.text[0] + "\": it has " + all);
        } else {
            refuse(kind.isName("Sig") ? "is a signature, which is not filled in" : "holds no value");
        }
    }

    void apply(const Step& step) {
        const Entry& e = *step.first;
        const FieldValue& v = step.second;
        if (e.all["FT"].isName("Btn")) press(e, v);
        else enter(e, v);
    }
    void finish() {
        type_.finish();
        // Another form beside it, which would be shown instead by those that know it.
        const Object form = formOf(doc_);
        if (form.dict().has("XFA") || form.dict().has("NeedAppearances")) setForm(doc_, withKeys(form, {{"XFA", {}}, {"NeedAppearances", {}}}));
    }

private:
    std::string stateOf(const Entry& e, size_t i) {
        const std::string own = onState(doc_, e.widgets[i]);
        return !own.empty() ? own : (e.all["Ff"].integer() & Radio) ? std::to_string(i) : "Yes";
    }

    void press(const Entry& e, const FieldValue& v) {
        const bool on = v.on.value_or(false);
        std::string state = "Off";
        if (on) state = v.text.empty() ? stateOf(e, 0) : v.text[0];
        const bool radio = e.all["Ff"].integer() & Radio;
        doc_.put(e.num, withKeys(doc_.load({e.num, 0}), {{"V", nameOf(state)}}));
        for (size_t i = 0; i < e.widgets.size(); ++i) {
            const int num = e.widgets[i];
            Object w = doc_.load({num, 0});
            const std::string own = stateOf(e, i);
            if (onState(doc_, num).empty()) {   // it has nothing to show for it yet
                Frame f = frameOf(doc_, w);
                const float side = std::min(f.width, f.height) - 2 * f.border, x = (f.width - side) / 2, y = (f.height - side) / 2;
                std::string mark = f.under + "0 g ";
                gfx::Path p;
                if (radio) {
                    p.addOval(gfx::Rect::xywh(x + side * 0.25f, y + side * 0.25f, side * 0.5f, side * 0.5f));
                    if (write::putPath(mark, p, {})) mark += "f\n";
                } else {
                    p.moveTo(x + side * 0.2f, y + side * 0.5f).lineTo(x + side * 0.42f, y + side * 0.25f).lineTo(x + side * 0.8f, y + side * 0.78f);
                    mark += write::num(side * 0.1) + " w ";
                    if (write::putPath(mark, p, {})) mark += "S\n";
                }
                const int shown = doc_.add(streamOf(f.form, mark)), blank = doc_.add(streamOf(f.form, f.under));
                w = withKeys(w, {{"AP", dictOf({{"N", Object::ofDict(with(Dict(), {{own.c_str(), refOf(shown)}, {"Off", refOf(blank)}}))}})}});
            }
            doc_.put(num, withKeys(w, {{"AS", nameOf(on && own == state ? state : "Off")}}));
        }
    }

    void enter(const Entry& e, const FieldValue& v) {
        const bool choice = e.all["FT"].isName("Ch");
        const int flags = e.all["Ff"].integer();
        const auto options = choice ? optionsOf(doc_, e) : std::vector<std::pair<std::string, std::string>>();
        Object value, places;
        std::string shown = v.text.empty() ? std::string() : v.text[0];
        std::vector<bool> chosen(options.size(), false);
        if (v.text.size() == 1) value = textOf(v.text[0]);
        else if (v.text.size() > 1) {
            std::vector<Object> all;
            for (const std::string& t : v.text) all.push_back(textOf(t));
            value = arrayOf(std::move(all));
        }
        std::vector<Object> indices;
        for (size_t i = 0; i < options.size(); ++i) {
            if (std::find(v.text.begin(), v.text.end(), options[i].first) == v.text.end()) continue;
            if (indices.empty()) shown = options[i].second;
            chosen[i] = true;
            indices.push_back(intOf(static_cast<int64_t>(i)));
        }
        if (!indices.empty()) places = arrayOf(std::move(indices));
        doc_.put(e.num, withKeys(doc_.load({e.num, 0}), {{"V", value}, {"RV", {}}, {"I", places}}));

        const Typesetter::Look look = lookOf(doc_, form_, e);
        if (flags & Password && !choice) shown.assign(read::fromUtf8(shown).size(), '*');
        for (const int num : e.widgets) {
            const Object w = doc_.load({num, 0});
            if (!w.isDict()) continue;
            Frame f = frameOf(doc_, w);
            Dict fonts;
            Typesetter::Area area;
            area.width = f.width;
            area.height = f.height;
            area.align = std::clamp(e.all["Q"].integer(), 0, 2);
            area.pad = std::max(2.0f, 2 * f.border);
            std::string code = f.under + "/Tx BMC\nq ";
            write::putNums(code, {f.border, f.border, f.width - 2 * f.border, f.height - 2 * f.border});
            code += "re W n\n";
            if (choice && !(flags & Combo)) list(code, options, chosen, look, area, doc_.at(doc_.load({e.num, 0}), "TI").integer(), fonts);
            else {
                area.wrap = !choice && (flags & Multiline);
                if (!choice && (flags & Comb) && !area.wrap) area.comb = std::clamp(e.all["MaxLen"].integer(), 0, 1000);
                if (!shown.empty()) code += type_.draw(shown, look, area, fonts);
            }
            code += "Q EMC\n";
            const int look2 = doc_.add(streamOf(with(f.form, {{"Resources", dictOf({{"Font", Object::ofDict(fonts)}})}}), code));
            doc_.put(num, withKeys(w, {{"AP", dictOf({{"N", refOf(look2)}})}, {"AS", {}}}));
        }
    }

    void list(std::string& code, const std::vector<std::pair<std::string, std::string>>& options, const std::vector<bool>& chosen, Typesetter::Look look,
              const Typesetter::Area& box, int top, Dict& fonts) {
        if (!(look.size > 0)) look.size = 10;
        const float row = look.size * 1.25f;
        float y = box.height - box.pad - row;
        for (size_t i = static_cast<size_t>(std::max(top, 0)); i < options.size() && y > -row; ++i, y -= row) {
            if (chosen[i]) {
                setInk(code, {0.6f, 0.75f, 0.86f, 1}, "rg");
                write::putNums(code, {0, y, box.width, row});
                code += "re f\n";
            }
            Typesetter::Area line;
            line.width = box.width;
            line.height = row;
            line.align = box.align;
            code += "q 1 0 0 1 0 " + write::num(y) + " cm\n" + type_.draw(options[i].second, look, line, fonts) + "Q\n";
        }
    }

    Document& doc_;
    const Object form_;
    Typesetter type_;
};

} // namespace

void fill(Document& doc, const std::vector<std::pair<std::string, FieldValue>>& values) {
    Filler filler(doc);
    const std::vector<Entry> entries = filler.entries();
    std::vector<Filler::Step> steps;
    for (const auto& [name, value] : values) {
        bool found = false;
        for (const Entry& e : entries) {
            if (e.name != name) continue;
            found = true;
            steps.emplace_back(&e, value);
            filler.check(steps.back());
        }
        if (!found) throw Refused{"there is no field \"" + name + "\""};
    }
    for (const Filler::Step& s : steps) filler.apply(s);
    filler.finish();
}

} // namespace bro::pdf::edit
