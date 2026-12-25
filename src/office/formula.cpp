#include "office/formula.h"
#include "util/from_chars.h"

#include <algorithm>
#include <charconv>

namespace bro::office {

namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool isNameChar(char c) {
    return isDigit(c) || isAlpha(c) || c == '_' || c == '.' || c == '\\' || c == '?' || static_cast<uint8_t>(c) >= 0x80;
}
bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    return out;
}

// One corner of a reference: `$A$1`, `$A` (row absent) or `$1` (column absent).
struct Corner {
    bool hasCol = false, hasRow = false, absCol = false, absRow = false;
    uint32_t row = 0, col = 0;
};

bool readCorner(std::string_view s, size_t& at, Corner& out) {
    size_t p = at;
    Corner k;
    if (p < s.size() && s[p] == '$') {
        k.absCol = true;
        ++p;
    }
    uint32_t col = 0;
    size_t letters = 0;
    while (p < s.size() && isAlpha(s[p]) && letters < 4) {
        col = col * 26 + static_cast<uint32_t>((s[p] & 0x5F) - 'A' + 1);
        ++p;
        ++letters;
    }
    if (letters > 3 || col > kMaxCols) return false;
    k.hasCol = letters > 0;
    if (k.hasCol) k.col = col - 1;
    size_t q = p;
    if (!k.hasCol) {  // `$1`: the dollar was the row's
        k.absRow = k.absCol;
        k.absCol = false;
    } else if (q < s.size() && s[q] == '$') {
        k.absRow = true;
        ++q;
    }
    uint32_t row = 0;
    size_t digits = 0;
    while (q < s.size() && isDigit(s[q]) && digits < 8) {
        row = row * 10 + static_cast<uint32_t>(s[q] - '0');
        ++q;
        ++digits;
    }
    if (digits > 0) {
        if (row == 0 || row > kMaxRows) return false;
        k.hasRow = true;
        k.row = row - 1;
        p = q;
    } else {
        k.absRow = false;
    }
    if (!k.hasCol && !k.hasRow) return false;
    at = p;
    out = k;
    return true;
}

// A reference at `at`: a cell, or two corners of one kind with ':' between.
bool readRef(std::string_view s, size_t at, Token& t) {
    size_t p = at;
    Corner a, b;
    if (!readCorner(s, p, a)) return false;
    const auto ends = [&](size_t i) { return i >= s.size() || !(isNameChar(s[i]) || s[i] == '(' || s[i] == '!' || s[i] == '['); };
    size_t q = p;
    bool two = false;
    if (q < s.size() && s[q] == ':') {
        ++q;
        two = readCorner(s, q, b) && b.hasCol == a.hasCol && b.hasRow == a.hasRow && ends(q);
    }
    if (!two) {
        if (!a.hasCol || !a.hasRow || !ends(p)) return false;
        b = a;
        t.refKind = Token::RefKind::Cell;
        t.to = p;
    } else {
        t.refKind = !a.hasRow ? Token::RefKind::Columns : !a.hasCol ? Token::RefKind::Rows : Token::RefKind::Area;
        t.to = q;
    }
    if (!a.hasRow) b.row = kMaxRows - 1;
    if (!a.hasCol) b.col = kMaxCols - 1;
    t.kind = Token::Kind::Ref;
    t.bodyFrom = at;
    t.r0 = a.row;
    t.c0 = a.col;
    t.r1 = b.row;
    t.c1 = b.col;
    t.absR0 = a.absRow;
    t.absC0 = a.absCol;
    t.absR1 = b.absRow;
    t.absC1 = b.absCol;
    return true;
}

// Brackets balanced from s[at] == '[', a ' inside escaping what follows it.
size_t closeBracket(std::string_view s, size_t at) {
    int depth = 0;
    for (size_t i = at; i < s.size(); ++i) {
        if (s[i] == '\'' && depth > 0) ++i;
        else if (s[i] == '[') ++depth;
        else if (s[i] == ']' && --depth == 0) return i + 1;
    }
    return std::string_view::npos;
}

}  // namespace

