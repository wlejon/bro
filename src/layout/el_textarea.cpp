#include "layout/el_textarea.h"
#include "layout/el_textarea_internal.h"
#include "layout/control_text.h"
#include "layout/draw_traversal.h"
#include "layout/pseudo_style.h"
#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "render/renderer.h"
#include "platform/keys.h"
#include "util/time.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace bro::layout {

using bromath::cfromColor8;

ElTextarea::ElTextarea(render::Renderer* renderer)
    : renderer_(renderer) {}

std::string ElTextarea::getAttr(const std::string& name) const {
    return elem_ ? elem_->getAttribute(name) : "";
}

namespace detail {
std::string readTextareaValue(dom::Element* el) { return dom::editText(el); }
} // namespace detail
static inline std::string readCurrentValue(dom::Element* el) {
    return detail::readTextareaValue(el);
}

void ElTextarea::armChange(dom::Element* el) {
    change_.arm(readCurrentValue(el));
}

void ElTextarea::spliceValue(dom::Element* el, const std::string& value,
                             int selStart, int selEnd) {
    if (!el) return;
    const std::string before = readCurrentValue(el);
    const TextUndoStack::Sel selBefore{sel_.anchor, sel_.caret};
    comp_ = {};   // the script owns the value now
    dom::setLiveValue(el, value);
    setSelectionRange(selStart, selEnd);
    undo_.record(before, selBefore, value, {sel_.anchor, sel_.caret},
                 TextUndoStack::Kind::Discrete, util::currentTimeMs());
    armChange(el);
}

bool ElTextarea::takeChange(dom::Element* el) {
    if (!el) return false;
    return change_.take(readCurrentValue(el));
}

int ElTextarea::rows() const {
    std::string r = getAttr("rows");
    if (!r.empty()) {
        int v = atoi(r.c_str());
        if (v > 0) return std::clamp(v, 1, 1024);
    }
    return 2;
}

int ElTextarea::cols() const {
    std::string c = getAttr("cols");
    if (!c.empty()) {
        int v = atoi(c.c_str());
        if (v > 0) return std::clamp(v, 1, 1024);
    }
    return 20;
}

render::FontRef ElTextarea::getFontRef() const {
    if (!elem_) return {std::string_view{"Arial"}, 16.0f, 400, false};
    auto& style = elem_->computedStyle();
    std::string_view family = "Arial";
    auto it = style.find("font-family");
    if (it != style.end() && !it->second.empty()) family = it->second;
    float size = 16.0f;
    auto sit = style.find("font-size");
    if (sit != style.end()) {
        char* end = nullptr;
        float v = std::strtof(sit->second.c_str(), &end);
        if (end != sit->second.c_str() && v >= 0) size = v;
    }
    return render::FontRef{family, size, 400, false};
}

// ---------------------------------------------------------------------------
// Soft wrapping
// ---------------------------------------------------------------------------
//
// A textarea soft-wraps like `white-space: pre-wrap` (wrap="soft"): explicit
// '\n's are hard breaks, and any logical line wider than the content box is
// wrapped at word boundaries (a single word longer than the box is broken
// between characters). Both rendering and cursor navigation run off the same
// visual-line list so the caret, scrolling, and up/down agree with what's drawn.

