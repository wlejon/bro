#include "pdf/read/color.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace bro::pdf::read {

namespace {

std::vector<float> floats(Document& doc, const Object& o, size_t most) {
    std::vector<float> out;
    for (const double v : doc.numbers(o)) {
        if (out.size() == most) break;
        out.push_back(static_cast<float>(v));
    }
    return out;
}

float finite(float v) { return std::isfinite(v) ? v : 0; }

struct Sampled : Function {
    std::vector<int> size;
    std::vector<float> encode, decode, samples;   // samples from 0 to 1

    bool read(Document& doc, const Object& o) {
        const size_t n = domain_.size() / 2, m = range_.size() / 2;
        if (!o.isStream() || n < 1 || n > 8 || m < 1 || m > kMostComponents) return false;
        outputs_ = static_cast<int>(m);
        size_t all = m;
        for (const double v : doc.numbers(o.dict()["Size"])) {
            if (size.size() == n) break;
            size.push_back(static_cast<int>(std::clamp(v, 1.0, 1e6)));
            all *= static_cast<size_t>(size.back());
            if (all > size_t{1} << 24) return false;
        }
        if (size.size() < n) return false;
        encode = floats(doc, o.dict()["Encode"], n * 2);
        if (encode.size() < n * 2) {
            encode.clear();
            for (const int s : size) {
                encode.push_back(0);
                encode.push_back(static_cast<float>(s - 1));
            }
        }
        decode = floats(doc, o.dict()["Decode"], m * 2);
        if (decode.size() < m * 2) decode = range_;
        const int bits = doc.at(o, "BitsPerSample").integer(8);
        if (bits < 1 || bits > 32) return false;
        const Bytes b = doc.bytes(o);
        doc.budget.take(all * sizeof(float));
        if (doc.budget.spent()) return false;
        samples.resize(all, 0);
        const double most = std::pow(2.0, bits) - 1;
        size_t bit = 0;
        for (float& s : samples) {
            if ((bit + static_cast<size_t>(bits) + 7) / 8 > b.size()) break;
            uint64_t v = 0;
            for (int left = bits; left > 0;) {
                const int here = std::min(left, 8 - static_cast<int>(bit & 7));
                v = v << here | (static_cast<unsigned>(b[bit >> 3]) >> (8 - static_cast<int>(bit & 7) - here) & ((1u << here) - 1));
                bit += static_cast<size_t>(here);
                left -= here;
            }
            s = static_cast<float>(static_cast<double>(v) / most);
        }
        return true;
    }
    void eval(const float* in, float* out) const override {
        const size_t n = size.size(), m = static_cast<size_t>(outputs_);
        size_t low[8], step[8];
        float part[8];
        size_t stride = m;
        for (size_t i = 0; i < n; ++i) {
            const float d0 = domain_[2 * i], d1 = domain_[2 * i + 1];
            const float t = d1 > d0 ? (in[i] - d0) / (d1 - d0) : 0;
            const float e = std::clamp(finite(encode[2 * i] + t * (encode[2 * i + 1] - encode[2 * i])), 0.0f, static_cast<float>(size[i] - 1));
            const int at = std::min(static_cast<int>(e), std::max(0, size[i] - 2));
            part[i] = e - static_cast<float>(at);
            low[i] = static_cast<size_t>(at) * stride;
            step[i] = size[i] > 1 ? stride : 0;
            stride *= static_cast<size_t>(size[i]);
        }
        for (size_t k = 0; k < m; ++k) out[k] = 0;
        for (size_t corner = 0; corner < size_t{1} << n; ++corner) {
            float weight = 1;
            size_t at = 0;
            for (size_t i = 0; i < n; ++i) {
                const bool up = corner >> i & 1;
                weight *= up ? part[i] : 1 - part[i];
                at += low[i] + (up ? step[i] : 0);
            }
            if (weight == 0) continue;
            for (size_t k = 0; k < m; ++k) out[k] += weight * samples[at + k];
        }
        for (size_t k = 0; k < m; ++k) out[k] = decode[2 * k] + out[k] * (decode[2 * k + 1] - decode[2 * k]);
    }
};

struct Exponential : Function {
    std::vector<float> c0, c1;
    float n = 1;