std::vector<Token> formulaTokens(std::string_view s) {
    std::vector<Token> out;
    size_t p = 0;
    const auto bad = [&](size_t at, std::string why) {
        Token t;
        t.kind = Token::Kind::Bad;
        t.from = at;
        t.to = s.size();
        t.text = std::move(why);
        out.push_back(std::move(t));
        out.emplace_back();
        return out;
    };
    for (;;) {
        Token t;
        while (p < s.size() && isSpace(s[p])) {
            ++p;
            t.spaced = true;
        }
        t.from = t.to = p;
        if (p >= s.size()) {
            out.push_back(std::move(t));
            return out;
        }
        const char c = s[p];
        // Where what is on another workbook's sheet begins: after the '!' of [1]Rates!A1.
        size_t other = 0;
        if (c == '[') {
            size_t q = closeBracket(s, p);
            while (q < s.size() && (isNameChar(s[q]) || s[q] == ':')) ++q;
            if (q < s.size() && s[q] == '!') other = q + 1;
        }
        const auto one = [&](Token::Kind k) {
            t.kind = k;
            t.to = p + 1;
            t.text = std::string(1, c);
        };
        if (c == '"') {
            size_t q = p + 1;
            for (;; ++q) {
                if (q >= s.size()) return bad(p, "a text does not end");
                if (s[q] != '"') t.text += s[q];
                else if (q + 1 < s.size() && s[q + 1] == '"') t.text += s[q++];
                else break;
            }
            t.kind = Token::Kind::Text;
            t.to = q + 1;
        } else if (c == '#') {
            static constexpr std::string_view kErrors[] = {"#NULL!", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?",
                                                           "#NUM!",  "#N/A",    "#SPILL!", "#CALC!"};
            const std::string rest = upper(s.substr(p, 8));
            for (const std::string_view e : kErrors)
                if (rest.starts_with(e)) {
                    t.kind = Token::Kind::Error;
                    t.text = std::string(e);
                    t.to = p + e.size();
                }
            if (t.kind != Token::Kind::Error) {  // A1#: all that the formula in A1 fills
                const Token::Kind was = out.empty() || t.spaced ? Token::Kind::End : out.back().kind;
                if (was != Token::Kind::Ref && was != Token::Kind::Name && was != Token::Kind::Close)
                    return bad(p, "'#' is not part of a formula");
                one(Token::Kind::Op);
            }
        } else if (c == '(') {
            one(Token::Kind::Open);
        } else if (c == ')') {
            one(Token::Kind::Close);
        } else if (c == '{') {
            one(Token::Kind::OpenArray);
        } else if (c == '}') {
            one(Token::Kind::CloseArray);
        } else if (c == ',') {
            one(Token::Kind::Comma);
        } else if (c == ';') {
            one(Token::Kind::Semicolon);
        } else if (std::string_view("+-*/^&=<>%:@").find(c) != std::string_view::npos) {
            one(Token::Kind::Op);
            if (p + 1 < s.size() && ((c == '<' && (s[p + 1] == '=' || s[p + 1] == '>')) || (c == '>' && s[p + 1] == '='))) {
                t.text += s[p + 1];
                t.to = p + 2;
            }
        } else if (c == '[' && !other) {
            const size_t end = closeBracket(s, p);
            if (end == std::string_view::npos) return bad(p, "a '[' is not closed");
            if (end < s.size() && isNameChar(s[end])) return bad(p, "a reference to another workbook");
            t.kind = Token::Kind::Struct;
            t.text.clear();
            t.sheet = std::string(s.substr(p + 1, end - p - 2));
            t.to = end;
        } else if ((isDigit(c) || c == '.') && !readRef(s, p, t)) {
            const char* end = s.data() + s.size();
            const auto r = util::from_chars(s.data() + p, end, t.num);
            if (r.ptr == s.data() + p) return bad(p, "a number is not finished");
            t.kind = Token::Kind::Number;
            t.to = static_cast<size_t>(r.ptr - s.data());
        } else if (t.kind == Token::Kind::End) {
            // A sheet's name first, quoted or not, then what is on it.
            size_t q = p;
            if (other) {
                t.sheet = std::string(s.substr(p, other - 1 - p));
                t.onSheet = true;
                q = other;
            } else if (c == '\'') {
                ++q;
                for (;; ++q) {
                    if (q >= s.size()) return bad(p, "a sheet's name does not end");
                    if (s[q] != '\'') t.sheet += s[q];
                    else if (q + 1 < s.size() && s[q + 1] == '\'') t.sheet += s[q++];
                    else break;
                }
                ++q;
                if (q >= s.size() || s[q] != '!') return bad(p, "a sheet's name without a '!'");
                t.onSheet = true;
                ++q;
            } else if (!readRef(s, p, t)) {
                while (q < s.size() && isNameChar(s[q])) ++q;
                if (q == p) return bad(p, std::string("'") + c + "' is not part of a formula");
                if (q < s.size() && s[q] == ':') {  // Jan:Mar!A1, on each sheet from one to the other
                    size_t e = q + 1;
                    while (e < s.size() && isNameChar(s[e])) ++e;
                    if (e > q + 1 && e < s.size() && s[e] == '!') q = e;
                }
                if (q < s.size() && s[q] == '!') {
                    t.sheet = std::string(s.substr(p, q - p));
                    t.onSheet = true;
                    ++q;
                }
            }
            t.external = t.onSheet && t.sheet.find('[') != std::string::npos;
            if (t.kind != Token::Kind::Ref) {
                if (t.onSheet && s.substr(q).starts_with("#REF!")) {
                    t.kind = Token::Kind::Error;
                    t.text = "#REF!";
                    t.to = q + 5;
                } else if (!t.onSheet || !readRef(s, q, t)) {
                    size_t e = t.onSheet ? q : p;
                    const size_t nameFrom = e;
                    while (e < s.size() && isNameChar(s[e])) ++e;
                    if (e == nameFrom) return bad(p, "a sheet's name with nothing after it");
                    t.kind = Token::Kind::Name;
                    t.text = std::string(s.substr(nameFrom, e - nameFrom));
                    t.to = e;
                    if (e < s.size() && s[e] == '[') {
                        const size_t end = closeBracket(s, e);
                        if (end == std::string_view::npos) return bad(e, "a '[' is not closed");
                        t.kind = Token::Kind::Struct;
                        t.sheet = std::string(s.substr(e + 1, end - e - 2));
                        t.to = end;
                    }
                }
            }
        }
        p = t.to;
        out.push_back(std::move(t));
    }
}

// ---- the tree ------------------------------------------------------------------

namespace {

using ExprPtr = std::shared_ptr<const Expr>;
using Op = Expr::Op;

class Parser {
public:
    explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