namespace detail {

std::vector<TextareaVisLine> buildTextareaVisualLines(const std::string& text, float maxWidth,
                                                      const render::FontRef& fr, render::Renderer* r) {
    std::vector<TextareaVisLine> out;
    auto measure = [&](size_t a, size_t b) -> float {
        if (b <= a || !r) return 0.0f;
        return r->measureText(std::string_view(text).substr(a, b - a), fr).width;
    };
    float asciiSafeWidth = 0.0f;
    if (maxWidth > 0.0f && r) {
        float wAdv = r->measureText("W", fr).width;
        if (wAdv > 0.0f) asciiSafeWidth = wAdv * 1.25f;
    }
    auto fitsWithoutShaping = [&](size_t a, size_t b) -> bool {
        if (asciiSafeWidth <= 0.0f) return false;
        if (static_cast<float>(b - a) * asciiSafeWidth > maxWidth) return false;
        for (size_t k = a; k < b; ++k) {
            unsigned char c = static_cast<unsigned char>(text[k]);
            if (c < 0x20 || c > 0x7E) return false;
        }
        return true;
    };
    const size_t n = text.size();
    size_t lineStart = 0;
    for (size_t p = 0; p <= n; ++p) {
        if (p != n && text[p] != '\n') continue;
        // Logical line [lineStart, p).
        if (maxWidth <= 0 || fitsWithoutShaping(lineStart, p) || measure(lineStart, p) <= maxWidth) {
            out.push_back({lineStart, p});
        } else {
            size_t segStart = lineStart;
            size_t i = lineStart;
            while (i < p) {
                size_t wordStart = i;
                while (wordStart < p && text[wordStart] == ' ') ++wordStart;
                size_t wordEnd = wordStart;
                while (wordEnd < p && text[wordEnd] != ' ') ++wordEnd;
                if (wordEnd == wordStart) { i = p; break; }  // trailing spaces
                if (measure(segStart, wordEnd) > maxWidth && wordStart > segStart) {
                    out.push_back({segStart, i});  // i = start of the spaces before this word
                    segStart = wordStart;
                    i = wordStart;
                    continue;
                }
                if (measure(segStart, wordEnd) > maxWidth && segStart == wordStart) {
                    // Single word wider than the whole line — binary-search UTF-8 char boundaries.
                    std::vector<size_t> bounds;
                    for (size_t k = static_cast<size_t>(utf8Next(text, static_cast<int>(wordStart))); k <= wordEnd; ) {
                        bounds.push_back(k);
                        if (k == wordEnd) break;
                        k = static_cast<size_t>(utf8Next(text, static_cast<int>(k)));
                    }
                    size_t lo = 0, hi = bounds.size();
                    while (lo + 1 < hi) {
                        size_t mid = lo + (hi - lo) / 2;
                        if (measure(segStart, bounds[mid]) <= maxWidth) lo = mid; else hi = mid;
                    }
                    size_t j = bounds.empty() ? wordEnd : bounds[lo];
                    out.push_back({segStart, j});
                    segStart = j;
                    i = j;
                    continue;
                }
                i = wordEnd;
            }
            out.push_back({segStart, p});
        }
        lineStart = p + 1;
    }
    if (out.empty()) out.push_back({0, 0});
    return out;
}

bool shouldTextareaSoftWrap(dom::Element* el) {
    if (!el) return true;
    const std::string& wrap = el->getAttribute("wrap");
    if (wrap == "off") return false;
    auto& style = el->computedStyle();
    auto it = style.find("white-space");
    if (it != style.end() && (it->second == "pre" || it->second == "nowrap")) {
        return false;
    }
    return true;
}

// Visual line the caret sits on. Last matching line wins, which naturally puts
// the caret at the START of the next line on a soft-wrap boundary (both lines
// touch at that offset) while keeping it at the END of the line before a hard
// '\n' (the next line starts one byte later, so it doesn't match).
int caretTextareaVisualLine(const std::vector<TextareaVisLine>& vls, int pos) {
    int idx = 0;
    for (int k = 0; k < static_cast<int>(vls.size()); ++k) {
        if (pos >= static_cast<int>(vls[k].start) && pos <= static_cast<int>(vls[k].end)) idx = k;
        else if (pos < static_cast<int>(vls[k].start)) break;
    }
    return idx;
}

} // namespace detail

using VisLine = detail::TextareaVisLine;
static inline std::vector<VisLine> buildVisualLines(const std::string& text, float maxWidth,
                                                    const render::FontRef& fr, render::Renderer* r) {
    return detail::buildTextareaVisualLines(text, maxWidth, fr, r);
}
static inline bool shouldSoftWrap(dom::Element* el) {
    return detail::shouldTextareaSoftWrap(el);
}
static inline int caretVisualLine(const std::vector<VisLine>& vls, int pos) {
    return detail::caretTextareaVisualLine(vls, pos);
}

// ---------------------------------------------------------------------------
// Key handling
// ---------------------------------------------------------------------------

// Helper: compute line and column from cursor position
static void cursorLineCol(const std::string& val, int pos, int& line, int& col) {
    line = 0; col = 0;
    for (int i = 0; i < pos; ++i) {
        if (val[i] == '\n') { ++line; col = 0; } else { ++col; }
    }
}

// Helper: find start and length of a given line number
static int lineStart(const std::string& val, int targetLine) {
    int curLine = 0;
    for (int i = 0; i <= static_cast<int>(val.size()); ++i) {
        if (curLine == targetLine) return i;
        if (i < static_cast<int>(val.size()) && val[i] == '\n') ++curLine;
    }
    return static_cast<int>(val.size());
}

static int lineLength(const std::string& val, int start) {
    int len = 0;
    for (int i = start; i < static_cast<int>(val.size()) && val[i] != '\n'; ++i)
        ++len;
    return len;
}