    bool read(Document& doc, const Object& o) {
        c0 = floats(doc, o.dict()["C0"], kMostComponents);
        c1 = floats(doc, o.dict()["C1"], kMostComponents);
        if (c0.empty()) c0 = {0};
        if (c1.empty()) c1 = {1};
        n = static_cast<float>(doc.at(o, "N").number(1));
        outputs_ = static_cast<int>(std::min(c0.size(), c1.size()));
        domain_.resize(2);
        return true;
    }
    void eval(const float* in, float* out) const override {
        const float t = n == 1 ? in[0] : finite(std::pow(in[0], n));
        for (size_t i = 0; i < static_cast<size_t>(outputs_); ++i) out[i] = c0[i] + t * (c1[i] - c0[i]);
    }
};

struct Stitched : Function {
    std::vector<FunctionRef> parts;
    std::vector<float> bounds, encode;

    bool read(Document& doc, const Object& o, int depth) {
        domain_.resize(2);
        const std::vector<Object> all = doc.list(o.dict()["Functions"]);
        if (all.empty() || all.size() > 4096) return false;
        for (const Object& f : all) {
            parts.push_back(load(doc, f, depth + 1));
            if (!parts.back() || parts.back()->inputs() != 1 || doc.budget.spent()) return false;
            outputs_ = parts.size() == 1 ? parts[0]->outputs() : std::min(outputs_, parts.back()->outputs());
        }
        bounds = floats(doc, o.dict()["Bounds"], parts.size() - 1);
        encode = floats(doc, o.dict()["Encode"], parts.size() * 2);
        if (bounds.size() < parts.size() - 1) return false;
        while (encode.size() < parts.size() * 2) encode.push_back(static_cast<float>(encode.size() & 1));
        return true;
    }
    void eval(const float* in, float* out) const override {
        size_t k = 0;
        while (k < bounds.size() && in[0] >= bounds[k]) ++k;
        const float from = k ? bounds[k - 1] : domain_[0], to = k < bounds.size() ? bounds[k] : domain_[1];
        const float t = to > from ? (in[0] - from) / (to - from) : 0;
        const float x = finite(encode[2 * k] + t * (encode[2 * k + 1] - encode[2 * k]));
        (*parts[k])(&x, out);
    }
};

struct Several : Function {
    std::vector<FunctionRef> parts;
    void eval(const float* in, float* out) const override {
        float one[kMostComponents];
        for (size_t i = 0; i < parts.size(); ++i) {
            (*parts[i])(in, one);
            out[i] = one[0];
        }
    }
    bool read(Document& doc, const Object& o, int depth) {
        const std::vector<Object> all = doc.list(o);
        if (all.empty() || all.size() > static_cast<size_t>(kMostComponents)) return false;
        for (const Object& f : all) {
            parts.push_back(f.isArray() ? nullptr : load(doc, f, depth + 1));
            if (!parts.back() || parts.back()->inputs() != parts[0]->inputs()) return false;
        }
        if (parts.size() == 1 && parts[0]->outputs() > 1) return false;
        for (int i = 0; i < parts[0]->inputs(); ++i) {
            domain_.push_back(-1e9f);   // each holds to its own
            domain_.push_back(1e9f);
        }
        outputs_ = static_cast<int>(parts.size());
        return true;
    }
};

/// PostScript's calculator: no loops, so it ends.
struct Calculator : Function {
    enum Op : uint8_t {
        Push, If, IfElse, Abs, Add, And, Atan, Bitshift, Ceiling, Copy, Cos, Cvi, Cvr, Div, Dup, Eq, Exch, Exp, False, Floor, Ge, Gt, Idiv, Index,
        Le, Ln, Log, Lt, Mod, Mul, Ne, Neg, Not, Or, Pop, Roll, Round, Sin, Sqrt, Sub, True, Truncate, Xor
    };
    struct Step {
        Op op;
        float value = 0;
        size_t a = 0, b = 0;   // the blocks of If and IfElse
    };
    std::vector<std::vector<Step>> blocks;

