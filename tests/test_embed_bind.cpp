// Unit tests for bronze::embed::makeDirectFunction and bronze::embed::embed_bind.h:
// direct env-free bindings, C++20 type deduction, fields, props, methods,
// inheritance, spans/optionals, exceptions, raw escape hatches, and realms.
#include "embed/embed.h"
#include "embed/embed_bind.h"
#include "embed/embed_unread_options.h"
#include "eval/eval.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ev = bronze::embed;
using bronze::Value;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

namespace {

struct Tag {
    std::string label;
    explicit Tag(std::string s = "tag") : label(std::move(s)) {}
};

struct BaseItem {
    int baseId = 10;
    double scale = 1.5;

    int getBaseId() const noexcept { return baseId; }
    void addScale(double d) noexcept { scale += d; }
};

struct Widget : BaseItem {
    int count = 0;
    double x = 0.0;
    std::string name;
    Tag ownedTag{"inner"};

    Widget() = default;
    Widget(int c, double xv) : count(c), x(xv), name("w") {}

    int getCount() const noexcept { return count; }
    void setCount(int c) {
        if (c < 0) throw std::runtime_error("negative count");
        count = c;
    }

    double sumSpan(std::span<const float> vals, std::optional<double> bias) const {
        double s = bias.value_or(0.0);
        for (float v : vals) s += static_cast<double>(v);
        return s;
    }

    std::string greet(std::string_view prefix, std::optional<std::string> suffix) const {
        std::string out(prefix);
        out += ":";
        out += name;
        if (suffix) out += *suffix;
        return out;
    }

    std::string describeTag(const Tag* tag, ev::Nullable<Tag> optTag) const {
        std::string s = tag->label;
        if (optTag) s += "+" + optTag.get()->label;
        return s;
    }

    std::unique_ptr<Tag> makeTag(std::string label) const {
        return std::make_unique<Tag>(std::move(label));
    }

    ev::Borrowed<Tag> borrowTag() { return ev::Borrowed<Tag>{&ownedTag}; }

    double requiredAdd(double a, double b, std::optional<double> c) const {
        return a + b + c.value_or(100.0);
    }

    void failJs() const { ev::throwTypeError("custom js type error"); }

    Value allocNoexcept(Value opt) const noexcept {
        ev::Persistent keep(opt);
        bool triggerGc = false;
        if (ev::isObject(keep.get())) {
            (void)ev::getProperty(keep.get(), "usedOpt");
            triggerGc = ev::toBool(ev::getProperty(keep.get(), "triggerGc"));
        }
        if (triggerGc) {
            ev::collectYoungGarbage();
            ev::collectGarbage();
        }
        std::string s = name + ":" + std::to_string(count);
        return ev::fromUtf8(s);
    }

    // As gl.uniform4fv is: a handle, and an array read where it lies.
    void takeList(Value, ev::Float32List list) noexcept { scale = static_cast<double>(list.count); }

    std::optional<Value> optNoexcept(Value opt) const noexcept {
        ev::Persistent keep(opt);
        if (ev::isObject(keep.get())) (void)ev::getProperty(keep.get(), "usedOpt");
        return ev::fromUtf8("opt:" + std::to_string(count));
    }

    std::string checkConstValueRef(const Value& obj, double bias) const {
        ev::Persistent keep(obj);
        if (!ev::isObject(keep.get())) return "not-obj";
        const std::string tag = ev::toUtf8(ev::getProperty(keep.get(), "tag"));
        return tag + ":" + std::to_string(static_cast<int>(bias));
    }
};

ev::HostClass g_tagClass;
ev::HostClass g_baseClass;
ev::HostClass g_widgetClass;
ev::HostClass g_otherClass;

struct OtherThing {
    int v = 42;
};

}  // namespace

BRONZE_DECLARE_CLASS_TRAITS(Tag, g_tagClass, "BindTag");
BRONZE_DECLARE_CLASS_TRAITS(BaseItem, g_baseClass, "BindBaseItem");
BRONZE_DECLARE_CLASS_TRAITS(Widget, g_widgetClass, "BindWidget");
BRONZE_DECLARE_CLASS_TRAITS(OtherThing, g_otherClass, "BindOtherThing");

