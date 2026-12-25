#include "ocr/read.h"

#include "ocr/image.h"
#include "ocr/letters.h"
#include "pdf/read/article.h"
#include "util/parallel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace bro::ocr {

namespace {

namespace rd = pdf::read;

constexpr float kLanguage = 0.6f;   // what a nat of the language weighs against a pixel's worth of ink
constexpr int kPad = 8;             // columns of a strip before its first ink
constexpr float kAlike = 0.28f;     // the score, to the ink's power, of a font that is at least like the right one
constexpr float kRubbish = 0.6f;    // and of one in which nothing can be read

/// Ink of a line without a wide gap: a word, or a few.
struct Span {
    int line = 0;
    float x0 = 0, x1 = 0;   // in the picture's pixels
    float left = -1e9f, right = 1e9f;   // halfway to those beside it: what is beyond is theirs
    Strip strip;
    Reading reading;
    std::vector<float> margins;
};

struct Found {              // a font the page is set in
    gfx::FaceRef face;
    float high = 0;         // of its low letters, in pixels
    float soft = 0;         // the picture's blur, in pixels
    BankRef bank;           // as the page itself draws it, once that is learnt
};

struct Setting {            // how a line is read
    int font = -1;
    float high = 0, soft = 0;    // as in Found
    float shift = 0, gain = 1;   // in a strip's rows; what its ink is multiplied by
    float value = 1e9f;
};

struct Candidate {
    gfx::FaceRef face;
    float high = 0, soft = 0, value = 1e9f;
};

/// Faces by family, those that pages are most often set in first.
class Shelf {
public:
    static Shelf& it() {
        static Shelf shelf;
        return shelf;
    }
    const std::vector<gfx::FaceRef>& faces(bool common) {
        const std::scoped_lock lock(mutex_);
        std::vector<gfx::FaceRef>& to = common ? common_ : rest_;
        bool& done = common ? commonDone_ : restDone_;
        if (done) return to;
        done = true;
        static const std::set<std::string> usual = {
            "Arial", "Helvetica", "Helvetica Neue", "Times New Roman", "Times", "Courier New", "Courier", "Calibri", "Cambria", "Georgia", "Verdana", "Tahoma", "Segoe UI", "Segoe UI Variable", "Consolas",
            "Cascadia Code", "Cascadia Mono", "DejaVu Sans", "DejaVu Serif", "DejaVu Sans Mono", "Liberation Sans", "Liberation Serif", "Liberation Mono", "Noto Sans", "Noto Serif", "Noto Sans Mono", "Roboto",
            "Open Sans", "Ubuntu", "Cantarell", "Adwaita Sans", "Inter", "Lato", "Garamond", "Palatino Linotype", "Palatino", "Book Antiqua", "Century Schoolbook", "Trebuchet MS", "Microsoft Sans Serif", "Menlo",
            "Monaco", "Constantia", "Candara", "Corbel", "Aptos"};
        for (const std::string& family : gfx::fontFamilies()) {
            if (usual.contains(family) != common) continue;
            for (const bool italic : {false, true})
                for (const int weight : {400, 700}) {
                    gfx::FontStyle style;
                    style.weight = weight;
                    style.italic = italic;
                    const gfx::FaceRef face = gfx::matchFamily(family, style);
                    if (!face || face->style().italic != italic || (face->style().weight >= 600) != (weight >= 600)) continue;
                    if (std::find(to.begin(), to.end(), face) == to.end()) to.push_back(face);
                }
        }
        return to;
    }

private:
    std::mutex mutex_;
    std::vector<gfx::FaceRef> common_, rest_;
    bool commonDone_ = false, restDone_ = false;
};

class Page {
public:
    Page(const uint8_t* rgba, int w, int h, const Options& options)
        : until_(std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(options.seconds))),
          language_(Language::of(options.language)), ink_(inkOf(rgba, w, h)), layout_(layoutOf(ink_)) {}