    ExprPtr parse(std::string& err) {
        ExprPtr e = expression(0);
        if (error_.empty() && peek().kind != Token::Kind::End) {
            error_ = peek().kind == Token::Kind::Bad ? peek().text : "something is left over after the formula";
            failedAt_ = peek().from;
        }
        err = error_;
        return error_.empty() ? e : nullptr;
    }
    /// Where in the text the token is that parse() failed at.
    size_t failedAt() const { return failedAt_; }

private:
    const Token& peek() const { return tokens_[at_]; }
    Token take() {
        taken_ = at_;
        return at_ + 1 < tokens_.size() ? tokens_[at_++] : tokens_[at_];
    }
    ExprPtr fail(std::string why) {
        if (error_.empty()) {
            error_ = std::move(why);
            failedAt_ = tokens_[taken_].from;
        }
        return nullptr;
    }
    static ExprPtr node(Expr e) { return std::make_shared<const Expr>(std::move(e)); }

    // The binary operator next and how tightly it binds; 0 for none.
    int binary(Op& op) const {
        const Token& t = peek();
        if (t.kind != Token::Kind::Op) return 0;
        static constexpr struct {
            std::string_view text;
            Op op;
            int level;
        } kOps[] = {{"=", Op::Eq, 1},  {"<>", Op::Ne, 1}, {"<", Op::Lt, 1},  {"<=", Op::Le, 1},
                    {">", Op::Gt, 1},  {">=", Op::Ge, 1}, {"&", Op::Join, 2}, {"+", Op::Add, 3},
                    {"-", Op::Sub, 3}, {"*", Op::Mul, 4}, {"/", Op::Div, 4},  {"^", Op::Pow, 5}};
        for (const auto& k : kOps)
            if (t.text == k.text) {
                op = k.op;
                return k.level;
            }
        return 0;
    }

    ExprPtr expression(int least) {
        if (++depth_ > kMaxNesting) return fail("the formula is nested too deeply");
        ExprPtr left = unary();
        while (left && error_.empty()) {
            Op op{};
            const int level = binary(op);
            if (level == 0 || level <= least) break;
            if (++joined_ > kMaxJoined) return fail("the formula joins too many terms");
            take();
            ExprPtr right = expression(level);
            if (!right) break;
            Expr e;
            e.kind = Expr::Kind::Binary;
            e.op = op;
            e.args = {left, right};
            left = node(std::move(e));
        }
        --depth_;
        return error_.empty() ? left : nullptr;
    }

    // A sign binds tighter than '^': -2^2 is 4 in a spreadsheet.
    ExprPtr unary() {
        const Token& t = peek();
        if (t.kind == Token::Kind::Op && (t.text == "-" || t.text == "+" || t.text == "@")) {
            const Op op = t.text == "-" ? Op::Sub : t.text == "+" ? Op::Add : Op::At;
            take();
            if (++depth_ > kMaxNesting) return fail("the formula is nested too deeply");
            ExprPtr of = unary();
            --depth_;
            if (!of) return nullptr;
            Expr e;
            e.kind = Expr::Kind::Unary;
            e.op = op;
            e.args = {of};
            return node(std::move(e));
        }
        ExprPtr v = reference();
        while (v && peek().kind == Token::Kind::Op && peek().text == "%") {
            take();
            Expr e;
            e.kind = Expr::Kind::Percent;
            e.args = {v};
            v = node(std::move(e));
        }
        return v;
    }

    static bool refers(const Expr& e) {
        return e.kind == Expr::Kind::Ref || e.kind == Expr::Kind::Name || e.kind == Expr::Kind::Struct ||
               e.kind == Expr::Kind::Call ||
               (e.kind == Expr::Kind::Binary && (e.op == Op::Range || e.op == Op::Meet || e.op == Op::Union));
    }

    // What follows an operand directly: A1#, and LAMBDA(x,x+1)(3).
    ExprPtr operand() {
        ExprPtr e = primary();
        while (e && !peek().spaced) {
            const bool spill = peek().kind == Token::Kind::Op && peek().text == "#";
            if (!spill && (peek().kind != Token::Kind::Open || e->kind != Expr::Kind::Call)) break;
            if (++joined_ > kMaxJoined) return fail("the formula joins too many terms");
            take();
            Expr c;
            c.kind = Expr::Kind::Call;
            if (spill) c.text = "ANCHORARRAY";
            c.args = {e};
            if (!spill && !arguments(c, "a function")) return nullptr;
            e = node(std::move(c));
        }
        return e;
    }

    // A call's arguments and its ')', the '(' being taken.
    bool arguments(Expr& e, const std::string& of) {
        if (peek().kind != Token::Kind::Close) {
            for (;;) {
                const Token::Kind k = peek().kind;
                if (k == Token::Kind::Comma || k == Token::Kind::Close) {
                    e.args.push_back(node(Expr{}));  // left out: IF(a,,b)
                } else {
                    ExprPtr arg = expression(0);
                    if (!arg) return false;
                    e.args.push_back(std::move(arg));
                }
                if (peek().kind != Token::Kind::Comma) break;
                take();
            }
        }
        if (take().kind != Token::Kind::Close) {
            fail("a ')' is missing after " + of);
            return false;
        }
        if (e.args.size() > 255) {
            fail(of + " has too many arguments");
            return false;
        }
        return true;
    }