KeyHandleResult ElTextarea::handleKeyDown(dom::Element* el, int keycode, int mod) {
    KeyHandleResult r;
    if (!el || el->hasAttribute("disabled")) return r;
    const bool readOnly = el->hasAttribute("readonly");
    std::string val = readCurrentValue(el);
    const int len = static_cast<int>(val.size());
    sel_.clampTo(len);
    const int pos = sel_.caret;
    const bool shift = (mod & platform::kmod::Shift) != 0;

    // Shift moves the caret end only, leaving the anchor pinned — that is what
    // grows a selection. Without shift the caret and anchor move together.
    auto moveCaret = [&](int to) {
        if (shift) sel_.caret = to;
        else sel_.collapseTo(to);
    };

    // Undo / redo: primary+Z undoes; primary+Y or primary+shift+Z redoes.
    // Handled before the editing branches (and returning early) so the
    // recording chokepoint at the bottom never sees these as fresh edits.
    // Empty-stack undo and spent redo are handled no-ops.
    if (platform::hasPrimaryMod(mod) && (keycode == platform::kc::Z || keycode == platform::kc::Y)) {
        if (readOnly) { r.handled = true; return r; }
        const bool isRedo = (keycode == platform::kc::Y) || shift;
        std::string v = val;
        TextUndoStack::Sel s{sel_.anchor, sel_.caret};
        if (isRedo ? undo_.redo(v, s) : undo_.undo(v, s)) {
            dom::setEditText(el, v);
            sel_.set(s.anchor, s.caret);
            sel_.clampTo(static_cast<int>(v.size()));
            ensureCaretVisible();
            r.dispatchInput = true;
            r.inputType = isRedo ? "historyRedo" : "historyUndo";
        }
        r.handled = true;
        return r;
    }

    // Snapshot for the history recorder at the bottom. `kind` drives
    // coalescing: only the single-character delete paths set a mergeable kind;
    // selection deletes and Enter (insertLineBreak) stand alone.
    const std::string beforeVal = val;
    const TextUndoStack::Sel selBefore{sel_.anchor, sel_.caret};
    TextUndoStack::Kind kind = TextUndoStack::Kind::Discrete;

    if (keycode == platform::kc::Backspace) {
        if (readOnly) { r.handled = true; return r; }
        if (deleteSelection_(val, r.inputData)) {
            dom::setEditText(el, val);
            r.dispatchInput = true;
            r.inputType = "deleteContentBackward";
        } else if (pos > 0) {
            const bool byWord = platform::deletesByWord(mod);
            int prev = byWord ? wordDeleteEdge(val, pos, /*back=*/true) : utf8Prev(val, pos);
            r.inputData = val.substr(prev, pos - prev);
            val.erase(prev, pos - prev);
            setCursorPos(prev);
            dom::setEditText(el, val);
            r.dispatchInput = true;
            r.inputType = byWord ? "deleteWordBackward" : "deleteContentBackward";
            if (!byWord) kind = TextUndoStack::Kind::Backspace;
        }
        r.handled = true;
    } else if (keycode == platform::kc::Delete) {
        if (readOnly) { r.handled = true; return r; }
        if (deleteSelection_(val, r.inputData)) {
            dom::setEditText(el, val);
            r.dispatchInput = true;
            r.inputType = "deleteContentForward";
        } else if (pos < len) {
            const bool byWord = platform::deletesByWord(mod);
            int next = byWord ? wordDeleteEdge(val, pos, /*back=*/false) : utf8Next(val, pos);
            r.inputData = val.substr(pos, next - pos);
            val.erase(pos, next - pos);
            dom::setEditText(el, val);
            r.dispatchInput = true;
            r.inputType = byWord ? "deleteWordForward" : "deleteContentForward";
            if (!byWord) kind = TextUndoStack::Kind::DeleteForward;
        }
        r.handled = true;
    } else if (keycode == platform::kc::Return || keycode == platform::kc::KpEnter) {
        if (readOnly) { r.handled = true; return r; }
        std::string discarded;
        deleteSelection_(val, discarded);   // Enter replaces a selection
        int at = sel_.caret;
        val.insert(at, 1, '\n');
        setCursorPos(at + 1);
        dom::setEditText(el, val);
        r.handled = true;
        r.dispatchInput = true;
        r.inputData = "\n";
        r.inputType = "insertLineBreak";
    } else if (keycode == platform::kc::Left) {
        // An unshifted arrow against a selection collapses to that edge rather
        // than stepping — the selection itself was the movement.
        if (!shift && hasSelection()) setCursorPos(sel_.start());
        else moveCaret(caretStepPrev_(val, pos));
        r.handled = true;
    } else if (keycode == platform::kc::Right) {
        if (!shift && hasSelection()) setCursorPos(sel_.end());
        else moveCaret(caretStepNext_(val, pos));
        r.handled = true;
    } else if (keycode == platform::kc::Up || keycode == platform::kc::Down) {
        // Move by VISUAL line so wrapped rows behave like the browser. Fall back
        // to hard-newline lines if the box hasn't been drawn yet (no wrap width).
        if (wrapWidth_ > 0 && renderer_) {
            auto vls = buildVisualLines(val, wrapWidth_, getFontRef(), renderer_);
            int li = caretVisualLine(vls, pos);
            int col = pos - static_cast<int>(vls[li].start);
            int target = li + (keycode == platform::kc::Up ? -1 : 1);
            if (target >= 0 && target < static_cast<int>(vls.size())) {
                int tlen = static_cast<int>(vls[target].end - vls[target].start);
                moveCaret(utf8SnapBack(val, static_cast<int>(vls[target].start) + std::min(col, tlen)));
            }
        } else {
            int line, col;
            cursorLineCol(val, pos, line, col);
            if (keycode == platform::kc::Up) {
                if (line > 0) {
                    int prev = lineStart(val, line - 1);
                    moveCaret(utf8SnapBack(val, prev + std::min(col, lineLength(val, prev))));
                }
            } else {
                int nextStart = -1, curLine = 0;
                for (int i = 0; i < static_cast<int>(val.size()); ++i) {
                    if (val[i] == '\n') { if (curLine == line) { nextStart = i + 1; break; } ++curLine; }
                }
                if (nextStart >= 0) moveCaret(utf8SnapBack(val, nextStart + std::min(col, lineLength(val, nextStart))));
            }
        }
        r.handled = true;
    } else if (keycode == platform::kc::Home) {
        // Start of the current VISUAL line.
        if (wrapWidth_ > 0 && renderer_) {
            auto vls = buildVisualLines(val, wrapWidth_, getFontRef(), renderer_);
            moveCaret(static_cast<int>(vls[caretVisualLine(vls, pos)].start));
        } else {
            int ls = pos;
            while (ls > 0 && val[ls - 1] != '\n') --ls;
            moveCaret(ls);
        }
        r.handled = true;
    } else if (keycode == platform::kc::End) {
        // End of the current VISUAL line.
        if (wrapWidth_ > 0 && renderer_) {
            auto vls = buildVisualLines(val, wrapWidth_, getFontRef(), renderer_);
            moveCaret(static_cast<int>(vls[caretVisualLine(vls, pos)].end));
        } else {
            int le = pos;
            while (le < static_cast<int>(val.size()) && val[le] != '\n') ++le;
            moveCaret(le);
        }
        r.handled = true;
    } else if (keycode == platform::kc::Escape) {
        // Escape does nothing to a text field. A browser leaves the value,
        // the caret and the focus exactly where they were — there is no
        // "revert" on a plain input, and the field is not a dialog to
        // dismiss. Blurring here instead ran the blur commit, so pressing
        // Escape to back out of a half-typed edit *applied* it: the one
        // gesture a user makes when they have changed their mind was the one
        // that committed. Left unhandled so the keydown still reaches the
        // page, which is where an app's own "escape closes my panel" lives.
    } else if (platform::hasPrimaryMod(mod) && keycode == platform::kc::A) {
        selectAll();
        r.handled = true;
    }

    // Single recording chokepoint for every value edit above. A handled key
    // that changed nothing (caret moves, Ctrl+A, Escape) breaks coalescing
    // instead — the caret is no longer where the run left it.
    const std::string afterVal = readCurrentValue(el);
    if (afterVal != beforeVal) {
        undo_.record(beforeVal, selBefore, afterVal,
                     {sel_.anchor, sel_.caret}, kind, util::currentTimeMs());
    } else if (r.handled) {
        undo_.breakCoalescing();
    }
    if (r.handled && !(platform::hasPrimaryMod(mod) && keycode == platform::kc::A)) {
        ensureCaretVisible();
    }

    return r;
}

