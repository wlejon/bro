// Live DOM differentiable layout (`tape.bindDomStyle` / `tape.solveDomLayout`).
//
// `bindDomStyle(el, props)` turns CSS properties of a live element into tape
// parameters. Their initial values come from the engine's resolved style and
// laid-out box, and adamStep()/sgdStep() write them back as inline styles.
//
// `solveDomLayout(container)` returns the children's border boxes `[x, y, w, h]`
// relative to the container's border box, which is what getBoundingClientRect
// gives relative to the container's. The values come from replaying htmlayout's
// flex and grid steps (host_diff_tape_dom_model.h).
//
// Each axis (x, y) is modelled when its layout is something the replay covers.
// Otherwise that axis's boxes are read from the engine's real layout as
// constants, unless a bound parameter affects the axis; then solveDomLayout
// throws rather than return a gradient that is wrong. Structural features the
// replay never covers (wrap, reverse, order, explicit grid placement, ...)
// always throw.
#include "bronze_host/host_diff_tape_dom_model.h"
#include "bronze_host/host_element.h"
#include "dom/element_geometry.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

using namespace dom_layout;

// ---------------------------------------------------------------------------
// Bindable properties
// ---------------------------------------------------------------------------
bool isTrackProp(const std::string& k) { return k == "grid-template-columns" || k == "grid-template-rows"; }
bool isBindable(const std::string& k) {
    static const char* kProps[] = {
        "width", "height", "padding", "padding-top", "padding-right", "padding-bottom", "padding-left",
        "margin", "margin-top", "margin-right", "margin-bottom", "margin-left", "gap", "row-gap",
        "column-gap", "flex-grow", "flex-shrink", "flex-basis", "grid-template-columns", "grid-template-rows"};
    for (const char* p : kProps) if (k == p) return true;
    return false;
}
bool isUnitless(const std::string& k) { return k == "flex-grow" || k == "flex-shrink"; }
// A shorthand binding and a longhand it covers would be two parameters for one value.
bool overlaps(const std::string& a, const std::string& b) {
    auto covers = [](const std::string& sh, const std::string& lh) {
        if (sh == "gap") return lh == "row-gap" || lh == "column-gap";
        return (sh == "padding" || sh == "margin") && lh.rfind(sh + "-", 0) == 0;
    };
    return covers(a, b) || covers(b, a);
}

bool readEdge(const dom::Element* el, const std::string& k, const std::string& e, std::vector<double>& vals,
              std::string& err) {
    const auto& box = el->layoutBox();
    const Edges& ed = e == "padding" ? box.padding : box.margin;
    double v[4];
    for (int s = 0; s < 4; ++s) {
        if (cs(el, (e + "-" + sideName(s)).c_str()) == "auto") {
            err = e + "-" + sideName(s) + " is auto; auto margins cannot be bound";
            return false;
        }
        v[s] = sideOf(ed, s);
    }
    if (k == e) {
        if (std::fabs(v[0] - v[1]) > 1e-3 || std::fabs(v[0] - v[2]) > 1e-3 || std::fabs(v[0] - v[3]) > 1e-3) {
            err = e + " differs per side; bind " + e + "Top/Right/Bottom/Left individually";
            return false;
        }
        vals.push_back(v[0]);
        return true;
    }
    for (int s = 0; s < 4; ++s) {
        if (k == e + "-" + sideName(s)) { vals.push_back(v[s]); return true; }
    }
    err = k + " cannot be bound";
    return false;
}

