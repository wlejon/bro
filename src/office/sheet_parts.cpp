// The sheet store's two file forms: the worksheet and shared strings parts of an
// xlsx, and CSV.

#include "office/formula.h"
#include "office/sheet_book.h"
#include "office/xml.h"
#include "util/from_chars.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace bro::office {

namespace {

using Event = XmlReader::Event;

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isHex(char c) { return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool readUint(std::string_view s, uint32_t& out) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return !s.empty() && r.ec == std::errc{} && r.ptr == s.data() + s.size();
}

bool readDouble(std::string_view s, double& out) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\n' || s.front() == '+')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) s.remove_suffix(1);
    if (s.empty() || !(isDigit(s[0]) || s[0] == '-' || s[0] == '.')) return false;
    const auto r = util::from_chars(s.data(), s.data() + s.size(), out);
    if (r.ptr != s.data() + s.size()) return false;
    if (r.ec == std::errc::result_out_of_range) out = 0;
    return r.ec == std::errc{} || r.ec == std::errc::result_out_of_range;
}

bool isTrue(std::string_view s) { return s == "1" || s == "true" || s == "on"; }

// `_x000D_` in a text is that character; a real `_x` of that shape is written
// with its underscore as `_x005F_`.
size_t escapeAt(std::string_view s, size_t i, uint32_t& unit) {
    if (i + 7 > s.size() || s[i] != '_' || s[i + 1] != 'x' || s[i + 6] != '_') return 0;
    if (!std::all_of(s.begin() + static_cast<std::ptrdiff_t>(i) + 2, s.begin() + static_cast<std::ptrdiff_t>(i) + 6, isHex))
        return 0;
    std::from_chars(s.data() + i + 2, s.data() + i + 6, unit, 16);
    return 7;
}

void unescapeUnits(std::string& s) {
    if (s.find("_x") == std::string::npos) return;
    std::string out;
    for (size_t i = 0; i < s.size();) {
        uint32_t u = 0;
        const size_t n = escapeAt(s, i, u);
        if (!n || (u >= 0xD800 && u < 0xE000) || u == 0) {
            out += s[i++];
            continue;
        }
        if (u < 0x80) {
            out += static_cast<char>(u);
        } else if (u < 0x800) {
            out += static_cast<char>(0xC0u | (u >> 6));
            out += static_cast<char>(0x80u | (u & 0x3Fu));
        } else {
            out += static_cast<char>(0xE0u | (u >> 12));
            out += static_cast<char>(0x80u | ((u >> 6) & 0x3Fu));
            out += static_cast<char>(0x80u | (u & 0x3Fu));
        }
        i += n;
    }
    s = std::move(out);
}

void appendSheetText(std::string& out, std::string_view text) {
    size_t done = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<uint8_t>(text[i]);
        uint32_t u = 0;
        const bool control = c < 0x20 && c != '\n' && c != '\t';
        if (!control && !(c == '_' && escapeAt(text, i, u))) continue;
        xmlEscape(out, text.substr(done, i - done));
        if (control) {
            char buf[12];
            std::snprintf(buf, sizeof buf, "_x%04X_", unsigned{c});
            out += buf;
        } else {
            out += "_x005F_";
        }
        done = i + 1;
    }
    xmlEscape(out, text.substr(done));
}

bool edgeSpace(std::string_view s) {
    const auto space = [](char c) { return c == ' ' || c == '\n' || c == '\t'; };
    return !s.empty() && (space(s.front()) || space(s.back()));
}

// The text of an <si> or <is> whose Start was just read: its runs together,
// without the reading aids (rPh) East Asian text carries. `rich`: it has more than
// one plain text.
bool readItem(XmlReader& x, std::string& out, bool& rich) {
    out.clear();
    rich = false;
    const size_t level = x.depth();
    size_t phonetic = 0;
    bool inText = false;
    for (;;) {
        switch (x.next()) {
            case Event::Start:
                rich = rich || x.local() != "t";
                if (x.local() == "rPh" && !phonetic) phonetic = x.depth();
                inText = x.local() == "t" && !phonetic;
                break;
            case Event::Text:
                if (inText) x.appendText(out);
                break;
            case Event::End:
                inText = false;
                if (x.depth() + 1 == phonetic) phonetic = 0;
                if (x.depth() + 1 == level) {
                    unescapeUnits(out);
                    return true;
                }
                break;
            default: return false;
        }
    }
}