    ExprPtr reference() {
        ExprPtr left = operand();
        while (left && refers(*left)) {
            const Token& t = peek();
            const bool range = t.kind == Token::Kind::Op && t.text == ":";
            const bool meet = t.spaced && (t.kind == Token::Kind::Ref || t.kind == Token::Kind::Name || t.kind == Token::Kind::Struct);
            if (!range && !meet) break;
            if (++joined_ > kMaxJoined) return fail("the formula joins too many terms");
            if (range) take();
            ExprPtr right = operand();
            if (!right) return nullptr;
            Expr e;
            e.kind = Expr::Kind::Binary;
            e.op = range ? Op::Range : Op::Meet;
            e.args = {left, right};
            left = node(std::move(e));
        }
        return left;
    }

    ExprPtr primary() {
        const Token t = take();
        Expr e;
        if (t.external) return fail("a reference to another workbook");
        switch (t.kind) {
            case Token::Kind::Number:
                e.kind = Expr::Kind::Number;
                e.num = t.num;
                return node(std::move(e));
            case Token::Kind::Text:
                e.kind = Expr::Kind::Text;
                e.text = t.text;
                return node(std::move(e));
            case Token::Kind::Error:
                e.kind = Expr::Kind::Error;
                parseCellError(t.text, e.error);
                return node(std::move(e));
            case Token::Kind::Ref:
                e.kind = Expr::Kind::Ref;
                e.sheet = t.sheet;
                e.onSheet = t.onSheet;
                e.area = {0, std::min(t.r0, t.r1), std::min(t.c0, t.c1), std::max(t.r0, t.r1), std::max(t.c0, t.c1)};
                return node(std::move(e));
            case Token::Kind::Struct:
                e.kind = Expr::Kind::Struct;
                e.text = t.text;
                e.columns = t.sheet;
                return node(std::move(e));
            case Token::Kind::Name: return name(t);
            case Token::Kind::OpenArray: return array();
            case Token::Kind::Open: {
                ExprPtr in = expression(0);
                if (!in) return nullptr;
                while (peek().kind == Token::Kind::Comma) {  // (A1:A2,C1:C2) is both areas
                    if (++joined_ > kMaxJoined) return fail("the formula joins too many terms");
                    take();
                    ExprPtr more = expression(0);
                    if (!more) return nullptr;
                    Expr u;
                    u.kind = Expr::Kind::Binary;
                    u.op = Op::Union;
                    u.args = {in, more};
                    in = node(std::move(u));
                }
                if (take().kind != Token::Kind::Close) return fail("a ')' is missing");
                return in;
            }
            case Token::Kind::Bad: return fail(t.text);
            case Token::Kind::End: return fail("the formula is not finished");
            default: return fail("'" + t.text + "' is out of place");
        }
    }

    ExprPtr name(const Token& t) {
        Expr e;
        const std::string up = upper(t.text);
        if (peek().kind == Token::Kind::Open && !peek().spaced) {
            take();
            e.kind = Expr::Kind::Call;
            e.text = up;
            return arguments(e, up) ? node(std::move(e)) : nullptr;
        }
        if (!t.onSheet && (up == "TRUE" || up == "FALSE")) {
            e.kind = Expr::Kind::Bool;
            e.num = up == "TRUE" ? 1 : 0;
            return node(std::move(e));
        }
        e.kind = Expr::Kind::Name;
        e.text = t.text;
        e.sheet = t.sheet;
        e.onSheet = t.onSheet;
        return node(std::move(e));
    }

    // {1,2;3,4}: constants only.
    ExprPtr array() {
        Expr e;
        e.kind = Expr::Kind::Array;
        uint32_t cols = 0;
        for (;;) {
            Token t = take();
            bool minus = false;
            if (t.kind == Token::Kind::Op && (t.text == "-" || t.text == "+")) {
                minus = t.text == "-";
                t = take();
                if (t.kind != Token::Kind::Number) return fail("an array holds only constants");
            }
            Expr item;
            if (t.kind == Token::Kind::Number) {
                item.kind = Expr::Kind::Number;
                item.num = minus ? -t.num : t.num;
            } else if (t.kind == Token::Kind::Text) {
                item.kind = Expr::Kind::Text;
                item.text = t.text;
            } else if (t.kind == Token::Kind::Error) {
                item.kind = Expr::Kind::Error;
                parseCellError(t.text, item.error);
            } else if (t.kind == Token::Kind::Name && (upper(t.text) == "TRUE" || upper(t.text) == "FALSE")) {
                item.kind = Expr::Kind::Bool;
                item.num = upper(t.text) == "TRUE" ? 1 : 0;
            } else {
                return fail("an array holds only constants");
            }
            e.args.push_back(node(std::move(item)));
            ++cols;
            const Token::Kind k = take().kind;
            if (k == Token::Kind::Comma) continue;
            if (k != Token::Kind::Semicolon && k != Token::Kind::CloseArray) return fail("an array is not finished");
            if (e.arrayCols && e.arrayCols != cols) return fail("an array's rows are of different lengths");
            e.arrayCols = cols;
            cols = 0;
            if (k == Token::Kind::CloseArray) return node(std::move(e));
        }
    }

    // The tree is walked by recursion, so its depth is bounded: by nesting, and
    // by the terms one operator after another makes a chain of.
    static constexpr int kMaxNesting = 128;
    static constexpr int kMaxJoined = 1000;