// The element's current value(s) for a bindable property, from the resolved
// style and the laid-out box (layout must be flushed).
bool readLive(const dom::Element* el, const std::string& k, std::vector<double>& vals,
              std::vector<bool>& isFr, std::string& err) {
    vals.clear();
    isFr.clear();
    if (isTrackProp(k)) {
        const std::string spec = cs(el, k.c_str());
        if (parseTracks(spec, vals, isFr)) return true;
        err = k + " is '" + spec + "'; only lists of <number>fr / <number>px tracks can be bound";
        return false;
    }
    if (k == "width" || k == "height") {
        const int ax = k == "width" ? kX : kY;
        const Len l = parseLen(cs(el, k.c_str()));
        if (l.k == LK::Px) { vals.push_back(l.v); return true; }
        const auto& box = el->layoutBox();
        const double content = ax == kX ? box.contentRect.width : box.contentRect.height;
        vals.push_back(isBorderBox(el) ? content + pbOf(el, ax) : content);
        return true;
    }
    if (k.rfind("padding", 0) == 0) return readEdge(el, k, "padding", vals, err);
    if (k.rfind("margin", 0) == 0) return readEdge(el, k, "margin", vals, err);
    if (k == "gap" || k == "row-gap" || k == "column-gap") {
        const Len r = parseLen(gapString(el, kY)), c = parseLen(gapString(el, kX));
        if (r.k == LK::Other || r.k == LK::Pct || c.k == LK::Other || c.k == LK::Pct) {
            err = k + " must be a px length to be bound";
            return false;
        }
        if (k == "gap" && std::fabs(r.v - c.v) > 1e-3) {
            err = "row-gap and column-gap differ; bind rowGap and columnGap individually";
            return false;
        }
        vals.push_back(k == "row-gap" ? r.v : c.v);
        return true;
    }
    if (isUnitless(k)) {
        double v = 0.0;
        if (!parseNumber(cs(el, k.c_str()), v)) v = k == "flex-shrink" ? 1.0 : 0.0;
        vals.push_back(v);
        return true;
    }
    if (k == "flex-basis") {
        const std::string raw = cs(el, "flex-basis");
        const Len l = parseLen(raw);
        if (l.k != LK::Px) {
            err = "flex-basis is '" + raw + "'; set a px flex-basis to bind it (or bind width/height)";
            return false;
        }
        vals.push_back(l.v);
        return true;
    }
    err = k + " cannot be bound";
    return false;
}

std::string formatTracks(const std::vector<float>& v, const std::vector<bool>& isFr) {
    std::string out;
    char buf[48];
    for (size_t i = 0; i < v.size(); ++i) {
        std::snprintf(buf, sizeof(buf), isFr[i] ? "%.5ffr" : "%.4fpx", static_cast<double>(v[i]));
        if (i) out += ' ';
        out += buf;
    }
    return out;
}

Value js_tapeBindDomStyle(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.bindDomStyle");
    if (!st) return ev::throwTypeError("DiffTape.bindDomStyle: invalid tape");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.bindDomStyle: expects (element, props)");
    dom::Element* el = hostElementOf(args[0]);
    if (!el) return ev::throwTypeError("DiffTape.bindDomStyle: argument 0 must be a DOM Element");

    std::vector<std::string> props;
    if (!readStringArray(args[1], props, "DiffTape.bindDomStyle")) return ev::undefined();
    flushLayout(el);

    const brotensor::Device dev = brotensor::default_device();
    ev::ObjectBuilder out;
    for (const std::string& rawProp : props) {
        const std::string kebab = dom::StyleProxy::camelToKebab(rawProp);
        if (!isBindable(kebab)) {
            return ev::throwTypeError("DiffTape.bindDomStyle: '" + rawProp +
                                      "' is not bindable (width, height, padding[Side], margin[Side], gap, "
                                      "rowGap, columnGap, flexGrow, flexShrink, flexBasis, "
                                      "gridTemplateColumns, gridTemplateRows)");
        }
        if (auto* ex = findDomBinding(*st, el, kebab)) {
            out.set(rawProp, ex->paramJs.get());
            continue;
        }
        for (const auto& b : st->domBindings) {
            if (b.el == el && overlaps(b.kebabProp, kebab)) {
                return ev::throwTypeError("DiffTape.bindDomStyle: '" + kebab + "' overlaps the bound '" +
                                          b.kebabProp + "' on the same element");
            }
        }
        std::vector<double> vals;
        std::vector<bool> isFr;
        std::string err;
        if (!readLive(el, kebab, vals, isFr, err)) return ev::throwRangeError("DiffTape.bindDomStyle: " + err);
        std::vector<float> init(vals.begin(), vals.end());
        const int cols = static_cast<int>(init.size());
        brotensor::Tensor initT = brotensor::Tensor::from_host_on(dev, init.data(), 1, cols);
        brotensor::Tensor* pPtr = nullptr;
        Value pJs = st->registerLiveParam("dom:" + kebab, std::move(initT), nullptr, nullptr, pPtr);

        // The element wrapper stays alive while the tape holds the binding.
        auto elShared = std::make_shared<ev::Persistent>(args[0]);
        st->liveBindings.back().pullFromLive = [elShared, el, kebab, cols, pPtr]() {
            if (!hostElementOf(elShared->get())) return;
            flushLayout(el);
            std::vector<double> v;
            std::vector<bool> fr;
            std::string e;
            if (!readLive(el, kebab, v, fr, e) || static_cast<int>(v.size()) != cols) return;
            std::vector<float> f(v.begin(), v.end());
            pPtr->copy_from_host_raw(f.data(), f.size() * sizeof(float));
        };
        st->liveBindings.back().pushToLive = [elShared, el, kebab, isFr, pPtr]() {
            if (!hostElementOf(elShared->get())) return;
            std::vector<float> v = pPtr->to_host_vector();
            if (kebab.rfind("margin", 0) != 0) {
                for (float& x : v) x = std::max(0.0f, x);
                pPtr->copy_from_host_raw(v.data(), v.size() * sizeof(float));
            }
            if (isTrackProp(kebab)) {
                el->style().setProperty(kebab, formatTracks(v, isFr));
                return;
            }
            char buf[48];
            std::snprintf(buf, sizeof(buf), isUnitless(kebab) ? "%.5f" : "%.4fpx", static_cast<double>(v[0]));
            el->style().setProperty(kebab, buf);
        };

        DomPropBinding db;
        db.el = el;
        db.kebabProp = kebab;
        db.paramJs.set(pJs);
        db.paramTensor = pPtr;
        db.trackIsFr = isFr;
        st->domBindings.push_back(std::move(db));
        out.set(rawProp, pJs);
    }
    return out.get();
}