// Whether XML means the same in another part: no prefix in it but `xml`.
bool standsAlone(std::string_view s) {
    bool tag = false;
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (!tag) {
            tag = c == '<';
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            tag = false;
        } else if (c == '!' || (c == ':' && !(i >= 4 && s[i - 4] == ' ' && s.substr(i - 3, 3) == "xml"))) {
            return false;
        }
    }
    return true;
}

// The book's text for the <si> or <is> of `xml` whose Start was just read.
bool readText(Book& book, XmlReader& x, std::string_view xml, std::string& text, uint32_t& id) {
    const size_t from = x.to();
    bool rich = false;
    if (!readItem(x, text, rich)) return false;
    const std::string_view inner = rich ? xml.substr(from, x.from() - from) : std::string_view();
    id = rich && standsAlone(inner) ? book.internRich(text, inner) : book.intern(text);
    return true;
}

struct SharedFormula {
    std::string text;
    uint32_t row = 0, col = 0;
};

class SheetPart {
public:
    SheetPart(Book& book, uint32_t s, std::string_view xml, const std::vector<uint32_t>& ids)
        : book_(book), sheet_(*book.sheets[s]), index_(s), ids_(ids), xml_(xml), x_(xml) {}

    // Up to the end of <sheetData>. `from` and `to` are around its contents.
    bool read(size_t& from, size_t& to, std::string& err) {
        bool in = false;
        for (;;) {
            const Event e = x_.next();
            if (e == Event::Error) {
                err = x_.error();
                return false;
            }
            if (e == Event::Eof) {
                from = to = 0;  // a chart sheet has no cells
                return true;
            }
            if (e == Event::Start) {
                if (!in && x_.depth() == 2 && x_.local() == "sheetData") {
                    in = true;
                    from = x_.to();
                } else if (in && x_.depth() == 3 && x_.local() == "row") {
                    if (!row(err)) return false;
                }
            } else if (e == Event::End && in && x_.depth() == 1) {
                to = x_.from();
                arrays();
                return true;
            }
        }
    }

private:
    bool row(std::string& err) {
        uint32_t r = nextRow_;
        if (const auto v = x_.attr("r"); v.data()) {
            if (!readUint(v, r) || r == 0 || r > kMaxRows) {
                err = "a row has the number '" + std::string(v) + "'";
                return false;
            }
            --r;
        }
        if (r >= kMaxRows) {
            err = "there are too many rows";
            return false;
        }
        nextRow_ = r + 1;
        if (r >= sheet_.rows.size()) sheet_.rows.resize(size_t{r} + 1);
        Row& row = sheet_.rows[r];
        if (const auto v = x_.attr("ht"); v.data()) {
            double h = 0;
            if (readDouble(v, h) && h >= 0 && isTrue(x_.attr("customHeight"))) row.height = h;
        }
        row.hidden = isTrue(x_.attr("hidden"));
        row.collapsed = isTrue(x_.attr("collapsed"));
        uint32_t n = 0;
        if (readUint(x_.attr("outlineLevel"), n)) row.outline = static_cast<uint8_t>(std::min(n, 7u));
        if (isTrue(x_.attr("customFormat")) && readUint(x_.attr("s"), n)) {
            row.style = n;
            row.styled = true;
        }
        uint32_t nextCol = 0;
        for (;;) {
            const Event e = x_.next();
            if (e == Event::Error || e == Event::Eof) {
                err = x_.error();
                return false;
            }
            if (e == Event::End && x_.depth() == 2) return true;
            if (e == Event::Start && x_.depth() == 4 && x_.local() == "c" && !cell(r, nextCol, err)) return false;
        }
    }