namespace {

uint64_t directAddRaw(uint64_t, uint64_t, uint32_t argc, const uint64_t* argv) {
    double a = (argc > 0 && !ev::isUndefined(Value::fromRawBits(argv[0])))
                   ? ev::toDouble(Value::fromRawBits(argv[0]))
                   : 1.0;
    double b = (argc > 1 && !ev::isUndefined(Value::fromRawBits(argv[1])))
                   ? ev::toDouble(Value::fromRawBits(argv[1]))
                   : 2.0;
    return ev::fromDouble(a + b).rawBits();
}

double g_nsValue = 3.25;
std::string g_nsMode = "idle";

double nsValueGet() noexcept { return g_nsValue; }
void nsValueSet(double v) noexcept { g_nsValue = v; }
const char* nsModeGet() noexcept { return g_nsMode.c_str(); }
double nsMul(double a, std::optional<double> b) { return a * b.value_or(2.0); }
double nsReqAdd(double a, double b) { return a + b; }

void installBindings() {
    ev::bindClass<Tag>()
        .ctor<std::string>()
        .field<&Tag::label>("label")
        .install();

    ev::bindClass<BaseItem>()
        .nonConstructible()
        .field<&BaseItem::baseId>("baseId")
        .field<&BaseItem::scale>("scale")
        .method<&BaseItem::getBaseId>("getBaseId")
        .method<&BaseItem::addScale>("addScale")
        .install();

    ev::bindClass<OtherThing>()
        .ctor<>()
        .field<&OtherThing::v>("v")
        .install();

    ev::bindClass<Widget>()
        .ctor<int, double>()
        .inherit(g_baseClass)
        .readonlyField<&Widget::count>("readonlyCount")
        .field<&Widget::x>("x")
        .field<&Widget::name>("name")
        .prop<&Widget::getCount, &Widget::setCount>("count")
        .method<&Widget::sumSpan>("sumSpan")
        .method<&Widget::greet>("greet")
        .method<&Widget::describeTag>("describeTag")
        .method<&Widget::makeTag>("makeTag")
        .method<&Widget::borrowTag>("borrowTag")
        .requiredMethod<&Widget::requiredAdd>("requiredAdd")
        .method<&Widget::failJs>("failJs")
        .method<&Widget::allocNoexcept>("allocNoexcept")
        .method<&Widget::takeList>("takeList")
        .method<&Widget::optNoexcept>("optNoexcept")
        .method<&Widget::checkConstValueRef>("checkConstValueRef")
        .rawMethod("poly", 1, [](Value self, std::span<const Value> args) -> Value {
            auto* w = static_cast<Widget*>(g_widgetClass.unwrap(self));
            if (!w) ev::throwTypeError("Expected BindWidget");
            if (args.empty()) return ev::fromDouble(w->x);
            if (ev::isNumber(args[0])) return ev::fromDouble(w->x + ev::toDouble(args[0]));
            return ev::fromUtf8(w->name + ":" + ev::toUtf8(args[0]));
        })
        .rawProp(
            "summary",
            [](Value self, std::span<const Value>) -> Value {
                auto* w = static_cast<Widget*>(g_widgetClass.unwrap(self));
                if (!w) ev::throwTypeError("Expected BindWidget");
                return ev::fromUtf8(w->name + "#" + std::to_string(w->count));
            })
        .install();

    ev::Persistent ns(ev::createObject());
    ev::bindNamespace(ns.get(), "bindNs")
        .prop<&nsValueGet, &nsValueSet>("value")
        .prop<&nsModeGet>("mode")
        .fn<&nsMul>("mul")
        .requiredFn<&nsReqAdd>("reqAdd")
        .rawFn("join", 2, [](Value, std::span<const Value> args) -> Value {
            std::string out;
            for (size_t i = 0; i < args.size(); ++i) {
                if (i) out += "/";
                out += ev::toUtf8(args[i]);
            }
            return ev::fromUtf8(out);
        });
    ev::registerGlobal("bindNs", ns.get());

    ev::Persistent directFn(ev::makeDirectFunction(&directAddRaw, 2, "directAdd"));
    ev::registerGlobal("directAdd", directFn.get());
}

void runJsExpectTrue(const char* label, std::string_view code) {
    ev::CallResult r = bronze::eval::evalScript(code);
    if (r.thrown) {
        std::fprintf(stderr, "JS threw in %s: %s\n", label, ev::uncaughtReport(r.value).c_str());
        std::exit(1);
    }
    if (!ev::toBool(r.value)) {
        std::fprintf(stderr, "JS check failed in %s\n", label);
        std::exit(1);
    }
}

}  // namespace