    bool block(Parser& in, size_t at, int depth) {
        static constexpr std::string_view kNames[] = {"",     "",    "",      "abs",  "add", "and",      "atan",     "bitshift", "ceiling", "copy", "cos",
                                                      "cvi",  "cvr", "div",   "dup",  "eq",  "exch",     "exp",      "false",    "floor",   "ge",   "gt",
                                                      "idiv", "index", "le",  "ln",   "log", "lt",       "mod",      "mul",      "ne",      "neg",  "not",
                                                      "or",   "pop", "roll",  "round", "sin", "sqrt",    "sub",      "true",     "truncate", "xor"};
        if (depth > 32) return false;
        std::vector<size_t> open;   // blocks waiting for their if
        std::vector<Step> steps;
        for (;;) {
            const Object o = in.next();
            if (o.kind() == Object::Kind::End) return false;
            if (o.isNumber()) steps.push_back({Push, static_cast<float>(o.number())});
            else if (o.kind() == Object::Kind::Bool) steps.push_back({o.boolean() ? True : False});
            else if (o.isKeyword("{")) {
                if (blocks.size() > 1000) return false;
                open.push_back(blocks.size());
                blocks.emplace_back();
                if (!block(in, open.back(), depth + 1)) return false;
            } else if (o.isKeyword("}")) {
                blocks[at] = std::move(steps);
                return true;
            } else if (o.isKeyword("if")) {
                if (open.empty()) return false;
                steps.push_back({If, 0, open.back()});
                open.pop_back();
            } else if (o.isKeyword("ifelse")) {
                if (open.size() < 2) return false;
                steps.push_back({IfElse, 0, open[open.size() - 2], open.back()});
                open.resize(open.size() - 2);
            } else {
                const auto* it = std::find(std::begin(kNames) + 3, std::end(kNames), o.text());
                if (it == std::end(kNames)) return false;
                steps.push_back({static_cast<Op>(it - std::begin(kNames))});
            }
            if (steps.size() > 100'000) return false;
        }
    }
    bool read(Document& doc, const Object& o) {
        if (!o.isStream() || range_.size() < 2 || range_.size() / 2 > static_cast<size_t>(kMostComponents)) return false;
        outputs_ = static_cast<int>(range_.size() / 2);
        const Bytes b = doc.bytes(o);
        Parser in(b.data(), b.size(), 0, false);
        blocks.emplace_back();
        return in.next().isKeyword("{") && block(in, 0, 0);
    }

    struct Stack {
        std::array<float, 100> v{};
        int n = 0;
        void push(float x) { if (n < 100) v[static_cast<size_t>(n++)] = finite(x); }
        float pop() { return n ? v[static_cast<size_t>(--n)] : 0; }
        int popInt() { return static_cast<int>(std::clamp(pop(), -2e9f, 2e9f)); }
    };
    void run(const std::vector<Step>& steps, Stack& s) const {
        constexpr float kDegree = 0.017453292519943295f;
        for (const Step& step : steps) {
            switch (step.op) {
            case Push: s.push(step.value); break;
            case If: if (s.pop() != 0) run(blocks[step.a], s); break;
            case IfElse: run(blocks[s.pop() != 0 ? step.a : step.b], s); break;
            case Abs: s.push(std::fabs(s.pop())); break;
            case Add: { const float b = s.pop(); s.push(s.pop() + b); break; }
            case Sub: { const float b = s.pop(); s.push(s.pop() - b); break; }
            case Mul: { const float b = s.pop(); s.push(s.pop() * b); break; }
            case Div: { const float b = s.pop(), a = s.pop(); s.push(b != 0 ? a / b : 0); break; }
            case Idiv: { const int b = s.popInt(), a = s.popInt(); s.push(b ? static_cast<float>(int64_t{a} / b) : 0); break; }
            case Mod: { const int b = s.popInt(), a = s.popInt(); s.push(b ? static_cast<float>(int64_t{a} % b) : 0); break; }
            case And: { const int b = s.popInt(), a = s.popInt(); s.push(static_cast<float>(a & b)); break; }
            case Or: { const int b = s.popInt(), a = s.popInt(); s.push(static_cast<float>(a | b)); break; }
            case Xor: { const int b = s.popInt(), a = s.popInt(); s.push(static_cast<float>(a ^ b)); break; }
            case Not: { const float a = s.pop(); s.push(a == 0 ? 1.0f : a == 1 ? 0.0f : static_cast<float>(~static_cast<int>(std::clamp(a, -2e9f, 2e9f)))); break; }
            case Bitshift: {
                const int by = std::clamp(s.popInt(), -31, 31);
                const uint32_t a = static_cast<uint32_t>(s.popInt());
                s.push(static_cast<float>(static_cast<int32_t>(by >= 0 ? a << by : a >> -by)));
                break;
            }
            case Atan: {
                const float b = s.pop(), a = s.pop();
                const float d = std::atan2(a, b) / kDegree;
                s.push(d < 0 ? d + 360 : d);
                break;
            }
            case Ceiling: s.push(std::ceil(s.pop())); break;
            case Floor: s.push(std::floor(s.pop())); break;
            case Round: s.push(std::floor(s.pop() + 0.5f)); break;
            case Truncate: case Cvi: s.push(std::trunc(s.pop())); break;
            case Cvr: break;
            case Sin: s.push(std::sin(s.pop() * kDegree)); break;
            case Cos: s.push(std::cos(s.pop() * kDegree)); break;
            case Exp: { const float b = s.pop(); s.push(std::pow(s.pop(), b)); break; }
            case Ln: s.push(std::log(s.pop())); break;
            case Log: s.push(std::log10(s.pop())); break;
            case Sqrt: s.push(std::sqrt(s.pop())); break;
            case Neg: s.push(-s.pop()); break;
            case Dup: { const float a = s.pop(); s.push(a); s.push(a); break; }
            case Exch: { const float b = s.pop(), a = s.pop(); s.push(b); s.push(a); break; }
            case Pop: s.pop(); break;
            case Copy: {
                const int n = std::min(s.popInt(), s.n);
                const int from = s.n - n;
                for (int i = 0; i < n; ++i) s.push(s.v[static_cast<size_t>(from + i)]);
                break;
            }
            case Index: {
                const int i = s.popInt();
                s.push(i >= 0 && i < s.n ? s.v[static_cast<size_t>(s.n - 1 - i)] : 0);
                break;
            }
            case Roll: {
                int by = s.popInt();
                const int n = s.popInt();
                if (n <= 0 || n > s.n) break;
                by = (by % n + n) % n;
                const auto first = s.v.begin() + (s.n - n);
                std::rotate(first, first + (n - by), first + n);
                break;
            }
            case Eq: { const float b = s.pop(); s.push(s.pop() == b ? 1.0f : 0.0f); break; }
            case Ne: { const float b = s.pop(); s.push(s.pop() != b ? 1.0f : 0.0f); break; }
            case Lt: { const float b = s.pop(); s.push(s.pop() < b ? 1.0f : 0.0f); break; }
            case Le: { const float b = s.pop(); s.push(s.pop() <= b ? 1.0f : 0.0f); break; }
            case Gt: { const float b = s.pop(); s.push(s.pop() > b ? 1.0f : 0.0f); break; }
            case Ge: { const float b = s.pop(); s.push(s.pop() >= b ? 1.0f : 0.0f); break; }
            case True: s.push(1); break;
            case False: s.push(0); break;
            }
        }
    }
    void eval(const float* in, float* out) const override {
        Stack s;
        for (int i = 0; i < inputs(); ++i) s.push(in[i]);
        run(blocks[0], s);
        for (int i = outputs_; i--;) out[i] = s.pop();
    }
};

} // namespace

std::shared_ptr<const Function> Function::load(Document& doc, const Object& object, int depth) {
    const Object o = doc.resolve(object);
    doc.budget.take(1024);   // small, but a file can ask for millions
    if (depth > 8 || doc.budget.spent()) return nullptr;
    if (o.isArray()) {
        const std::vector<Object>& items = o.items();
        if (items.size() == 1) return load(doc, items[0], depth + 1);
        auto f = std::make_shared<Several>();
        return f->read(doc, o, depth) ? f : nullptr;
    }
    if (o.dict().empty()) return nullptr;
    std::shared_ptr<Function> made;
    const auto make = [&]<class T>(std::shared_ptr<T> f, auto&&... rest) {
        f->domain_ = floats(doc, o.dict()["Domain"], 64);
        f->range_ = floats(doc, o.dict()["Range"], 2 * kMostComponents);
        if (f->domain_.size() < 2) f->domain_ = {0, 1};
        f->domain_.resize(f->domain_.size() & ~size_t{1});
        f->range_.resize(f->range_.size() & ~size_t{1});
        if (f->read(doc, o, rest...)) made = std::move(f);
    };
    switch (doc.at(o, "FunctionType").integer(-1)) {
    case 0: make(std::make_shared<Sampled>()); break;
    case 2: make(std::make_shared<Exponential>()); break;
    case 3: make(std::make_shared<Stitched>(), depth); break;
    case 4: make(std::make_shared<Calculator>()); break;
    default: break;
    }
    return made;
}

void Function::operator()(const float* in, float* out) const {
    float held[kMostComponents] = {};
    const int n = std::min(inputs(), kMostComponents);
    for (int i = 0; i < n; ++i) {
        const float low = domain_[static_cast<size_t>(2 * i)], high = domain_[static_cast<size_t>(2 * i + 1)];
        held[i] = std::min(std::max(finite(in[i]), low), high);
    }
    eval(held, out);
    for (size_t i = 0; i < static_cast<size_t>(outputs_); ++i) {
        out[i] = finite(out[i]);
        if (2 * i + 1 < range_.size()) out[i] = std::min(std::max(out[i], range_[2 * i]), range_[2 * i + 1]);
    }
}

} // namespace bro::pdf::read