    bool cell(uint32_t r, uint32_t& nextCol, std::string& err) {
        uint32_t c = nextCol;
        if (const auto ref = x_.attr("r"); ref.data()) {
            uint32_t named = 0;
            if (!parseCell(ref, named, c) || named != r) {
                err = "a cell of row " + std::to_string(r + 1) + " is named '" + std::string(ref) + "'";
                return false;
            }
        }
        if (c >= kMaxCols) {
            err = "a row has too many cells";
            return false;
        }
        nextCol = c + 1;
        uint32_t style = 0, text = 0, stands = 0;
        readUint(x_.attr("s"), style);
        readUint(x_.attr("vm"), stands);  // a picture or a record, for a reader that knows it
        const std::string_view type = x_.attr("t");
        const bool dynamic = !x_.attr("cm").empty();  // its formula spills
        value_.clear();
        bool inValue = false, hasValue = false, formula = false, inlined = false;
        std::string fText, fRef;
        std::string_view fType, fShared;
        bool inFormula = false;
        for (bool open = true; open;) {
            switch (x_.next()) {
                case Event::Start: {
                    const auto name = x_.local();
                    if (name == "v") {
                        inValue = hasValue = true;
                    } else if (name == "f") {
                        inFormula = formula = true;
                        fType = x_.attr("t");
                        fShared = x_.attr("si");
                        fRef = std::string(x_.attr("ref"));
                    } else if (name == "is") {
                        if (!readText(book_, x_, xml_, value_, text)) {
                            err = x_.error();
                            return false;
                        }
                        inlined = true;
                    }
                    break;
                }
                case Event::Text:
                    if (inValue) x_.appendText(value_);
                    else if (inFormula) x_.appendText(fText);
                    break;
                case Event::End:
                    inValue = inFormula = false;
                    open = x_.depth() >= 4;
                    break;
                default: err = x_.error(); return false;
            }
        }
        Cell& out = sheet_.at(r, c);
        out.style = style;
        if (inlined) {
            out.kind = CellKind::String;
            out.str = text;
        } else if (hasValue && !setValue(out, type)) {
            err = "cell " + cellName(r, c) + " holds '" + value_.substr(0, 40) + "', which is not a value of its type";
            return false;
        }
        if (out.kind == CellKind::Error) out.str = stands;
        if (formula) setFormula(r, c, std::move(fText), fType, fShared, fRef, dynamic);
        return true;
    }

    bool setValue(Cell& out, std::string_view type) {
        if (type == "s") {
            uint32_t i = 0;
            if (!readUint(value_, i) || i >= ids_.size()) return false;
            out.kind = CellKind::String;
            out.str = ids_[i];
        } else if (type == "str" || type == "inlineStr") {
            unescapeUnits(value_);
            out.kind = CellKind::String;
            out.str = book_.intern(value_);
        } else if (type == "b") {
            out.kind = CellKind::Bool;
            out.num = isTrue(value_) ? 1 : 0;
        } else if (type == "e") {
            CellError e = CellError::Value;
            parseCellError(value_, e);
            out.kind = CellKind::Error;
            out.num = static_cast<double>(e);
        } else if (type == "d") {
            if (!parseIsoDate(value_, book_.date1904, out.num)) return false;
            out.kind = CellKind::Number;
        } else {
            if (value_.empty()) return true;
            if (!readDouble(value_, out.num)) return false;
            out.kind = CellKind::Number;
        }
        return true;
    }

    void setFormula(uint32_t r, uint32_t c, std::string text, std::string_view type, std::string_view shared,
                    const std::string& ref, bool dynamic) {
        if (type == "dataTable") return;  // a what-if table; its values stay
        if (type == "shared") {
            uint32_t si = 0;
            if (!readUint(shared, si)) return;
            if (!text.empty()) {
                shared_[si] = {formulaFromFile(text), r, c};
                text = shared_[si].text;
            } else if (const auto it = shared_.find(si); it != shared_.end()) {
                text = moveFormula(it->second.text, int64_t{r} - it->second.row, int64_t{c} - it->second.col);
            }
        } else {
            text = formulaFromFile(text);
        }
        if (text.empty()) return;
        Formula f;
        f.text = std::move(text);
        f.row = r;
        f.col = c;
        f.area = {index_, r, c, r, c};
        if (Area a; type == "array" && parseArea(ref, a) && a.r0 == r && a.c0 == c &&
                    (uint64_t{a.r1 - a.r0} + 1) * (uint64_t{a.c1 - a.c0} + 1) <= 4'000'000) {
            a.sheet = index_;
            f.area = a;
            f.array = !dynamic;
            f.spills = dynamic;
        }
        sheet_.formulas.push_back(std::move(f));
        sheet_.at(r, c).formula = static_cast<uint32_t>(sheet_.formulas.size());
    }