    std::vector<Token> tokens_;
    size_t at_ = 0;
    size_t taken_ = 0;     // the token taken last
    size_t failedAt_ = 0;  // in the text
    int depth_ = 0;
    int joined_ = 0;
    std::string error_;
};

// Whether `e` stands for more than one cell where it is; `inArray` when what
// is around it works over whole ranges anyway.
bool manyCells(const Expr& e) {
    switch (e.kind) {
        case Expr::Kind::Ref: return !e.area.single();
        case Expr::Kind::Array: return e.args.size() > 1;
        case Expr::Kind::Struct:
            return e.columns.find('@') == std::string::npos && upper(e.columns).find("#THIS ROW") == std::string::npos;
        case Expr::Kind::Binary:
            if (e.op == Op::Range || e.op == Op::Union) return true;
            [[fallthrough]];
        case Expr::Kind::Percent:
            return std::any_of(e.args.begin(), e.args.end(), [](const ExprPtr& a) { return manyCells(*a); });
        case Expr::Kind::Unary:
            return e.op != Op::At && manyCells(*e.args[0]);
        case Expr::Kind::Call: {
            if (const FunctionInfo* f = functionInfo(e.text)) {
                if (f->manyCells) return true;
                const std::string_view params = f->params;
                for (size_t i = 0; i < e.args.size() && !params.empty(); ++i) {
                    const char p = params[std::min(i, params.size() - 1)];
                    if (p != 'r' && p != 'a' && manyCells(*e.args[i])) return true;
                }
                return false;
            }
            // Those that take their arguments as they need them.
            if (e.text.empty() || e.text == "ANCHORARRAY") return true;
            if (e.text == "IF" || e.text == "IFERROR" || e.text == "IFNA" || e.text == "IFS" || e.text == "SWITCH" ||
                e.text == "CHOOSE" || e.text == "LET" || e.text == "LAMBDA")
                return std::any_of(e.args.begin(), e.args.end(), [](const ExprPtr& a) { return manyCells(*a); });
            return false;
        }
        default: return false;
    }
}

bool arrayInside(const Expr& e) {
    if (e.kind == Expr::Kind::Call) {
        const FunctionInfo* f = functionInfo(e.text);
        const std::string_view params = f ? f->params : "";
        for (size_t i = 0; i < e.args.size(); ++i) {
            const Expr& a = *e.args[i];
            const char p = params.empty() ? 's' : params[std::min(i, params.size() - 1)];
            if (p == 'a') continue;  // it works over whole ranges by itself
            // A plain range is what these take; arithmetic on one is not.
            const bool plain = a.kind == Expr::Kind::Ref || a.kind == Expr::Kind::Struct || a.kind == Expr::Kind::Array ||
                               a.kind == Expr::Kind::Name ||
                               (a.kind == Expr::Kind::Binary && (a.op == Op::Range || a.op == Op::Meet || a.op == Op::Union));
            if (p == 'r' && !plain && manyCells(a)) return true;
            if (arrayInside(a)) return true;
        }
        return false;
    }
    return std::any_of(e.args.begin(), e.args.end(), [](const ExprPtr& a) { return arrayInside(*a); });
}

}  // namespace

std::shared_ptr<const Expr> parseFormula(std::string_view text, std::string& err) { return parseFormula(text, err, nullptr); }

std::shared_ptr<const Expr> parseFormula(std::string_view text, std::string& err, size_t* at) {
    if (at) *at = 0;
    if (text.size() > 32768) {
        err = "the formula is longer than 32768 characters";
        return nullptr;
    }
    Parser parser(formulaTokens(text));
    auto e = parser.parse(err);
    if (at && !e) *at = parser.failedAt();
    return e;
}

bool formulaNeedsArray(const Expr& e) {
    // A range alone is one cell of it (=A1:A3), as it always was.
    if (e.kind == Expr::Kind::Ref || e.kind == Expr::Kind::Struct || e.kind == Expr::Kind::Name) return false;
    return manyCells(e) || arrayInside(e);
}

// ---- text rewritten --------------------------------------------------------------

std::string quoteSheet(std::string_view name) {
    bool plain = !name.empty() && !isDigit(name[0]) &&
                 std::all_of(name.begin(), name.end(), [](char c) { return isAlpha(c) || isDigit(c) || c == '_'; });
    uint32_t r, c;
    if (plain && (parseCell(name, r, c) || upper(name) == "R" || upper(name) == "C" || upper(name) == "TRUE" ||
                  upper(name) == "FALSE"))
        plain = false;  // it reads as something else
    if (plain) return std::string(name);
    std::string out = "'";
    for (const char ch : name) {
        out += ch;
        if (ch == '\'') out += '\'';
    }
    return out + "'";
}

namespace {

// `text` with some of its tokens replaced: `change` answers a token's new text,
// or leaves `keep` true.
template <typename Change>
std::string rewrite(std::string_view text, Change change) {
    const std::vector<Token> tokens = formulaTokens(text);
    std::string out;
    size_t done = 0;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == Token::Kind::Bad || t.kind == Token::Kind::End) break;
        bool keep = true;
        const std::string now = change(t, tokens[i + 1], keep);
        if (keep) continue;
        out.append(text.substr(done, t.from - done));
        out += now;
        done = t.to;
    }
    out.append(text.substr(done));
    return out;
}