    Result result(const Options& options) {
        spans();
        if (std::string why = hopeless(); !why.empty()) return refusal(std::move(why));
        settings();
        readAll();
        learn();
        // What was read, against what is there.
        float off = 0, kept = 0, all = 0;
        for (const Span& s : spans_) {
            const float power = s.strip.power.empty() ? 0.0f : s.strip.power.back();
            all += power;
            if (s.reading.letters.empty() || s.reading.share > 0.6f) continue;
            kept += power;
            off += s.reading.share * power;
        }
        fit_ = kept > 0 ? off / kept : 1;
        if (!spans_.empty() && !late() && (fonts_.empty() || kept < 0.35f * all)) return refusal("nothing on it looks enough like the letters of a font on this machine");
        Result out = written(options);
        double sure = 0, letters = 0;
        for (size_t i = 0; i < out.confidence.size(); ++i) {
            const double n = static_cast<double>(out.text->words[i].text.size());
            sure += n * static_cast<double>(out.confidence[i]);
            letters += n;
        }
        if (letters > 0 && sure < 0.25 * letters) return refusal("its letters cannot be told apart with any confidence");
        return out;
    }

private:
    /// Why there is no use in trying, by how the picture was judged; or nothing.
    std::string hopeless() {
        Judged& j = ink_.judged;
        std::vector<float> highs;
        for (const TextLine& l : layout_.lines) if (l.pieces.size() > 2) highs.push_back(l.high / times());
        if (highs.empty()) return {};
        std::sort(highs.begin(), highs.end());
        j.high = highs[highs.size() / 2];
        j.dpi = j.high / (10.5f * 0.48f) * 72;
        const float largest = highs[highs.size() * 9 / 10];
        const auto pixels = [](float v) { return std::to_string(static_cast<int>(v)) + "." + std::to_string(static_cast<int>(v * 10) % 10); };
        if (largest < 3.5f) return "its small letters are only " + pixels(largest) + " pixels high: scan it finer, or enlarge what is on the screen";
        if (j.blur > 0.5f * largest) return "it is too blurred: its edges are spread over " + pixels(2 * j.blur) + " pixels, and its small letters are " + pixels(largest) + " high";
        if (j.noise > 0.6f) return "the grain of the paper is about as dark as the ink";
        return {};
    }

    Result refusal(std::string why) const {
        Result out;
        out.text = std::make_shared<rd::PageText>();
        out.skew = ink_.skew;
        out.whole = !late();
        out.refused = std::move(why);
        out.judged = ink_.judged;
        out.fit = fit_;
        return out;
    }

    bool late() const { return std::chrono::steady_clock::now() > until_; }
    const TextLine& line(int i) const { return layout_.lines[static_cast<size_t>(i)]; }

    void spans() {
        gains_.assign(layout_.lines.size(), 1.0f);
        ofLine_.resize(layout_.lines.size());
        for (size_t i = 0; i < layout_.lines.size(); ++i) {
            const TextLine& l = layout_.lines[i];
            const auto add = [&](int from, int to) {
                Span s;
                s.line = static_cast<int>(i);
                s.x0 = static_cast<float>(from);
                s.x1 = static_cast<float>(to);
                ofLine_[i].push_back(spans_.size());
                spans_.push_back(std::move(s));
            };
            int from = 0, to = 0;
            const int longest = std::max(40, static_cast<int>(l.high * 100));
            for (const int p : l.pieces) {
                const gfx::IRect& b = layout_.pieces[static_cast<size_t>(p)].box;
                if (to > from && (static_cast<float>(b.left - to) > std::max(2.0f, 0.45f * l.high) || b.right - from > longest)) {
                    add(from, to);
                    from = to = 0;
                }
                if (to <= from) from = b.left, to = b.right;
                else to = std::max(to, b.right);
            }
            if (to > from) add(from, to);
            for (size_t k = 1; k < ofLine_[i].size(); ++k) {
                Span &a = spans_[ofLine_[i][k - 1]], &b = spans_[ofLine_[i][k]];
                a.right = b.left = (a.x1 + b.x0) / 2;
            }
            // Thin letters are nowhere quite dark: how dark this line's get.
            std::vector<float> deep;
            for (int y = std::max(0, l.box.top); y < std::min(ink_.h, l.box.bottom); ++y)
                for (int x = std::max(0, l.box.left); x < std::min(ink_.w, l.box.right); ++x) if (const float v = ink_.at(x, y); v > 0.2f && mine(x, y, static_cast<int>(i))) deep.push_back(v);
            if (deep.empty()) continue;
            const auto at = deep.begin() + static_cast<std::ptrdiff_t>(deep.size() * 95 / 100);
            std::nth_element(deep.begin(), at, deep.end());
            gains_[i] = std::clamp(1 / *at, 1.0f, 4.0f);
        }
    }