    // The cells an array formula fills know it, once all of them are read.
    void arrays() {
        for (size_t i = 0; i < sheet_.formulas.size(); ++i) {
            const Formula& f = sheet_.formulas[i];
            if (!(f.array || f.spills) || f.area.single()) continue;
            for (uint32_t r = f.area.r0; r <= f.area.r1 && r < sheet_.rows.size(); ++r)
                for (Cell& cell : sheet_.rows[r].cells)
                    if (f.area.holds(r, cell.col) && !cell.formula) cell.formula = static_cast<uint32_t>(i + 1);
        }
    }

    Book& book_;
    Sheet& sheet_;
    uint32_t index_;
    const std::vector<uint32_t>& ids_;
    std::string_view xml_;
    XmlReader x_;
    std::string value_;
    uint32_t nextRow_ = 0;
    std::unordered_map<uint32_t, SharedFormula> shared_;
};

}  // namespace

bool readSharedStrings(Book& book, std::string_view xml, std::vector<uint32_t>& ids, std::string& err) {
    XmlReader x(xml);
    std::string text;
    uint32_t id = 0;
    for (;;) {
        const Event e = x.next();
        if (e == Event::Eof) return true;
        if (e == Event::Start && x.depth() == 2 && x.local() == "si" && readText(book, x, xml, text, id)) {
            ids.push_back(id);
            continue;
        }
        if (e == Event::Error || !x.error().empty()) {
            err = x.error();
            return false;
        }
    }
}

bool readSheet(Book& book, uint32_t s, std::string_view xml, const std::vector<uint32_t>& ids, std::string& rest,
               std::string& err) {
    size_t from = 0, to = 0;
    if (!SheetPart(book, s, xml, ids).read(from, to, err)) return false;
    rest.assign(xml.substr(0, from));
    rest.append(xml.substr(to));
    return true;
}

// ---- writing the parts ---------------------------------------------------------

void SheetWriter::sheetData(uint32_t s, std::string& out) {
    const Sheet& sheet = *book_.sheets[s];
    out += "<sheetData>";
    for (uint32_t r = 0; r < sheet.rows.size(); ++r) {
        const Row& row = sheet.rows[r];
        const auto written = [](const Cell& c) { return c.kind != CellKind::Empty || c.style || c.formula; };
        const bool plain = !row.styled && row.height < 0 && !row.hidden && !row.outline && !row.collapsed;
        if (plain && std::none_of(row.cells.begin(), row.cells.end(), written)) continue;
        const std::string number = std::to_string(r + 1);
        out += "<row r=\"" + number + "\"";
        if (row.styled) out += " s=\"" + std::to_string(row.style) + "\" customFormat=\"1\"";
        if (row.height >= 0) {
            out += " ht=\"";
            appendNumber(out, row.height);
            out += "\" customHeight=\"1\"";
        }
        if (row.hidden) out += " hidden=\"1\"";
        if (row.outline) out += " outlineLevel=\"" + std::to_string(row.outline) + "\"";
        if (row.collapsed) out += " collapsed=\"1\"";
        out += '>';
        for (const Cell& c : row.cells) {
            if (!written(c)) continue;
            out += "<c r=\"";
            out += columnName(c.col);
            out += number;
            out += '"';
            if (c.style) {
                out += " s=\"";
                out += std::to_string(c.style);
                out += '"';
            }
            const Formula* f = c.formula ? &sheet.formulas[c.formula - 1] : nullptr;
            const bool anchor = f && f->row == r && f->col == c.col && formulaFits(book_, f->text);
            if (anchor && f->spills && dynamic) {
                out += " cm=\"" + std::to_string(dynamic) + "\"";
                spilled = true;
            }
            switch (c.kind) {
                case CellKind::String: out += anchor ? " t=\"str\"" : " t=\"s\""; break;
                case CellKind::Bool: out += " t=\"b\""; break;
                case CellKind::Error:
                    out += " t=\"e\"";
                    if (c.str) out += " vm=\"" + std::to_string(c.str) + "\"";
                    break;
                default: break;
            }
            out += '>';
            if (anchor) {
                const TableRef* in = nullptr;
                if (f->text.find('[') != std::string::npos)
                    for (const TableRef& t : book_.tables)
                        if (t.area.sheet == s && t.area.holds(r, c.col)) in = &t;
                if (f->array || f->spills) out += "<f t=\"array\" ref=\"" + areaName(f->area) + "\">";
                else out += "<f>";
                xmlEscape(out, formulaToFile(f->text, in));
                out += "</f>";
            }
            switch (c.kind) {
                case CellKind::Number:
                    out += "<v>";
                    appendNumber(out, c.num);
                    out += "</v>";
                    break;
                case CellKind::String:
                    out += "<v>";
                    if (anchor) {
                        appendSheetText(out, book_.text(c.str));
                    } else {
                        const auto [it, fresh] = index_.try_emplace(c.str, static_cast<uint32_t>(order_.size()));
                        if (fresh) order_.push_back(c.str);
                        ++uses_;
                        out += std::to_string(it->second);
                    }
                    out += "</v>";
                    break;
                case CellKind::Bool: out += c.num != 0 ? "<v>1</v>" : "<v>0</v>"; break;
                case CellKind::Error: {
                    // The two newest need more than a value in the file.
                    auto e = static_cast<CellError>(static_cast<int>(c.num));
                    if (e == CellError::Spill || e == CellError::Calc) e = CellError::Value;
                    out += "<v>";
                    out += cellErrorText(e);
                    out += "</v>";
                    break;
                }
                case CellKind::Empty: break;
            }
            out += "</c>";
        }
        out += "</row>";
    }
    out += "</sheetData>";
}