int main() {
    installBindings();

    // 1. makeDirectFunction: .length, .name, short calls, and 20k IC/JIT loop.
    runJsExpectTrue("makeDirectFunction", R"JS(
        (() => {
            if (directAdd.length !== 2) throw new Error('length ' + directAdd.length);
            if (directAdd.name !== 'directAdd') throw new Error('name ' + directAdd.name);
            if (directAdd() !== 3) throw new Error('short 0');
            if (directAdd(10) !== 12) throw new Error('short 1');
            let sum = 0;
            for (let i = 0; i < 20000; i++) {
                sum += directAdd(i, 1);
            }
            return sum === 20000 * 19999 / 2 + 20000;
        })()
    )JS");

    // 2. ClassBinding: ctor, fields, readonlyField, prop, methods, inheritance, spans, optionals.
    runJsExpectTrue("ClassBinding_core", R"JS(
        (() => {
            'use strict';
            const w = new BindWidget(5, 2.5);
            if (!(w instanceof BindWidget)) throw new Error('instanceof BindWidget');
            if (!(w instanceof BindBaseItem)) throw new Error('instanceof BindBaseItem');
            if (w.readonlyCount !== 5 || w.x !== 2.5 || w.name !== 'w') throw new Error('fields');

            // readonlyField strict write throws TypeError
            let roErr = false;
            try { w.readonlyCount = 9; } catch (e) { roErr = e instanceof TypeError; }
            if (!roErr) throw new Error('readonly write did not throw TypeError');

            // nonConstructible throws TypeError
            let ncErr = false;
            try { new BindBaseItem(); } catch (e) { ncErr = e instanceof TypeError; }
            if (!ncErr) throw new Error('nonConstructible did not throw TypeError');

            // inherited field + method
            if (w.baseId !== 10 || w.getBaseId() !== 10) throw new Error('base get');
            w.addScale(2.5);
            if (w.scale !== 4.0) throw new Error('base method');

            // prop setter + exception from C++ std::runtime_error -> JS Error
            w.count = 12;
            if (w.count !== 12 || w.readonlyCount !== 12) throw new Error('prop count');
            let negErr = '';
            try { w.count = -1; } catch (e) { negErr = e.message; }
            if (!negErr.includes('negative count')) throw new Error('std::runtime_error: ' + negErr);

            // JS throwTypeError passthrough
            let customErr = false;
            try { w.failJs(); } catch (e) { customErr = (e instanceof TypeError) && e.message.includes('custom js type error'); }
            if (!customErr) throw new Error('failJs');

            // std::span<const float> + optional bias
            const f32 = new Float32Array([1.5, 2.5, 4.0]);
            if (w.sumSpan(f32) !== 8.0) throw new Error('span no bias');
            if (w.sumSpan(f32, 2.0) !== 10.0) throw new Error('span with bias');

            // wrong TypedArray kind or plain array -> TypeError
            let spanErr1 = false, spanErr2 = false;
            try { w.sumSpan(new Int32Array([1, 2])); } catch (e) { spanErr1 = e instanceof TypeError; }
            try { w.sumSpan([1, 2]); } catch (e) { spanErr2 = e instanceof TypeError; }
            if (!spanErr1 || !spanErr2) throw new Error('span type check');

            // string_view + optional string
            w.name = 'bro';
            if (w.greet('hi') !== 'hi:bro') throw new Error('greet 1');
            if (w.greet('hi', '!') !== 'hi:bro!') throw new Error('greet 2');

            // requiredMethod checks non-optional args, allows trailing optional
            if (w.requiredAdd(3, 4) !== 107) throw new Error('requiredAdd optional default');
            if (w.requiredAdd(3, 4, 5) !== 12) throw new Error('requiredAdd 3');
            let reqErr = false;
            try { w.requiredAdd(3); } catch (e) { reqErr = e instanceof TypeError; }
            if (!reqErr) throw new Error('requiredAdd missing arg');

            // bound pointer param + Nullable + unique_ptr + Borrowed
            const t1 = new BindTag('alpha');
            const t2 = w.makeTag('beta');
            const t3 = w.borrowTag();
            if (!(t2 instanceof BindTag) || !(t3 instanceof BindTag)) throw new Error('tag instanceof');
            if (w.describeTag(t1, null) !== 'alpha') throw new Error('describe 1');
            if (w.describeTag(t1, t2) !== 'alpha+beta') throw new Error('describe 2');
            if (t3.label !== 'inner') throw new Error('borrowed tag');

            // rawMethod / rawProp escape hatches
            if (w.poly(2.5) !== 5.0 || w.poly('ok') !== 'bro:ok') throw new Error('rawMethod');
            if (w.summary !== 'bro#12') throw new Error('rawProp');

            // 20,000-iteration IC/JIT loop over direct accessor & direct method
            w.x = 0;
            let acc = 0;
            for (let i = 0; i < 20000; i++) {
                w.x = i;
                acc += w.x + w.getBaseId();
            }
            const expected = 20000 * 19999 / 2 + 20000 * 10;
            return acc === expected;
        })()
    )JS");

    // 3. Wrong receiver checks (plain object + unrelated HostClass).
    runJsExpectTrue("wrong_receiver", R"JS(
        (() => {
            const w = new BindWidget(1, 1);
            const other = new BindOtherThing();
            let err1 = false, err2 = false, err3 = false;
            try { w.getBaseId.call({}); } catch (e) { err1 = e instanceof TypeError; }
            try { w.getBaseId.call(other); } catch (e) { err2 = (e instanceof TypeError) && e.message.includes('BindBaseItem'); }
            const desc = Object.getOwnPropertyDescriptor(BindWidget.prototype, 'x');
            try { desc.get.call(other); } catch (e) { err3 = (e instanceof TypeError) && e.message.includes('BindWidget'); }
            return err1 && err2 && err3;
        })()
    )JS");

    // 4. NamespaceBinding: props, Object.keys, fn, requiredFn, rawFn.
    runJsExpectTrue("NamespaceBinding", R"JS(
        (() => {
            'use strict';
            if (bindNs.value !== 3.25) throw new Error('ns value init');
            bindNs.value = 7.5;
            if (bindNs.value !== 7.5) throw new Error('ns value set');
            if (bindNs.mode !== 'idle') throw new Error('ns mode');

            let roErr = false;
            try { bindNs.mode = 'run'; } catch (e) { roErr = e instanceof TypeError; }
            if (!roErr) throw new Error('ns readonly prop');

            const keys = Object.keys(bindNs).sort().join(',');
            if (keys !== 'join,mode,mul,reqAdd,value') throw new Error('keys: ' + keys);

            if (bindNs.mul(5) !== 10 || bindNs.mul(5, 3) !== 15) throw new Error('ns mul');
            if (bindNs.reqAdd(4, 9) !== 13) throw new Error('ns reqAdd');
            let reqErr = false;
            try { bindNs.reqAdd(4, undefined); } catch (e) { reqErr = e instanceof TypeError; }
            if (!reqErr) throw new Error('ns reqAdd undefined');

            if (bindNs.join('a', 'b', 'c') !== 'a/b/c') throw new Error('ns rawFn');

            let total = 0;
            for (let i = 0; i < 20000; i++) {
                bindNs.value = i;
                total += bindNs.value;
            }
            return total === 20000 * 19999 / 2;
        })()
    )JS");

    // 5. Cross-realm handle isolation: handle made in realm A rejected in realm B.
    ev::Persistent instA(g_widgetClass.createInstance(std::make_unique<Widget>(7, 9.0)));
    ev::Realm* realmB = ev::createRealm();
    CHECK(realmB != nullptr);
    {
        ev::RealmScope scope(realmB);
        installBindings();
        ev::registerGlobal("foreignWidget", instA.get());
        runJsExpectTrue("cross_realm", R"JS(
            (() => {
                let threw = false;
                try {
                    BindWidget.prototype.getBaseId.call(foreignWidget);
                } catch (e) {
                    threw = e instanceof TypeError;
                }
                return threw;
            })()
        )JS");
    }
    ev::destroyRealm(realmB);

    // 6. Moving-GC safety: noexcept Value-taking/returning methods are NOT
    // tagged NoCollect (stack maps remain active even with unread-option
    // watch callbacks and JS heap allocations), while pure scalar noexcept
    // leaves still get NoCollect; and ArgStorage<span<const Elem>> roots its
    // TypedArray and rejects buffers detached during later argument coercion.
    {
        bronze::abi::HostFastDesc scalarDesc{};
        CHECK(ev::lookupHostFastDesc("host:BindBaseItem.getBaseId#method", scalarDesc));
        CHECK(scalarDesc.isNoexceptLeaf == true);

        bronze::abi::HostFastDesc valueDesc{};
        CHECK(ev::lookupHostFastDesc("host:BindWidget.allocNoexcept#method", valueDesc));
        CHECK(valueDesc.isNoexceptLeaf == false);

        bronze::abi::HostFastDesc optDesc{};
        CHECK(ev::lookupHostFastDesc("host:BindWidget.optNoexcept#method", optDesc));
        CHECK(optDesc.isNoexceptLeaf == false);

        // One handed an array of the heap never collects, whatever else it
        // takes: called fast, as a leaf.
        bronze::abi::HostFastDesc listDesc{};
        CHECK(ev::lookupHostFastDesc("host:BindWidget.takeList#method", listDesc));
        CHECK(listDesc.isNoexceptLeaf == true);

        bronze::abi::HostFastDesc constRefDesc{};
        CHECK(!ev::lookupHostFastDesc("host:BindWidget.checkConstValueRef#method", constRefDesc));

        int watchHits = 0;
        ev::setUnreadOptionHandler([&watchHits](const ev::UnreadOptions&) {
            ++watchHits;
            // Force young + full moving GCs while watchBound holds Value / optional<Value> returns.
            (void)ev::fromUtf8("unread_option_handler_alloc");
            ev::collectYoungGarbage();
            ev::collectGarbage();
        });
        runJsExpectTrue("gc_noexcept_value_and_span_detach", R"JS(
            (() => {
                const w = new BindWidget(7, 1.0);

                // Warm named helper into Tier-2 JIT while holding a fresh young object
                // across noexcept Value-returning fast calls that trigger minor + full GCs.
                function tier2NoexceptCall(widget, i) {
                    const live = { tag: 'k' + i, arr: [i, i + 1] };
                    const opts = i < 6 ? { usedOpt: 1, ['u' + i]: i, triggerGc: true }
                                       : { usedOpt: 1, triggerGc: (i % 64) === 0 };
                    const s = widget.allocNoexcept(opts);
                    if (s !== 'w:7') throw new Error('bad allocNoexcept at ' + i + ': ' + s);
                    if (live.tag !== 'k' + i || live.arr[0] !== i || live.arr[1] !== i + 1) {
                        throw new Error('live young object corrupted at ' + i);
                    }
                    return s;
                }
                for (let i = 0; i < 2500; i++) {
                    tier2NoexceptCall(w, i);
                }

                // Exercise std::optional<Value> return rooting through watchBound on Tier-2 fast path:
                // pass undefined during warmup so watched stays 0 until Tier-2 FastMethodThunkBuilder runs.
                function tier2OptCall(widget, i) {
                    const opts = i < 2000 ? undefined : (i < 2006 ? { usedOpt: 1, ['o' + i]: i } : { usedOpt: 1 });
                    const s = widget.optNoexcept(opts);
                    if (s !== 'opt:7') throw new Error('bad optNoexcept at ' + i + ': ' + s);
                }
                for (let i = 0; i < 2500; i++) {
                    tier2OptCall(w, i);
                }

                // const Value& parameter must stay rooted across later arg valueOf() GC churn.
                const churnBias = {
                    valueOf() {
                        const tmp = [];
                        for (let i = 0; i < 200; i++) tmp.push({ a: i, b: 'str' + i });
                        return 10.0;
                    }
                };
                for (let i = 0; i < 20; i++) {
                    const freshObj = { tag: 'ref' + i };
                    const got = w.checkConstValueRef(freshObj, churnBias);
                    if (got !== 'ref' + i + ':10') throw new Error('checkConstValueRef failed: ' + got);
                }

                // GC churn during arg 1 coercion must not corrupt arg 0 span.
                const fa = new Float32Array([1.5, 2.5, 3.0]);
                if (w.sumSpan(fa, churnBias) !== 17.0) throw new Error('sumSpan churn failed');

                // Detaching arg 0's ArrayBuffer during arg 1 coercion must throw TypeError.
                let detachThrew = false;
                const detachBias = {
                    valueOf() {
                        fa.buffer.transfer();
                        return 1.0;
                    }
                };
                try {
                    w.sumSpan(fa, detachBias);
                } catch (e) {
                    detachThrew = (e instanceof TypeError) && /detached/i.test(e.message);
                }
                return detachThrew;
            })()
        )JS");
        ev::setUnreadOptionHandler(nullptr);
        CHECK(watchHits >= 10);
    }

    std::printf("bro_bind_test: OK\n");
    return 0;
}