KeyHandleResult ElTextarea::handleTextInput(dom::Element* el, const std::string& text) {
    return insertText_(el, text, /*fromPaste=*/false);
}

KeyHandleResult ElTextarea::pasteText(dom::Element* el, const std::string& text) {
    return insertText_(el, text, /*fromPaste=*/true);
}

KeyHandleResult ElTextarea::insertText_(dom::Element* el, const std::string& text,
                                        bool fromPaste) {
    KeyHandleResult r;
    if (!focused_ || !el || el->hasAttribute("disabled") || el->hasAttribute("readonly")) return r;

    std::string val = readCurrentValue(el);
    sel_.clampTo(static_cast<int>(val.size()));

    const std::string beforeVal = val;
    const TextUndoStack::Sel selBefore{sel_.anchor, sel_.caret};

    // Typing over a selection replaces it.
    std::string discarded;
    const bool replaced = deleteSelection_(val, discarded);

    int pos = sel_.caret;
    val.insert(pos, text);
    setCursorPos(pos + static_cast<int>(text.size()));
    dom::setEditText(el, val);
    ensureCaretVisible();

    // A plain character insertion coalesces with the run before it; a paste
    // or a type-over-selection replace is a discrete history step.
    undo_.record(beforeVal, selBefore, val, {sel_.anchor, sel_.caret},
                 (fromPaste || replaced) ? TextUndoStack::Kind::Discrete
                                         : TextUndoStack::Kind::Typing,
                 util::currentTimeMs());

    r.handled = true;
    r.dispatchInput = true;
    r.inputData = text;
    r.inputType = fromPaste ? "insertFromPaste" : "insertText";
    return r;
}