// The functions a file spells with a prefix, being newer than the format.
bool needsPrefix(const std::string& f) {
    static constexpr std::string_view kNewer[] = {
        "ACOT", "ACOTH", "AGGREGATE", "ANCHORARRAY", "ARABIC", "ARRAYTOTEXT", "BASE", "BETA.DIST", "BETA.INV", "BINOM.DIST",
        "BINOM.DIST.RANGE", "BINOM.INV", "BITAND", "BITLSHIFT", "BITOR", "BITRSHIFT", "BITXOR", "BYCOL", "BYROW", "CEILING.MATH",
        "CEILING.PRECISE", "CHISQ.DIST", "CHISQ.DIST.RT", "CHISQ.INV", "CHISQ.INV.RT", "CHISQ.TEST", "CHOOSECOLS", "CHOOSEROWS",
        "COMBINA", "CONCAT", "CONFIDENCE.NORM", "CONFIDENCE.T", "COT", "COTH", "COVARIANCE.P", "COVARIANCE.S", "CSC", "CSCH", "DAYS",
        "DECIMAL", "DROP", "ENCODEURL", "ERF.PRECISE", "ERFC.PRECISE", "EXPAND", "EXPON.DIST", "F.DIST", "F.DIST.RT", "F.INV",
        "F.INV.RT", "F.TEST", "FILTER", "FLOOR.MATH", "FLOOR.PRECISE", "FORECAST.LINEAR", "FORMULATEXT", "GAMMA", "GAMMA.DIST",
        "GAMMA.INV", "GAMMALN.PRECISE", "GAUSS", "GROUPBY", "HSTACK", "HYPGEOM.DIST", "IFNA", "IFS", "IMCOSH", "IMCOT", "IMCSC", "IMCSCH", "IMSEC",
        "IMSECH", "IMSINH", "IMTAN", "ISFORMULA", "ISOMITTED", "ISOWEEKNUM", "LAMBDA", "LET", "LOGNORM.DIST", "LOGNORM.INV", "MAKEARRAY",
        "MAP", "MAXIFS", "MINIFS", "MODE.MULT", "MODE.SNGL", "MUNIT", "NEGBINOM.DIST", "NORM.DIST", "NORM.INV", "NORM.S.DIST",
        "NORM.S.INV", "NUMBERVALUE", "PDURATION", "PERCENTILE.EXC", "PERCENTILE.INC", "PERCENTOF", "PERCENTRANK.EXC", "PERCENTRANK.INC",
        "PERMUTATIONA", "PHI", "PIVOTBY", "POISSON.DIST", "QUARTILE.EXC", "QUARTILE.INC", "RANDARRAY", "RANK.AVG", "RANK.EQ", "REDUCE",
        "REGEXEXTRACT", "REGEXREPLACE", "REGEXTEST", "RRI", "SCAN", "SEC", "SECH", "SEQUENCE", "SHEET", "SHEETS", "SINGLE", "SKEW.P",
        "SORT", "SORTBY", "STDEV.P", "STDEV.S", "SWITCH", "T.DIST", "T.DIST.2T", "T.DIST.RT", "T.INV", "T.INV.2T", "T.TEST", "TAKE",
        "TEXTAFTER", "TEXTBEFORE", "TEXTJOIN", "TEXTSPLIT", "TOCOL", "TOROW", "TRIMRANGE", "UNICHAR", "UNICODE", "UNIQUE",
        "VALUETOTEXT", "VAR.P", "VAR.S", "VSTACK", "WEIBULL.DIST", "WRAPCOLS", "WRAPROWS", "XLOOKUP", "XMATCH", "XOR", "Z.TEST"};
    return std::binary_search(std::begin(kNewer), std::end(kNewer), std::string_view(f));
}

// A1# and @A1 as the functions a file has for them.
std::string anchorsToFile(std::string_view text) {
    if (text.find_first_of("#@") == std::string_view::npos) return std::string(text);
    const std::vector<Token> tokens = formulaTokens(text);
    if (tokens.size() < 2 || tokens[tokens.size() - 2].kind == Token::Kind::Bad) return std::string(text);
    std::string out(text);
    std::vector<std::pair<size_t, std::string>> put;  // where, and what goes in
    std::vector<size_t> drop;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind != Token::Kind::Op) continue;
        if (t.text == "#" && i > 0) {
            size_t first = i - 1;
            if (tokens[first].kind == Token::Kind::Close) {  // INDEX(A:A,3)#
                for (int depth = 0; first > 0; --first) {
                    depth += tokens[first].kind == Token::Kind::Close ? 1 : tokens[first].kind == Token::Kind::Open ? -1 : 0;
                    if (depth == 0) break;
                }
                if (first > 0 && tokens[first - 1].kind == Token::Kind::Name && !tokens[first].spaced) --first;
            }
            put.emplace_back(tokens[first].from, "ANCHORARRAY(");
            put.emplace_back(t.from, ")");
            drop.push_back(t.from);
        } else if (t.text == "@") {
            size_t last = i + 1;
            if (tokens[last].kind == Token::Kind::Name && tokens[last + 1].kind == Token::Kind::Open) ++last;
            if (tokens[last].kind == Token::Kind::Open) {
                for (int depth = 0; last + 1 < tokens.size(); ++last) {
                    depth += tokens[last].kind == Token::Kind::Open ? 1 : tokens[last].kind == Token::Kind::Close ? -1 : 0;
                    if (depth == 0) break;
                }
            }
            if (tokens[last].kind == Token::Kind::End) continue;
            if (tokens[last + 1].kind == Token::Kind::Op && tokens[last + 1].text == "#") ++last;
            put.emplace_back(t.from, "SINGLE(");
            put.emplace_back(tokens[last].to, ")");
            drop.push_back(t.from);
        }
    }
    // From the end back, so that the places before stay good.
    for (size_t at = text.size() + 1; at-- > 0;) {
        if (std::find(drop.begin(), drop.end(), at) != drop.end()) out.erase(at, 1);
        std::string here;
        for (const auto& [where, what] : put)
            if (where == at) here += what;
        out.insert(at, here);
    }
    return out;
}