    /// Whether the ink there may be this line's.
    bool mine(int x, int y, int line) const {
        const int32_t p = layout_.piece[static_cast<size_t>(y) * static_cast<size_t>(ink_.w) + static_cast<size_t>(x)];
        return p >= 0 && layout_.pieces[static_cast<size_t>(p)].line == line;
    }

    /// The span's ink with its low letters kHigh high, and not leaning.
    Strip stripOf(const Span& s, const Setting& how, float lean) const {
        const float high = how.high, shift = how.shift;
        const TextLine& l = line(s.line);
        const float scale = high / static_cast<float>(kHigh);
        Strip out;
        out.cols = std::clamp(static_cast<int>(std::ceil((s.x1 - s.x0) / scale)) + 2 * kPad, 1, 4000);
        out.ink.resize(static_cast<size_t>(out.cols) * static_cast<size_t>(kRows));
        const float gain = gains_[static_cast<size_t>(s.line)] * how.gain;
        const int left = std::max(0, static_cast<int>(std::max(s.left, 0.0f))), right = static_cast<int>(std::min(s.right, static_cast<float>(ink_.w)));
        const auto at = [&](int x, int y) { return x < left || y < 0 || x >= right || y >= ink_.h || !mine(x, y, s.line) ? 0.0f : ink_.at(x, y); };
        const auto between = [&](float x, float y) {
            const float fx = std::floor(x - 0.5f), fy = std::floor(y - 0.5f), u = x - 0.5f - fx, v = y - 0.5f - fy;
            const int i = static_cast<int>(fx), j = static_cast<int>(fy);
            return (at(i, j) * (1 - u) + at(i + 1, j) * u) * (1 - v) + (at(i, j + 1) * (1 - u) + at(i + 1, j + 1) * u) * v;
        };
        const int n = std::clamp(static_cast<int>(std::ceil(scale)), 1, 8);
        for (int c = 0; c < out.cols; ++c)
            for (int r = 0; r < kRows; ++r) {
                float sum = 0;
                for (int a = 0; a < n; ++a)
                    for (int b = 0; b < n; ++b) {
                        const float down = (static_cast<float>(r - kAbove) + shift + (static_cast<float>(a) + 0.5f) / static_cast<float>(n)) * scale;
                        const float x = s.x0 + (static_cast<float>(c - kPad) + (static_cast<float>(b) + 0.5f) / static_cast<float>(n)) * scale;
                        sum += between(x - lean * down, l.baseAt(x) + down);
                    }
                out.ink[static_cast<size_t>(c) * static_cast<size_t>(kRows) + static_cast<size_t>(r)] = std::min(gain * sum / static_cast<float>(n * n), 1.0f);
            }
        out.settle();
        return out;
    }

    /// How soft letters are in a strip: by the picture's own pixels, and its blur.
    float blurOf(float high, float soft) const {
        const float up = static_cast<float>(kHigh) / high, own = ink_.enlarged > 1 ? 0.38f * times() : 0.5f;
        return std::clamp(up * std::sqrt(own * own + soft * soft), 0.4f, 6.0f);
    }
    BankRef bankFor(const gfx::FaceRef& face, float high, float soft) const { return bankOf(face, blurOf(high, soft), language_->characters()); }
    BankRef bankFor(const Setting& how) const {
        const Found& f = fonts_[static_cast<size_t>(how.font)];
        return f.bank && std::fabs(how.high / f.high - 1) < 0.12f ? f.bank : bankFor(f.face, how.high, how.soft);
    }
    float times() const { return static_cast<float>(ink_.enlarged); }