// ---------------------------------------------------------------------------
// IME composition — same contract as ElInput's (see el_input.cpp); the only
// differences are textarea value storage (attribute-or-textContent) and the
// absence of type filtering.
// ---------------------------------------------------------------------------

KeyHandleResult ElTextarea::compositionUpdate(dom::Element* el,
                                              const std::string& text,
                                              int cursorCp) {
    KeyHandleResult r;
    if (!focused_ || !el || el->hasAttribute("disabled") || el->hasAttribute("readonly")) return r;

    std::string val = readCurrentValue(el);
    const int len = static_cast<int>(val.size());
    sel_.clampTo(len);

    if (!comp_.active) {
        comp_.beforeVal = val;
        comp_.selBefore = {sel_.anchor, sel_.caret};
        std::string discarded;
        deleteSelection_(val, discarded);
        comp_.start = sel_.caret;
        comp_.active = true;
        undo_.breakCoalescing();
    } else {
        comp_.start = std::clamp(comp_.start, 0, len);
        comp_.length = std::clamp(comp_.length, 0, len - comp_.start);
        val.erase(static_cast<size_t>(comp_.start),
                  static_cast<size_t>(comp_.length));
    }

    val.insert(static_cast<size_t>(comp_.start), text);
    comp_.length = static_cast<int>(text.size());
    comp_.preedit = text;
    sel_.collapseTo(comp_.start + utf8ByteForCodepoint(text, cursorCp));
    dom::setEditText(el, val);
    ensureCaretVisible();

    r.handled = true;
    r.dispatchInput = true;
    r.inputData = text;
    r.inputType = "insertCompositionText";
    return r;
}

KeyHandleResult ElTextarea::compositionCommit(dom::Element* el,
                                              const std::string& text) {
    KeyHandleResult r;
    if (!comp_.active || !el || el->hasAttribute("disabled") || el->hasAttribute("readonly")) return r;

    std::string val = readCurrentValue(el);
    const int len = static_cast<int>(val.size());
    comp_.start = std::clamp(comp_.start, 0, len);
    comp_.length = std::clamp(comp_.length, 0, len - comp_.start);

    val.erase(static_cast<size_t>(comp_.start),
              static_cast<size_t>(comp_.length));
    val.insert(static_cast<size_t>(comp_.start), text);
    sel_.collapseTo(comp_.start + static_cast<int>(text.size()));
    dom::setEditText(el, val);
    ensureCaretVisible();

    undo_.record(comp_.beforeVal, comp_.selBefore, val,
                 {sel_.anchor, sel_.caret},
                 TextUndoStack::Kind::Discrete, util::currentTimeMs());
    comp_ = {};

    r.handled = true;
    r.dispatchInput = true;
    r.inputData = text;
    r.inputType = "insertCompositionText";
    return r;
}

KeyHandleResult ElTextarea::compositionCancel(dom::Element* el) {
    KeyHandleResult r;
    if (!comp_.active || !el) return r;

    dom::setEditText(el, comp_.beforeVal);
    sel_.set(comp_.selBefore.anchor, comp_.selBefore.caret);
    sel_.clampTo(static_cast<int>(comp_.beforeVal.size()));
    comp_ = {};

    r.handled = true;
    r.dispatchInput = true;
    r.inputData = "";
    r.inputType = "insertCompositionText";
    return r;
}