std::string SheetWriter::sharedStrings() const {
    std::string out =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<sst xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" count=\"" +
        std::to_string(uses_) + "\" uniqueCount=\"" + std::to_string(order_.size()) + "\">";
    for (const uint32_t id : order_) {
        if (const std::string* inner = book_.rich(id)) {
            out += "<si>" + *inner + "</si>";
            continue;
        }
        const std::string& text = book_.text(id);
        out += edgeSpace(text) ? "<si><t xml:space=\"preserve\">" : "<si><t>";
        appendSheetText(out, text);
        out += "</t></si>";
    }
    return out + "</sst>";
}

// ---- CSV -----------------------------------------------------------------------

namespace {

char guessDelimiter(std::string_view text) {
    static constexpr char kKinds[] = {',', ';', '\t', '|'};
    size_t counts[4] = {};
    bool quoted = false;
    int lines = 0;
    for (size_t i = 0; i < text.size() && lines < 10; ++i) {
        if (text[i] == '"') quoted = !quoted;
        if (quoted) continue;
        if (text[i] == '\n') ++lines;
        for (int k = 0; k < 4; ++k)
            if (text[i] == kKinds[k]) ++counts[k];
    }
    return kKinds[std::max_element(counts, counts + 4) - counts];
}

// A number as it is written plainly: not "007", not "1e5x", not "1,000".
bool plainNumber(std::string_view s, double& v) {
    if (s.empty() || s.size() > 40) return false;
    const size_t first = s[0] == '-' ? 1 : 0;
    if (first >= s.size() || !(isDigit(s[first]) || (s[first] == '.' && first + 1 < s.size() && isDigit(s[first + 1]))))
        return false;
    if (s[first] == '0' && first + 1 < s.size() && isDigit(s[first + 1])) return false;
    // A long run of digits is a card or account number a double would change.
    if (s.size() - first > 15 && std::all_of(s.begin() + static_cast<std::ptrdiff_t>(first), s.end(), isDigit)) return false;
    const auto r = util::from_chars(s.data(), s.data() + s.size(), v);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size() && std::isfinite(v);
}

}  // namespace