// ---------------------------------------------------------------------------
// solveDomLayout
// ---------------------------------------------------------------------------
bool oneOf(const std::string& v, std::initializer_list<const char*> ok) {
    for (const char* o : ok) if (v == o) return true;
    return false;
}

// Features that change the layout's structure, checked for both axes.
void checkStructure(Ctx& c) {
    const dom::Element* k = c.container;
    auto bad = [](const std::string& what, const std::string& v) {
        throw LayoutError(what + " '" + v + "' is not modelled");
    };
    if (!isDefaultKw(cs(k, "transform"))) bad("the container's transform", cs(k, "transform"));
    for (const dom::Node* nd : k->childNodes()) {
        if (hasText(nd)) throw LayoutError("the container has text children (anonymous flex/grid items)");
    }
    if (!c.isGrid) {
        if (!oneOf(cs(k, "flex-wrap"), {"", "nowrap"})) bad("flex-wrap", cs(k, "flex-wrap"));
        if (!oneOf(cs(k, "flex-direction"), {"", "row", "column"})) bad("flex-direction", cs(k, "flex-direction"));
        if (cs(k, "direction") == "rtl") bad("direction", "rtl");
    } else {
        if (!oneOf(cs(k, "grid-auto-flow"), {"", "row"})) bad("grid-auto-flow", cs(k, "grid-auto-flow"));
        if (!isDefaultKw(cs(k, "grid-template-areas"))) bad("grid-template-areas", cs(k, "grid-template-areas"));
    }
    for (size_t i = 0; i < c.kids.size(); ++i) {
        const dom::Element* ch = c.kids[i];
        const std::string who = childName(i) + ": ";
        if (oneOf(cs(ch, "display"), {"none", "contents"})) bad(who + "display", cs(ch, "display"));
        const std::string pos = cs(ch, "position");
        if (!oneOf(pos, {"", "static", "relative"})) bad(who + "position", pos);
        if (pos == "relative") {
            for (const char* p : {"top", "right", "bottom", "left"}) {
                if (!isDefaultKw(cs(ch, p))) bad(who + p, cs(ch, p));
            }
        }
        double ord = 0.0;
        if (parseNumber(cs(ch, "order"), ord) && ord != 0.0) bad(who + "order", cs(ch, "order"));
        if (!isDefaultKw(cs(ch, "transform"))) bad(who + "transform", cs(ch, "transform"));
        if (!c.isGrid) continue;
        for (const char* p : {"grid-column-start", "grid-column-end", "grid-row-start", "grid-row-end",
                              "grid-area", "grid-column", "grid-row"}) {
            if (!isDefaultKw(cs(ch, p))) bad(who + p + " (explicit placement)", cs(ch, p));
        }
    }
}