    /// The spans that tell most of a line's font: of a fair length.
    std::vector<size_t> samples(int line, size_t most) const {
        std::vector<size_t> all = ofLine_[static_cast<size_t>(line)];
        const float high = layout_.lines[static_cast<size_t>(line)].high;
        const auto worth = [&](size_t i) {
            const float n = (spans_[i].x1 - spans_[i].x0) / high;
            return n > 14 ? 14 - (n - 14) * 0.3f : n;
        };
        std::sort(all.begin(), all.end(), [&](size_t a, size_t b) { return worth(a) > worth(b); });
        if (all.size() > most) all.resize(most);
        return all;
    }

    float value(const std::vector<size_t>& some, const BankRef& bank, const Setting& how) const {
        if (!bank || how.high < 3) return 1e9f;
        float score = 0, power = 0;
        for (const size_t i : some) {
            const Strip strip = stripOf(spans_[i], how, bank->lean);
            const float own = strip.power.back();
            score += std::min(readStrip(strip, *bank, *language_, kLanguage).score, own * 3);
            power += own;
        }
        return power > 0 ? score / power : 1e9f;
    }

    void rate(std::vector<Candidate>& all, const std::vector<size_t>& some) const {
        util::parallelFor(all.size(), 1, [&](size_t i) {
            Candidate& c = all[i];
            Setting how;
            how.high = c.high;
            how.soft = c.soft;
            c.value = late() ? 1e9f : value(some, bankFor(c.face, c.high, c.soft), how);
        });
        std::stable_sort(all.begin(), all.end(), [](const Candidate& a, const Candidate& b) { return a.value < b.value; });
    }

    /// The face and size that look most like a line, of all there are.
    Candidate search(int number) const {
        const TextLine& l = line(number);
        const std::vector<size_t> some = samples(number, 3), one(some.begin(), some.begin() + (some.empty() ? 0 : 1));
        Candidate best;
        if (some.empty()) return best;
        // How blurred it is was judged by its edges, and is told better by the letters themselves.
        const bool first = fonts_.empty();
        const float soft = first ? ink_.judged.blur * times() : fonts_[0].soft, unit = times();
        for (const bool common : {true, false}) {
            std::vector<Candidate> all;
            for (const gfx::FaceRef& face : Shelf::it().faces(common)) {
                all.push_back({face, l.high, soft + 0.1f * unit});
                if (l.other > 0) all.push_back({face, l.other, soft + 0.1f * unit});
            }
            rate(all, one);
            if (all.size() > 10) all.resize(10);
            std::vector<Candidate> tries;
            for (const Candidate& c : all)
                for (const float size : {0.95f, 1.0f, 1.05f})
                    for (const float blur : {0.6f * soft, soft + 0.2f * unit, 1.5f * soft + 0.5f * unit}) tries.push_back({c.face, c.high * size, blur});
            rate(tries, some);
            if (tries.size() > 4) tries.resize(4);
            std::vector<Candidate> fine = tries;
            for (const Candidate& c : tries)
                for (const float size : {0.975f, 1.0f, 1.025f})
                    for (const float blur : {-0.2f, 0.2f}) fine.push_back({c.face, c.high * size, std::max(0.0f, c.soft + blur * std::max(c.soft, unit))});
            rate(fine, some);
            if (!fine.empty() && fine[0].value < best.value) best = fine[0];
            // The rest of the machine's fonts take longer: once, where none of the usual ones is alike.
            if (best.value < kAlike || !first || late()) break;
        }
        return best;
    }