bool readCsv(Book& book, uint32_t s, std::string_view text, const CsvOptions& options, std::string& err) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    // Excel's own way of naming the delimiter.
    char delimiter = options.delimiter;
    if (text.starts_with("sep=") && text.size() > 5 && (text[5] == '\r' || text[5] == '\n')) {
        if (!delimiter) delimiter = text[4];
        text.remove_prefix(std::min(text.size(), text.find('\n') + 1));
    }
    if (!delimiter) delimiter = guessDelimiter(text);
    uint32_t r = options.row, c = options.col;
    std::string unquoted;
    size_t p = 0;
    while (p < text.size()) {
        std::string_view field;
        const bool quoted = text[p] == '"';
        if (quoted) {
            unquoted.clear();
            for (++p;; ++p) {
                if (p >= text.size()) {
                    err = "a quoted field that begins in row " + std::to_string(r + 1) + " does not end";
                    return false;
                }
                if (text[p] != '"') unquoted += text[p];
                else if (p + 1 < text.size() && text[p + 1] == '"') unquoted += text[p++];
                else break;
            }
            ++p;
            const size_t from = p;
            while (p < text.size() && text[p] != delimiter && text[p] != '\n' && text[p] != '\r') ++p;
            unquoted.append(text.substr(from, p - from));
            field = unquoted;
        } else {
            const size_t from = p;
            while (p < text.size() && text[p] != delimiter && text[p] != '\n' && text[p] != '\r') ++p;
            field = text.substr(from, p - from);
        }
        if (!field.empty() || quoted) {
            if (r >= kMaxRows || c >= kMaxCols) {
                err = "the text has more rows or columns than a sheet";
                return false;
            }
            double v = 0;
            if (options.types && !quoted && plainNumber(field, v)) {
                book.setNumber(s, r, c, v);
            } else if (options.types && !quoted && field.size() <= 5 && (foldCase(field) == "true" || foldCase(field) == "false")) {
                book.setBool(s, r, c, field.size() == 4);
            } else if (options.types && !quoted && field.size() >= 10 && field[4] == '-' &&
                       parseIsoDate(field, book.date1904, v)) {
                book.setNumber(s, r, c, v);
                book.sheets[s]->at(r, c).style = field.size() == 10 ? options.dateStyle : options.dateTimeStyle;
            } else {
                if (field.size() > 32767 * 4) {
                    err = "row " + std::to_string(r + 1) + " has a text longer than a cell holds";
                    return false;
                }
                book.setText(s, r, c, field);
            }
        }
        if (p >= text.size()) break;
        if (text[p] == delimiter) {
            ++c;
            ++p;
            continue;
        }
        p += text[p] == '\r' && p + 1 < text.size() && text[p + 1] == '\n' ? 2 : 1;
        ++r;
        c = options.col;
    }
    return true;
}

std::string writeCsv(const Book& book, uint32_t s, const Area& area, const CsvOptions& options) {
    const Sheet& sheet = *book.sheets[s];
    const char delimiter = options.delimiter ? options.delimiter : ',';
    std::string out, field;
    for (uint32_t r = area.r0; r <= area.r1; ++r) {
        for (uint32_t c = area.c0; c <= area.c1; ++c) {
            if (c > area.c0) out += delimiter;
            const Cell* cell = sheet.find(r, c);
            if (!cell) continue;
            field.clear();
            switch (cell->kind) {
                case CellKind::Empty: break;
                case CellKind::Bool: field = cell->num != 0 ? "TRUE" : "FALSE"; break;
                case CellKind::Error: field = cellErrorText(static_cast<CellError>(static_cast<int>(cell->num))); break;
                case CellKind::String:
                    field = book.text(cell->str);
                    if (options.excelSafe && !field.empty() && std::string_view("=+-@\t\r").find(field[0]) != std::string_view::npos)
                        field.insert(field.begin(), '\'');
                    break;
                case CellKind::Number: {
                    DateParts d;
                    if (!book.isDate(cell->style) || !serialToDate(cell->num, book.date1904, d)) {
                        appendNumber(field, cell->num);
                        break;
                    }
                    char buf[48];
                    const bool time = book.dateStyles[cell->style] == 2 || cell->num != std::floor(cell->num);
                    if (book.dateStyles[cell->style] != 2) {
                        std::snprintf(buf, sizeof buf, "%04d-%02d-%02d%s", d.year, d.month, d.day, time ? "T" : "");
                        field += buf;
                    }
                    if (time) {
                        std::snprintf(buf, sizeof buf, "%02d:%02d:%02d", d.hour, d.minute, d.second);
                        field += buf;
                    }
                    break;
                }
            }
            const bool quote = field.find(delimiter) != std::string::npos ||
                               field.find_first_of("\"\r\n") != std::string::npos || edgeSpace(field);
            if (!quote) {
                out += field;
                continue;
            }
            out += '"';
            for (const char ch : field) {
                if (ch == '"') out += '"';
                out += ch;
            }
            out += '"';
        }
        out += "\r\n";
    }
    return out;
}

}  // namespace bro::office