// Which axes (bit 0 x, bit 1 y) the bindings on this container and its children
// feed. Every such binding must be a property the replay reads.
int boundAxes(Ctx& c) {
    int mask = 0;
    const int mainBit = 1 << (c.isCol ? kY : kX);
    auto axisBits = [](const std::string& k) {
        if (k == "width" || k == "column-gap" || k.ends_with("-left") || k.ends_with("-right")) return 1;
        if (k == "height" || k == "row-gap" || k.ends_with("-top") || k.ends_with("-bottom")) return 2;
        return 3;
    };
    for (const auto& b : c.st.domBindings) {
        const bool isContainer = b.el == c.container;
        const bool isKid = std::find(c.kids.begin(), c.kids.end(), b.el) != c.kids.end();
        if (!isContainer && !isKid) continue;
        const std::string& k = b.kebabProp;
        bool ok = false;
        int bits = 0;
        if (isContainer) {
            if (k == "grid-template-columns") { ok = c.isGrid; bits = 1; }
            else if (k == "grid-template-rows") { ok = c.isGrid; bits = 2; }
            else if (!k.starts_with("margin") && !k.starts_with("flex-")) { ok = true; bits = axisBits(k); }
        } else if (k.starts_with("flex-")) {
            ok = !c.isGrid;
            bits = mainBit;
        } else if (k == "width" || k == "height" || k.starts_with("margin")) {
            ok = true;
            bits = axisBits(k);
        }
        if (!ok) {
            throw LayoutError("a bound '" + k + "' on the " + (isContainer ? "container" : "child") +
                              " is not part of the " + (c.isGrid ? "grid" : "flex") + " layout model");
        }
        mask |= bits;
    }
    return mask;
}

bool backwardScalarTape(const STape& tape, const std::vector<int>& ids, brotensor::Device dev,
                        DiffTapeState& ts, const TapeOp& o) {
    if (!ts.slots[o.outSlot].hasGrad) return true;
    const auto dBox = ts.slots[o.outSlot].grad.to_host_vector();
    std::vector<double> adj(tape.nodes.size(), 0.0);
    for (size_t i = 0; i < ids.size(); ++i) if (ids[i] >= 0) adj[static_cast<size_t>(ids[i])] += dBox[i];
    for (size_t j = tape.nodes.size(); j-- > 0;) {
        const double a = adj[j];
        if (a == 0.0) continue;
        const auto& nd = tape.nodes[j];
        if (nd.a >= 0) adj[static_cast<size_t>(nd.a)] += a * nd.da;
        if (nd.b >= 0) adj[static_cast<size_t>(nd.b)] += a * nd.db;
    }
    std::vector<std::pair<int, std::vector<float>>> perSlot;
    for (const auto& lf : tape.leaves) {
        if (!ts.slots[lf.slot].requiresGrad) continue;
        auto it = std::find_if(perSlot.begin(), perSlot.end(), [&](const auto& p) { return p.first == lf.slot; });
        if (it == perSlot.end()) {
            perSlot.push_back({lf.slot, std::vector<float>(static_cast<size_t>(lf.cols), 0.0f)});
            it = perSlot.end() - 1;
        }
        it->second[static_cast<size_t>(lf.index)] += static_cast<float>(adj[static_cast<size_t>(lf.node)]);
    }
    for (auto& [slot, g] : perSlot) {
        ts.accumulateGrad(slot, brotensor::Tensor::from_host_on(dev, g.data(), 1, static_cast<int>(g.size())));
    }
    return true;
}