    /// Which font each line is in: one the page is known to have, or another.
    void settings() {
        settings_.resize(layout_.lines.size());
        std::vector<std::pair<float, int>> order;   // those that say most first
        for (int i = 0; i < static_cast<int>(settings_.size()); ++i) {
            float n = 0;
            for (const size_t s : ofLine_[static_cast<size_t>(i)]) n += (spans_[s].x1 - spans_[s].x0) / line(i).high;
            order.emplace_back(-std::min(n, 30.0f) - 0.1f * std::min(line(i).high, 40.0f), i);
        }
        std::sort(order.begin(), order.end());
        int searches = 0, vain = 0;
        float least = 1;
        for (const auto& [n, i] : order) {
            if (vain >= 3 && fonts_.empty()) return;   // not the fourth time either
            if (late()) break;
            const TextLine& l = line(i);
            Setting& to = settings_[static_cast<size_t>(i)];
            const std::vector<size_t> some = samples(i, 2);
            if (some.empty()) continue;
            std::vector<Setting> all;
            for (int f = 0; f < static_cast<int>(fonts_.size()); ++f) {
                const float known = fonts_[static_cast<size_t>(f)].high;
                std::vector<float> highs{l.high};
                if (l.other > 0) highs.push_back(l.other);
                if (std::any_of(highs.begin(), highs.end(), [&](float h) { return std::fabs(h / known - 1) < 0.2f; })) highs.push_back(known);
                for (const float h : highs) all.push_back({f, h, fonts_[static_cast<size_t>(f)].soft});
            }
            util::parallelFor(all.size(), 1, [&](size_t k) { all[k].value = value(some, bankFor(all[k]), all[k]); });
            for (const Setting& s : all) if (s.value < to.value) to = s;
            // A search takes a while: only for a line that says enough to tell a font
            // by, and that is read worse than the page's others.
            const float enough = fonts_.empty() ? 0.0f : std::max(0.1f, 1.45f * least);
            if (to.value > enough && searches < 6 && (fonts_.empty() || n < -8)) {
                ++searches;
                const Candidate c = search(i);
                if (!c.face || c.value > kRubbish) {
                    ++vain;
                } else if (c.value < 0.85f * to.value) {
                    to = {static_cast<int>(fonts_.size()), c.high, c.soft};
                    to.value = c.value;
                    fonts_.push_back({c.face, c.high, c.soft, nullptr});
                }
            }
            if (to.font >= 0 && n < -8) least = std::min(least, to.value);
        }
        // Each line set right by parts of a pixel: how high it stands, how large,
        // how blurred and how dark it is.
        util::parallelFor(settings_.size(), 1, [&](size_t i) {
            Setting& to = settings_[i];
            const std::vector<size_t> some = samples(static_cast<int>(i), 2);
            if (to.font < 0 || some.empty()) return;
            for (const float step : {1.0f, 0.5f})
                for (int what = 0; what < 4; ++what)
                    for (const float d : {-step, step}) {
                        if (late()) return;
                        Setting s = to;
                        if (what == 0) s.shift += d;
                        else if (what == 1) s.high *= 1 + 0.03f * d;
                        else if (what == 2) s.gain *= 1 + 0.12f * d;
                        else s.soft = std::max(0.0f, s.soft + 0.25f * d * std::max(s.soft, times()));
                        s.value = value(some, bankFor(s), s);
                        if (s.value < to.value) to = s;
                    }
        });
    }

    void readAll() {
        util::parallelFor(spans_.size(), 1, [&](size_t i) {
            Span& s = spans_[i];
            const Setting& how = settings_[static_cast<size_t>(s.line)];
            if (how.font < 0 || late()) return;
            const BankRef bank = bankFor(how);
            if (!bank) return;
            s.strip = stripOf(s, how, bank->lean);
            s.reading = readStrip(s.strip, *bank, *language_, kLanguage);
            chooseWords(s.strip, *bank, *language_, s.reading);
            s.margins = marginsOf(s.strip, *bank, *language_, kLanguage, s.reading);
        });
    }

    /// The letters that were read for certain teach how this page draws them,
    /// and with those all of it is read again.
    void learn() {
        for (size_t f = 0; f < fonts_.size(); ++f) {
            Found& font = fonts_[f];
            const BankRef drawn = bankFor(font.face, font.high, font.soft);
            if (!drawn || late()) continue;
            struct Seen { std::vector<float> sum; int n = 0; };
            std::vector<Seen> seen(drawn->shapes.size());
            for (const Span& s : spans_) {
                const Setting& how = settings_[static_cast<size_t>(s.line)];
                if (how.font != static_cast<int>(f) || std::fabs(how.high / font.high - 1) >= 0.12f || s.reading.share > 0.4f) continue;
                for (size_t i = 0; i < s.reading.letters.size(); ++i) {
                    const Letter& l = s.reading.letters[i];
                    if (l.shape < 0 || s.margins[i] < 3 || l.at < 0 || l.at + l.cols > s.strip.cols) continue;
                    const Shape& shape = drawn->shapes[static_cast<size_t>(l.shape)];
                    if (l.off > 0.45f * shape.energy) continue;
                    Seen& to = seen[static_cast<size_t>(l.shape)];
                    to.sum.resize(shape.ink.size());
                    const float* from = s.strip.ink.data() + static_cast<size_t>(l.at) * static_cast<size_t>(kRows);
                    for (size_t k = 0; k < to.sum.size(); ++k) to.sum[k] += from[k];
                    ++to.n;
                }
            }
            auto taught = std::make_shared<Bank>(*drawn);
            bool any = false;
            for (size_t g = 0; g < seen.size(); ++g) {
                if (seen[g].n < 3) continue;
                Shape& shape = taught->shapes[g];
                for (size_t k = 0; k < shape.ink.size(); ++k) shape.ink[k] = (2 * shape.ink[k] + seen[g].sum[k]) / static_cast<float>(2 + seen[g].n);
                shape.settle();
                any = true;
            }
            if (any) font.bank = std::move(taught);
        }
        if (std::any_of(fonts_.begin(), fonts_.end(), [](const Found& f) { return f.bank != nullptr; }) && !late()) readAll();
    }