bool ElTextarea::caretRect(float& x, float& y, float& w, float& h) {
    if (!renderer_ || !elem_) return false;
    DrawPos box = contentBox();
    if (box.w <= 0 || box.h <= 0) return false;

    std::string val = readCurrentValue(elem_);
    render::FontRef fr = getFontRef();
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
    float lineH = lineStep_(fr, lm.lineHeight());
    if (lineH <= 0.0f) return false;

    float sx = 1.0f, sy = 1.0f;
    shownScale_(box, sx, sy);
    float wrapW = shouldSoftWrap(elem_) ? (wrapWidth_ > 0.0f ? wrapWidth_ : box.w / sx) : 0.0f;
    auto vls = buildVisualLines(val, wrapW, fr, renderer_);
    const int cpos = std::clamp(sel_.caret, 0, static_cast<int>(val.size()));
    const int li = caretVisualLine(vls, cpos);

    x = box.x + sx * caretXInRun(val, vls[li].start, vls[li].end, static_cast<size_t>(cpos), fr,
                                renderer_);
    y = box.y + sy * (li * lineH - scrollY_);
    w = 1.0f;
    h = lineH * sy;
    return true;
}

void ElTextarea::getContentSize(float& w, float& h) {
    if (!renderer_) {
        w = 173;
        h = 40;
        return;
    }
    render::FontRef fr = getFontRef();
    // Column advance: grid-fit the measured glyph advance to whole pixels the
    // way the browser hints its default monospace font, so `cols` lands on the
    // same integer column width Chromium uses. Reserve a vertical-scrollbar
    // gutter (~15px) inside the content box, as browsers do for a textarea.
    float charW = renderer_->measureText("0", fr).width;
    float colW = std::ceil(charW);
    // Rows height uses the browser's "normal" line box. Blink (and htmlayout's
    // metrics adapter) rounds the font ascent, descent and leading to integers
    // *independently* before summing — round(ascent)+round(descent)+round(gap)
    // — so a rows="N" textarea is exactly N of those line boxes tall.
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
    float lineH = lineStep_(fr, std::round(lm.ascent) + std::round(lm.descent) + std::round(lm.leading));
    w = cols() * colW + 16.0f;
    h = rows() * lineH;
}

void ElTextarea::fitContent(float& w, float& h, float maxWidth) {
    if (!renderer_ || !elem_ || !fitsContent(elem_)) return;
    const render::FontRef fr = getFontRef();
    std::string text = readCurrentValue(elem_);
    if (text.empty()) text = getAttr("placeholder");
    float room = maxWidth;
    const auto& style = elem_->computedStyle();
    if (const auto it = style.find("width"); it != style.end() && it->second.ends_with("px") && it->second.find('(') == std::string::npos) {
        room = std::strtof(it->second.c_str(), nullptr);
        const auto& box = elem_->layoutBox();
        if (const auto sizing = style.find("box-sizing"); sizing != style.end() && sizing->second == "border-box")
            room -= box.padding.left + box.padding.right + box.border.left + box.border.right;
    }
    const auto lines = buildVisualLines(text, shouldSoftWrap(elem_) ? std::max(room, 0.0f) : 0.0f, fr, renderer_);
    float widest = 0.0f;
    for (const auto& line : lines)
        widest = std::max(widest, renderer_->measureText(std::string_view(text).substr(line.start, line.end - line.start), fr).width);
    const auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
    w = std::ceil(widest) + 1.0f;   // and the caret
    if (room > 0.0f) w = std::min(w, room);
    h = static_cast<float>(std::max<size_t>(1, lines.size())) *
        lineStep_(fr, std::round(lm.ascent) + std::round(lm.descent) + std::round(lm.leading));
}

float ElTextarea::lineStep_(const render::FontRef& fr, float fontLineH) const {
    if (!elem_) return fontLineH;
    auto& style = elem_->computedStyle();
    auto it = style.find("line-height");
    if (it == style.end() || it->second.empty() || it->second == "normal") return fontLineH;
    const std::string& v = it->second;
    char* end = nullptr;
    const float n = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(n) || n <= 0.0f) return fontLineH;
    const std::string unit(end);
    if (unit.empty()) return n * fr.size;            // a multiplier
    if (unit == "%") return n * fr.size / 100.0f;
    if (unit == "em") return n * fr.size;
    if (unit == "rem") return n * 16.0f;
    if (unit == "px") return n;
    return fontLineH;
}

bromath::Color ElTextarea::accentColor_() const {
    bromath::Color accent = cfromColor8({0, 120, 215, 255});
    if (elem_) {
        auto& style = elem_->computedStyle();
        auto it = style.find("accent-color");
        if (it != style.end() && !it->second.empty() && it->second != "auto") {
            accent = DrawTraversal::parseColor(it->second);
        }
    }
    return accent;
}