// And back: ANCHORARRAY(A1) and SINGLE(A1) as people type them.
std::string anchorsFromFile(std::string text) {
    const std::vector<Token> tokens = formulaTokens(text);
    for (size_t i = tokens.size(); i-- > 0;) {
        if (i + 3 >= tokens.size() || tokens[i].kind != Token::Kind::Name || tokens[i + 1].kind != Token::Kind::Open) continue;
        const Token& of = tokens[i + 2];
        if ((of.kind != Token::Kind::Ref && of.kind != Token::Kind::Name) || tokens[i + 3].kind != Token::Kind::Close) continue;
        const std::string f = upper(tokens[i].text), in = text.substr(of.from, of.to - of.from);
        if (f == "ANCHORARRAY") text.replace(tokens[i].from, tokens[i + 3].to - tokens[i].from, in + "#");
        else if (f == "SINGLE") text.replace(tokens[i].from, tokens[i + 3].to - tokens[i].from, "@" + in);
    }
    return text;
}

}  // namespace

std::string moveFormula(std::string_view text, int64_t rows, int64_t cols) {
    return rewrite(text, [&](const Token& t, const Token&, bool& keep) -> std::string {
        if (t.kind != Token::Kind::Ref) return {};
        keep = false;
        const std::string sheet(text.substr(t.from, t.bodyFrom - t.from));
        const bool hasRow = t.refKind != Token::RefKind::Columns, hasCol = t.refKind != Token::RefKind::Rows;
        bool lost = false;
        const auto corner = [&](uint32_t r, uint32_t c, bool ar, bool ac) {
            const int64_t row = ar || !hasRow ? int64_t{r} : int64_t{r} + rows;
            const int64_t col = ac || !hasCol ? int64_t{c} : int64_t{c} + cols;
            if (row < 0 || row >= kMaxRows || col < 0 || col >= kMaxCols) {
                lost = true;
                return std::string();
            }
            std::string s;
            if (hasCol) s += (ac ? "$" : "") + columnName(static_cast<uint32_t>(col));
            if (hasRow) s += (ar ? "$" : "") + std::to_string(row + 1);
            return s;
        };
        std::string out = corner(t.r0, t.c0, t.absR0, t.absC0);
        if (t.refKind != Token::RefKind::Cell) out += ":" + corner(t.r1, t.c1, t.absR1, t.absC1);
        return sheet + (lost ? std::string("#REF!") : out);
    });
}

bool formulaFits(const Book& book, std::string_view text) {
    if (text.find_first_of("![") == std::string_view::npos) return true;
    for (const Token& t : formulaTokens(text)) {
        if (t.kind == Token::Kind::Bad) return false;
        if (t.external) {  // [1]Rates!A1 or '[1]My rates'!A1, by the link's number
            std::string_view at = text.substr(t.from);
            if (at[0] == '\'') at.remove_prefix(1);
            uint32_t link = 0;
            if (at.empty() || at[0] != '[') return false;
            const auto r = std::from_chars(at.data() + 1, at.data() + at.size(), link);
            if (r.ec != std::errc{} || r.ptr == at.data() + at.size() || *r.ptr != ']' || link > book.links) return false;
            continue;
        }
        if (t.kind == Token::Kind::Struct && !t.text.empty() && !book.table(t.text)) return false;
        if (!t.onSheet) continue;
        const size_t colon = t.sheet.find(':');  // 'Jan:Mar'!A1 is on each from one to the other
        if (book.sheetIndex(t.sheet.substr(0, colon)) < 0) return false;
        if (colon != std::string::npos && book.sheetIndex(t.sheet.substr(colon + 1)) < 0) return false;
    }
    return true;
}

std::string renameFormulaSheet(std::string_view text, std::string_view from, std::string_view to) {
    const std::string old = foldCase(from);
    return rewrite(text, [&](const Token& t, const Token&, bool& keep) -> std::string {
        if (!t.onSheet || t.external) return {};
        std::string name(to);
        if (const size_t colon = t.sheet.find(':'); colon != std::string::npos) {  // Jan:Mar!A1
            const std::string a = t.sheet.substr(0, colon), b = t.sheet.substr(colon + 1);
            const bool first = foldCase(a) == old, second = foldCase(b) == old;
            if (!first && !second) return {};
            if (!to.empty()) name = (first ? name : a) + ":" + (second ? name : b);
        } else if (foldCase(t.sheet) != old) {
            return {};
        }
        if (to.empty()) {
            keep = false;
            return "#REF!";
        }
        // What follows the sheet's '!'; a quoted name may hold one itself.
        size_t mark = t.from;
        if (text[mark] == '\'') {
            for (++mark; mark < t.to; ++mark) {
                if (text[mark] != '\'') continue;
                if (mark + 1 < t.to && text[mark + 1] == '\'') ++mark;
                else break;
            }
        }
        mark = text.find('!', mark);
        keep = false;
        return quoteSheet(name) + std::string(text.substr(mark, t.to - mark));
    });
}