Value js_tapeSolveDomLayout(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.solveDomLayout");
    if (!st) return ev::throwTypeError("DiffTape.solveDomLayout: invalid tape");
    if (args.empty()) return ev::throwTypeError("DiffTape.solveDomLayout: expects (containerElement)");
    dom::Element* container = hostElementOf(args[0]);
    if (!container) return ev::throwTypeError("DiffTape.solveDomLayout: argument 0 must be a DOM Element");
    flushLayout(container);

    Ctx c{*st, container, container->children()};
    if (c.kids.empty()) return ev::throwRangeError("DiffTape.solveDomLayout: container has no child elements");
    const std::string display = cs(container, "display");
    c.isGrid = display == "grid" || display == "inline-grid";
    if (!c.isGrid && display != "flex" && display != "inline-flex") {
        return ev::throwRangeError("DiffTape.solveDomLayout: container display is '" + display +
                                   "'; only flex and grid are modelled");
    }
    c.isCol = !c.isGrid && cs(container, "flex-direction") == "column";
    const size_t n = c.kids.size();

    auto tape = std::make_shared<STape>();
    gTape = tape.get();
    std::vector<SV> boxes(n * 4);
    bool modeled[2] = {false, false};
    try {
        checkStructure(c);
        const int mask = boundAxes(c);
        const dom::AbsoluteRect cr = borderBoxOf(container);
        for (int ax : {kX, kY}) {
            AxisOut o;
            try {
                if (c.isGrid) o = gridAxis(c, ax);
                else o = (ax == (c.isCol ? kY : kX)) ? flexMain(c) : flexCross(c);
                modeled[ax] = true;
            } catch (const ModelError& e) {
                if (mask & (1 << ax)) {
                    throw LayoutError(std::string("the ") + (ax == kX ? "x" : "y") +
                                      " axis has bound parameters but " + e.what());
                }
                // Nothing bound moves this axis: the engine's boxes are the answer.
                o = AxisOut{};
                for (dom::Element* ch : c.kids) {
                    const dom::AbsoluteRect r = borderBoxOf(ch);
                    o.pos.push_back(ax == kX ? r.x - cr.x : r.y - cr.y);
                    o.size.push_back(ax == kX ? r.width : r.height);
                }
            }
            for (size_t i = 0; i < n; ++i) {
                boxes[i * 4 + ax] = o.pos[i];
                boxes[i * 4 + 2 + ax] = o.size[i];
            }
        }
    } catch (const std::exception& e) {
        gTape = nullptr;
        return ev::throwRangeError(std::string("DiffTape.solveDomLayout: ") + e.what());
    }
    gTape = nullptr;

    std::vector<float> host(n * 4);
    std::vector<int> ids(n * 4);
    for (size_t i = 0; i < n * 4; ++i) {
        host[i] = static_cast<float>(boxes[i].v);
        ids[i] = boxes[i].id;
    }
    bool anyReq = false;
    for (const auto& lf : tape->leaves) anyReq = anyReq || st->slots[lf.slot].requiresGrad;

    const brotensor::Device dev = brotensor::default_device();
    brotensor::Tensor* outPtr = nullptr;
    Value outJs = st->allocArenaOutput(dev, static_cast<int>(n), 4, brotensor::Dtype::FP32, outPtr);
    outPtr->copy_from_host_raw(host.data(), host.size() * sizeof(float));
    const int sOut = st->ensureSlot(outJs, outPtr, anyReq);

    if (anyReq && st->recording) {
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = sOut;
        op.customBackward = [tape, ids, dev](DiffTapeState& ts, const TapeOp& o, std::string*) -> bool {
            return backwardScalarTape(*tape, ids, dev, ts, o);
        };
        st->ops.push_back(std::move(op));
    }

    ev::ObjectBuilder modeledObj;
    modeledObj.set("x", ev::fromBool(modeled[kX]));
    modeledObj.set("y", ev::fromBool(modeled[kY]));
    ev::ObjectBuilder res;
    res.set("boxes", outJs);
    res.set("mode", ev::fromUtf8(c.isGrid ? "grid" : "flex"));
    res.set("modeled", modeledObj.get());
    return res.get();
}

}  // namespace

void registerDiffTapeDomMethods(ev::ObjectBuilder& b) {
    b.def("bindDomStyle", 2, js_tapeBindDomStyle);
    b.def("solveDomLayout", 1, js_tapeSolveDomLayout);
}

}  // namespace bro::bronze_host::diff_tape_detail