ElTextarea::DrawPos ElTextarea::contentBox() const {
    if (!elem_) return {0, 0, 0, 0};
    // Ancestor-transform-projected, same as ElInput — a textarea under a zoomed
    // or panned ancestor must hit-test where it visibly is.
    auto r = dom::absoluteContentBox(elem_);
    return {r.x + docOffsetX_, r.y + docOffsetY_, r.width, r.height};
}

// How much larger than laid out `box` (contentBox()) shows: an ancestor's
// scale. The text is measured and wrapped in layout px, so a point is mapped
// into them by dividing, and a caret out of them by multiplying.
void ElTextarea::shownScale_(const DrawPos& box, float& sx, float& sy) const {
    const auto& cr = elem_->layoutBox().contentRect;
    sx = (cr.width > 0.0f && box.w > 0.0f) ? box.w / cr.width : 1.0f;
    sy = (cr.height > 0.0f && box.h > 0.0f) ? box.h / cr.height : 1.0f;
}

// Caret for a click. The draw pass lays the visual lines out from the content
// box's top-left, shifted up by scrollY_, so the inverse is: which row does y
// fall in, then which offset within that row's text run does x fall on.
int ElTextarea::caretStepPrev_(const std::string& val, int pos) const {
    if (!renderer_) return utf8Prev(val, pos);
    size_t lo = 0, hi = 0;
    logicalLineBounds(val, pos, lo, hi);
    const int step = clusterPrev(val, lo, hi, pos, getFontRef(), renderer_);
    // A caret at the line's first byte has no cluster behind it within the
    // line; stepping off the front of a line onto the newline before it is a
    // character step, not a cluster one.
    return step < pos ? step : utf8Prev(val, pos);
}

int ElTextarea::caretStepNext_(const std::string& val, int pos) const {
    if (!renderer_) return utf8Next(val, pos);
    size_t lo = 0, hi = 0;
    logicalLineBounds(val, pos, lo, hi);
    const int step = clusterNext(val, lo, hi, pos, getFontRef(), renderer_);
    // Likewise at the end of a line: the next caret site is across the
    // newline, which no cluster covers.
    return step > pos ? step : utf8Next(val, pos);
}

int ElTextarea::caretIndexFromPoint(float px, float py) {
    if (!renderer_ || !elem_) return sel_.caret;

    std::string val = readCurrentValue(elem_);
    if (val.empty()) return 0;

    render::FontRef fr = getFontRef();
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
    float lineHeight = lineStep_(fr, lm.lineHeight());
    if (lineHeight <= 0.0f) return sel_.caret;

    DrawPos box = contentBox();
    float sx = 1.0f, sy = 1.0f;
    shownScale_(box, sx, sy);

    // Wrap against exactly what the frame drew. Before the first paint there is
    // no recorded wrap width — the content width is what draw() will use.
    float wrapW = shouldSoftWrap(elem_) ? (wrapWidth_ > 0.0f ? wrapWidth_ : box.w / sx) : 0.0f;
    auto vls = buildVisualLines(val, wrapW, fr, renderer_);

    float relY = (py - box.y) / sy + scrollY_;
    int line = static_cast<int>(std::floor(relY / lineHeight));
    line = std::clamp(line, 0, static_cast<int>(vls.size()) - 1);

    float relX = (px - box.x) / sx;
    return caretOffsetForX(val, vls[line].start, vls[line].end, relX, fr, renderer_);
}

void ElTextarea::caretToPoint(float px, float py, bool extend) {
    undo_.breakCoalescing();   // mouse caret/selection change ends the run
    int idx = caretIndexFromPoint(px, py);
    if (extend) sel_.caret = idx;   // anchor stays pinned where the drag began
    else sel_.collapseTo(idx);
}

void ElTextarea::selectWordAtPoint(float px, float py) {
    undo_.breakCoalescing();
    std::string val = readCurrentValue(elem_);
    int lo = 0, hi = 0;
    wordBoundsAt(val, caretIndexFromPoint(px, py), lo, hi);
    sel_.set(lo, hi);
}

void ElTextarea::setScrollY(float y) {
    scrollY_ = std::max(0.0f, y);
    pendingCaretScroll_ = false;
    if (elem_) elem_->setScrollTopValue(scrollY_);
}

float ElTextarea::contentScrollHeight() const {
    if (!renderer_ || !elem_) return 0.0f;
    std::string val = readCurrentValue(elem_);
    render::FontRef fr = getFontRef();
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
    float lineH = lineStep_(fr, lm.lineHeight());
    if (lineH <= 0.0f) return 0.0f;
    float contentW = elem_->layoutBox().contentRect.width;
    float wrapW = shouldSoftWrap(elem_) ? (wrapWidth_ > 0.0f ? wrapWidth_ : contentW) : 0.0f;
    if (wrapW <= 0.0f) {
        size_t lines = 1 + static_cast<size_t>(std::count(val.begin(), val.end(), '\n'));
        return static_cast<float>(lines) * lineH;
    }
    auto vls = buildVisualLines(val, wrapW, fr, renderer_);
    return static_cast<float>(vls.size()) * lineH;
}