    /// How sure a word is, from its letters: the least sure of them, and how well all of it fits.
    float sure(const std::vector<const float*>& margins, float share, std::string_view text) const {
        float least = 100;
        for (const float* m : margins) least = std::min(least, std::max(*m, 0.0f));
        float p = 1 - std::exp(-(least + 0.4f) / 2.5f);
        std::u32string word = rd::fromUtf8(text);
        const auto part = [](char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c < 0x250); };
        while (!word.empty() && !part(word.back())) word.pop_back();
        while (!word.empty() && !part(word.front())) word.erase(word.begin());
        if (word.size() > 1 && language_->knows(word)) p = 1 - (1 - p) * 0.35f;
        return std::clamp(p * std::clamp(1.2f - 1.4f * share, 0.05f, 1.0f), 0.0f, 1.0f);
    }

    Result written(const Options& options) {
        // Laid out as a page whose text is about ten points large.
        float unit = options.scale > 0 ? 1 / (options.scale * times()) : 0;
        if (!(unit > 0)) {
            std::vector<float> sizes;
            for (const Span& s : spans_) if (const Setting& how = settings_[static_cast<size_t>(s.line)]; how.font >= 0) sizes.push_back(sizeOf(how));
            if (!sizes.empty()) std::nth_element(sizes.begin(), sizes.begin() + static_cast<std::ptrdiff_t>(sizes.size() / 2), sizes.end());
            unit = sizes.empty() ? 0.75f : 10 / sizes[sizes.size() / 2];
        }
        rd::Collected page;
        for (const Found& f : fonts_) page.fonts.push_back({nullptr, f.face->family(), f.face->style().weight >= 600, f.face->style().italic});
        std::vector<float> margins, shares;   // of each glyph
        const auto scaled = [&](const gfx::Rect& r, float by) { return gfx::Rect{r.left * by, r.top * by, r.right * by, r.bottom * by}; };
        for (const Span& s : spans_) {
            const TextLine& l = line(s.line);
            const Setting& how = settings_[static_cast<size_t>(s.line)];
            const bool one = s.reading.letters.size() < 2;
            if (how.font < 0 || s.reading.letters.empty() || s.reading.share > (one ? 0.4f : 0.6f)) {   // no writing
                if (s.x1 - s.x0 > 2 * l.high && static_cast<float>(l.box.height()) > 2 * l.high) page.pictures.push_back({scaled({s.x0, static_cast<float>(l.box.top), s.x1, static_cast<float>(l.box.bottom)}, unit), 0, 0});
                continue;
            }
            const Found& font = fonts_[static_cast<size_t>(how.font)];
            const float scale = how.high / static_cast<float>(kHigh), size = sizeOf(how);
            const gfx::FontMetrics m = font.face->metrics(size, gfx::Hint::None);
            for (size_t i = 0; i < s.reading.letters.size(); ++i) {
                const Letter& c = s.reading.letters[i];
                rd::Glyph g;
                const float x = s.x0 + static_cast<float>(c.at - kPad) * scale;
                switch (c.c) {
                case 0xFB00: g.text = U"ff"; break;
                case 0xFB01: g.text = U"fi"; break;
                case 0xFB02: g.text = U"fl"; break;
                case 0xFB03: g.text = U"ffi"; break;
                case 0xFB04: g.text = U"ffl"; break;
                default: g.text.assign(1, c.c);
                }
                g.at = {x * unit, (l.baseAt((s.x0 + s.x1) / 2) + how.shift * scale) * unit};
                g.along = {1, 0};
                g.width = static_cast<float>(c.cols) * scale * unit;
                g.size = size * unit;
                g.ascent = -m.ascent * unit;
                g.descent = -m.descent * unit;
                g.font = how.font;
                g.mark = static_cast<int>(margins.size());
                margins.push_back(s.margins[i]);
                shares.push_back(s.reading.share);
                page.glyphs.push_back(std::move(g));
            }
        }
        for (const gfx::Rect& r : layout_.rules) page.rules.push_back(scaled(r, unit));
        for (const gfx::Rect& r : layout_.pictures) page.pictures.push_back({scaled(r, unit), static_cast<int>(r.width()), static_cast<int>(r.height())});
        rd::Budget budget;
        budget.begin(20, uint64_t{1} << 30);
        auto text = std::make_shared<rd::PageText>(rd::layOut(std::move(page), budget));

        Result out;
        out.skew = ink_.skew;
        out.whole = !late();
        out.judged = ink_.judged;
        out.fit = fit_;
        for (rd::Word& w : text->words) {
            // Its letters follow one another from the first on; one may be two characters.
            std::vector<const float*> own;
            const size_t first = static_cast<size_t>(std::max(w.mark, 0));
            for (size_t i = first; i < margins.size() && own.size() < rd::fromUtf8(w.text).size() && shares[i] == shares[first]; ++i) own.push_back(&margins[i]);
            out.confidence.push_back(first < shares.size() ? sure(own, shares[first], w.text) : 0.0f);
            w.mark = -1;
        }
        const rd::PageOf whole{text, static_cast<float>(ink_.h) * unit};
        out.markdown = rd::markdown(rd::articleOfPage(whole, static_cast<float>(ink_.w) * unit, rd::stylesOf({whole})), [](const rd::Node&) { return std::string(); });
        place(*text, unit, options.scale > 0 ? 1 / options.scale : 1.0f);
        out.text = std::move(text);
        return out;
    }

    /// The font's size in the picture's pixels.
    float sizeOf(const Setting& how) const {
        const BankRef bank = bankFor(how);
        return bank ? bank->em * how.high / static_cast<float>(kHigh) : how.high * 2;
    }

    /// From the straight page, `from` units to its pixel, back to the picture as it was given, `to` units to its own.
    void place(rd::PageText& t, float from, float to) const {
        const float size = to / (from * times());
        const auto box = [&](gfx::Rect& r) {
            const gfx::Point middle = ink_.before({(r.left + r.right) / 2 / from, (r.top + r.bottom) / 2 / from});
            const float w = r.width() * size / 2, h = r.height() * size / 2;
            r = {middle.x * to - w, middle.y * to - h, middle.x * to + w, middle.y * to + h};
        };
        for (rd::Word& w : t.words) box(w.box), w.size *= size;
        for (rd::Line& l : t.lines) box(l.box);
        for (rd::Paragraph& p : t.paragraphs) box(p.box), p.size *= size;
        for (rd::Table& table : t.tables) {
            box(table.box);
            for (std::vector<rd::Table::Cell>& row : table.rows) for (rd::Table::Cell& c : row) box(c.box);
        }
        for (rd::Collected::Picture& p : t.pictures) box(p.box);
    }

    std::chrono::steady_clock::time_point until_;
    std::shared_ptr<const Language> language_;
    Ink ink_;
    Layout layout_;
    std::vector<Span> spans_;
    std::vector<std::vector<size_t>> ofLine_;
    std::vector<float> gains_;
    std::vector<Setting> settings_;
    std::vector<Found> fonts_;
    float fit_ = 0;
};

} // namespace

Result read(const uint8_t* rgba, int w, int h, const Options& options) {
    if (!rgba || w < 8 || h < 8) {
        Result none;
        none.text = std::make_shared<rd::PageText>();
        return none;
    }
    return Page(rgba, w, h, options).result(options);
}

} // namespace bro::ocr