namespace {

// The names LET gives values to and those of LAMBDA's arguments, which a file
// marks as its own.
std::vector<std::string> letNames(std::string_view text) {
    std::vector<std::string> out;
    const std::string low = foldCase(text);
    if (low.find("let(") == std::string::npos && low.find("lambda(") == std::string::npos) return out;
    struct Call {
        bool let = false, lambda = false;
        size_t arg = 0;
    };
    std::vector<Call> calls;
    const std::vector<Token> tokens = formulaTokens(text);
    for (size_t i = 0; i + 1 < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == Token::Kind::Open || t.kind == Token::Kind::OpenArray) {
            const std::string f = i > 0 && tokens[i - 1].kind == Token::Kind::Name ? foldCase(tokens[i - 1].text) : std::string();
            calls.push_back({f == "let", f == "lambda", 0});
        }
        if (t.kind == Token::Kind::Comma && !calls.empty()) ++calls.back().arg;
        if ((t.kind == Token::Kind::Close || t.kind == Token::Kind::CloseArray) && !calls.empty()) calls.pop_back();
        if (t.kind == Token::Kind::Name && !t.onSheet && !calls.empty() && calls.back().let && calls.back().arg % 2 == 0 &&
            tokens[i + 1].kind == Token::Kind::Comma)
            out.push_back(foldCase(t.text));
        const bool alone = i > 0 && (tokens[i - 1].kind == Token::Kind::Open || tokens[i - 1].kind == Token::Kind::Comma) &&
                           tokens[i + 1].kind == Token::Kind::Comma;
        if (!alone || calls.empty() || !calls.back().lambda) continue;
        if (t.kind == Token::Kind::Name && !t.onSheet) out.push_back(foldCase(t.text));
        if (t.kind == Token::Kind::Struct && t.text.empty()) out.push_back(foldCase(t.sheet));  // [x], which may be left out
    }
    return out;
}

constexpr std::string_view kTakeFunctions[] = {"byrow(", "bycol(", "map(", "reduce(", "scan(", "makearray(", "groupby(", "pivotby("};

}  // namespace

std::string formulaToFile(std::string_view typed, const TableRef* table) {
    const std::string text = anchorsToFile(typed);
    const std::vector<std::string> given = letNames(text);
    // Those that are handed a function, which may be there by its name alone.
    const std::string low = foldCase(text);
    const bool handed = std::any_of(std::begin(kTakeFunctions), std::end(kTakeFunctions), [&](std::string_view f) { return low.find(f) != std::string::npos; });
    return rewrite(text, [&](const Token& t, const Token& next, bool& keep) -> std::string {
        if (handed && t.kind == Token::Kind::Name && !t.onSheet && (next.kind == Token::Kind::Comma || next.kind == Token::Kind::Close)) {
            const std::string f = upper(t.text);
            if (f != "TRUE" && f != "FALSE" && functionInfo(f) && std::find(given.begin(), given.end(), foldCase(t.text)) == given.end()) {
                keep = false;
                return "_xleta." + f;
            }
        }
        if (t.kind == Token::Kind::Name && !t.onSheet && !(next.kind == Token::Kind::Open && functionInfo(upper(t.text))) &&
            std::find(given.begin(), given.end(), foldCase(t.text)) != given.end()) {
            keep = false;
            return "_xlpm." + t.text;
        }
        if (t.kind == Token::Kind::Struct && t.text.empty() && next.kind == Token::Kind::Comma &&
            std::find(given.begin(), given.end(), foldCase(t.sheet)) != given.end()) {
            keep = false;
            return "_xlop." + t.sheet;
        }
        if (t.kind == Token::Kind::Name && next.kind == Token::Kind::Open && needsPrefix(upper(t.text))) {
            keep = false;
            const std::string f = upper(t.text);
            return (f == "FILTER" || f == "SORT" ? "_xlfn._xlws." : "_xlfn.") + f;
        }
        if (t.kind == Token::Kind::Struct && !t.sheet.empty() && t.sheet[0] == '@') {
            const std::string name = !t.text.empty() ? t.text : table ? table->name : std::string();
            if (name.empty()) return {};
            keep = false;
            std::string col = t.sheet.substr(1);
            if (!col.empty() && col[0] != '[') col = "[" + col + "]";
            return name + "[" + (col.empty() ? "#This Row" : "[#This Row]," + col) + "]";
        }
        if (t.kind == Token::Kind::Struct && t.text.empty() && table) {
            keep = false;
            return table->name + "[" + t.sheet + "]";
        }
        return {};
    });
}

std::string formulaFromFile(std::string_view text) {
    if (text.find("_xl") == std::string_view::npos) return std::string(text);
    std::string out = rewrite(text, [&](const Token& t, const Token&, bool& keep) -> std::string {
        if (t.kind != Token::Kind::Name) return {};
        std::string_view s = t.text;
        if (s.starts_with("_xlop.")) {
            keep = false;
            return "[" + std::string(s.substr(6)) + "]";
        }
        for (const std::string_view p : {std::string_view("_xlfn."), std::string_view("_xlws."), std::string_view("_xlpm."), std::string_view("_xleta.")})
            if (s.starts_with(p)) s.remove_prefix(p.size());
        if (s.size() == t.text.size() || t.onSheet) return {};
        keep = false;
        return std::string(s);
    });
    const bool anchors = out.find("ANCHORARRAY(") != std::string::npos || out.find("SINGLE(") != std::string::npos;
    return anchors ? anchorsFromFile(std::move(out)) : out;
}

}  // namespace bro::office