void ElTextarea::ensureCaretVisible() {
    pendingCaretScroll_ = true;
    if (!renderer_ || !elem_) return;
    std::string val = readCurrentValue(elem_);
    render::FontRef fr = getFontRef();
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
    float lineH = lineStep_(fr, lm.lineHeight());
    if (lineH <= 0.0f) return;
    float contentW = elem_->layoutBox().contentRect.width;
    float contentH = elem_->layoutBox().contentRect.height;
    if (contentW <= 0.0f || contentH <= 0.0f) getContentSize(contentW, contentH);
    if (contentH <= 0.0f) return;
    float wrapW = shouldSoftWrap(elem_) ? (wrapWidth_ > 0.0f ? wrapWidth_ : contentW) : 0.0f;
    int cpos = std::clamp(sel_.caret, 0, static_cast<int>(val.size()));
    int cursorLine = 0;
    int totalLines = 1;
    if (wrapW <= 0.0f) {
        for (int i = 0; i < static_cast<int>(val.size()); ++i) {
            if (val[i] == '\n') {
                if (i < cpos) ++cursorLine;
                ++totalLines;
            }
        }
    } else {
        auto vls = buildVisualLines(val, wrapW, fr, renderer_);
        cursorLine = caretVisualLine(vls, cpos);
        totalLines = static_cast<int>(vls.size());
    }
    float cursorY = cursorLine * lineH;
    if (cursorY < scrollY_) scrollY_ = cursorY;
    else if (cursorY + lineH > scrollY_ + contentH)
        scrollY_ = cursorY + lineH - contentH;
    float maxScroll = std::max(0.0f, static_cast<float>(totalLines) * lineH - contentH);
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScroll);
    elem_->setScrollTopValue(scrollY_);
}

void ElTextarea::setSelectionRange(int start, int end, bool backward) {
    undo_.breakCoalescing();   // programmatic selection change ends the run
    const std::string val = readCurrentValue(elem_);
    const int len = static_cast<int>(val.size());
    start = std::clamp(start, 0, len);
    end = std::clamp(end, 0, len);
    if (end <= start) {
        sel_.collapseTo(utf8SnapBack(val, end));
    } else {
        sel_.set(utf8SnapBack(val, start), utf8SnapFwd(val, end));
        if (backward) std::swap(sel_.anchor, sel_.caret);
    }
    ensureCaretVisible();
}

void ElTextarea::selectAll() {
    undo_.breakCoalescing();
    sel_.set(0, static_cast<int>(readCurrentValue(elem_).size()));
}

std::string ElTextarea::selectedText() const {
    if (sel_.collapsed()) return "";
    std::string val = readCurrentValue(elem_);
    int len = static_cast<int>(val.size());
    int s = std::clamp(sel_.start(), 0, len);
    int e = std::clamp(sel_.end(), 0, len);
    return val.substr(s, e - s);
}

bool ElTextarea::cutSelection(dom::Element* el) {
    if (!el || el->hasAttribute("disabled") || el->hasAttribute("readonly") || sel_.collapsed()) return false;
    std::string val = readCurrentValue(el);
    sel_.clampTo(static_cast<int>(val.size()));
    const std::string beforeVal = val;
    const TextUndoStack::Sel selBefore{sel_.anchor, sel_.caret};
    std::string removed;
    if (!deleteSelection_(val, removed)) return false;
    dom::setEditText(el, val);
    ensureCaretVisible();
    // Cut is always its own history entry; undo restores the cut text AND
    // the selection that covered it.
    undo_.record(beforeVal, selBefore, val, {sel_.anchor, sel_.caret},
                 TextUndoStack::Kind::Discrete, util::currentTimeMs());
    return true;
}

bool ElTextarea::deleteSelection_(std::string& val, std::string& removed) {
    if (sel_.collapsed()) return false;
    int len = static_cast<int>(val.size());
    // Erase whole characters — see ElInput::deleteSelection_.
    int s = utf8SnapBack(val, std::clamp(sel_.start(), 0, len));
    int e = utf8SnapFwd(val, std::clamp(sel_.end(), 0, len));
    if (s == e) return false;
    removed = val.substr(s, e - s);
    val.erase(s, e - s);
    sel_.collapseTo(s);
    return true;
}

} // namespace bro::layout
