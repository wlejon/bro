#include "bronze_host/host_dom_events_types.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_event_classes.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/event.h"
#include "embed/embed_events.h"
#include "util/log.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

HostClass g_mouseEventClass;
HostClass g_keyboardEventClass;
HostClass g_wheelEventClass;
HostClass g_focusEventClass;
HostClass g_customEventClass;

// `new File([bytes], "image.png", {type})` for a pasted image: the name and
// shape Chromium gives a pasted screenshot. undefined when File is missing.
Value makeClipboardFile(const dom::ClipboardItem& it) {
    ev::GlobalValue fileCtor = ev::globalValue("File");
    if (!fileCtor.found || !ev::isFunction(fileCtor.value)) return ev::undefined();
    ev::Persistent ctor(fileCtor.value);
    ev::Persistent view(ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(it.bytes.size())));
    ev::fillTypedArray(view.get(), it.bytes);
    ev::Persistent parts(hostArrayOf(1, [&view](size_t) { return view.get(); }));
    ev::Persistent opts(ev::createObject());
    ev::Persistent mime(ev::fromUtf8(it.mime));
    opts.set(ev::setProperty(opts.get(), "type", mime.get()));
    const std::string ext = it.mime.size() > 6 ? it.mime.substr(6) : std::string("bin");
    ev::Persistent name(ev::fromUtf8("image." + ext));
    Value args[3] = {parts.get(), name.get(), opts.get()};
    ev::CallResult r = ev::construct(ctor.get(), std::span<const Value>(args, 3));
    if (r.thrown) {
        reportBronzeError("pasted File", r.value);
        return ev::undefined();
    }
    return r.value;
}

// The PointerEvent of one report behind the move `m`, or of a point ahead.
Value makeReportEvent(const dom::MouseEvent& m, const dom::PointerPoint& p) {
    const double dx = p.clientX - m.clientX(), dy = p.clientY - m.clientY();
    const double pressure = p.pressure >= 0.0 ? p.pressure : m.buttons() != 0 ? 0.5 : 0.0;
    ObjectBuilder init;
    init.set("bubbles", ev::fromBool(true));
    init.set("cancelable", ev::fromBool(false));
    init.set("composed", ev::fromBool(true));
    init.set("clientX", ev::fromDouble(p.clientX));
    init.set("clientY", ev::fromDouble(p.clientY));
    init.set("pageX", ev::fromDouble(m.pageX() + dx));
    init.set("pageY", ev::fromDouble(m.pageY() + dy));
    init.set("screenX", ev::fromDouble(m.screenX() + dx));
    init.set("screenY", ev::fromDouble(m.screenY() + dy));
    init.set("offsetX", ev::fromDouble(m.offsetX() + dx));
    init.set("offsetY", ev::fromDouble(m.offsetY() + dy));
    init.set("button", ev::fromDouble(m.button()));
    init.set("buttons", ev::fromDouble(m.buttons()));
    init.set("ctrlKey", ev::fromBool(m.ctrlKey()));
    init.set("shiftKey", ev::fromBool(m.shiftKey()));
    init.set("altKey", ev::fromBool(m.altKey()));
    init.set("metaKey", ev::fromBool(m.metaKey()));
    init.set("pointerId", ev::fromDouble(m.pointerId()));
    init.set("isPrimary", ev::fromBool(m.isPrimaryPointer()));
    init.set("pressure", ev::fromDouble(pressure));
    init.set("tangentialPressure", ev::fromDouble(p.tangentialPressure));
    init.set("tiltX", ev::fromDouble(p.tiltX));
    init.set("tiltY", ev::fromDouble(p.tiltY));
    init.set("twist", ev::fromDouble(p.twist));
    const Value pointerType = ev::fromUtf8(m.pointerType());
    init.set("pointerType", pointerType);
    const Value made = hostMakeEvent("PointerEvent", m.type().c_str(), init.get());
    if (ev::isObject(made)) ev::setEventFlags(made, ev::EventFlag::Trusted, true);
    return made;
}

// getCoalescedEvents() of a move that stands for several reports, and
// getPredictedEvents() of one whose way on can be told. The class's own answer
// the event alone, and nothing.
void installPointerLists(ObjectBuilder& b, const dom::MouseEvent& m) {
    auto copy = std::make_shared<dom::MouseEvent>(m.type());
    copy->setClientX(m.clientX()); copy->setClientY(m.clientY());
    copy->setPageX(m.pageX());     copy->setPageY(m.pageY());
    copy->setScreenX(m.screenX()); copy->setScreenY(m.screenY());
    copy->setOffsetX(m.offsetX()); copy->setOffsetY(m.offsetY());
    copy->setButton(m.button());   copy->setButtons(m.buttons());
    copy->setCtrlKey(m.ctrlKey()); copy->setShiftKey(m.shiftKey());
    copy->setAltKey(m.altKey());   copy->setMetaKey(m.metaKey());
    copy->setPointerId(m.pointerId());
    copy->setPointerType(m.pointerType());
    copy->setIsPrimaryPointer(m.isPrimaryPointer());
    // The events are made when first asked for, and are the same ones after; the
    // array is the caller's own.
    const auto list = [&](const char* name, const std::vector<dom::PointerPoint>& points) {
        if (points.empty()) return;
        auto made = std::make_shared<ev::Persistent>(ev::undefined());
        b.def(name, 0, [copy, points, made](Value, std::span<const Value>) -> Value {
            if (!ev::isObject(made->get()))
                made->set(hostArrayOf(points.size(), [&](size_t i) { return makeReportEvent(*copy, points[i]); }));
            return hostArrayOf(points.size(),
                               [&](size_t i) { return ev::getElement(made->get(), static_cast<uint32_t>(i)); });
        });
    };
    list("getCoalescedEvents", m.coalescedPoints());
    list("getPredictedEvents", m.predictedPoints());
}

// The MIME type a DataTransfer format names: in lower case, with the legacy
// "text" and "url" spelled out.
std::string clipboardFormat(Value v) {
    std::string format = hostDomString(v);
    for (char& c : format) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return format == "text" ? "text/plain" : format == "url" ? "text/uri-list" : format;
}

// The DataTransfer of a paste or drop into an editing host, read only.
Value transferValue(const std::shared_ptr<dom::ClipboardFormats>& formats) {
    ObjectBuilder dt;
    dt.def("getData", 1, [formats](Value, std::span<const Value> a) {
        return ev::fromUtf8(formats->get(clipboardFormat(argAt(a, 0))));
    });
    dt.def("setData", 2, [](Value, std::span<const Value>) { return ev::undefined(); });
    dt.def("clearData", 1, [](Value, std::span<const Value>) { return ev::undefined(); });
    Value types = hostArrayOf(formats->byType.size(), [&formats](size_t i) { return ev::fromUtf8(formats->byType[i].first); });
    dt.set("types", types);
    Value files = hostArrayOf(0, [](size_t) { return ev::undefined(); });
    dt.set("files", files);
    Value items = hostArrayOf(formats->byType.size(), [&formats](size_t i) {
        ObjectBuilder item;
        item.set("kind", ev::fromUtf8("string"));
        item.set("type", ev::fromUtf8(formats->byType[i].first));
        item.def("getAsFile", 0, [](Value, std::span<const Value>) { return ev::null(); });
        item.def("getAsString", 1, [text = formats->byType[i].second](Value, std::span<const Value> a) {
            Value cb = argAt(a, 0);
            if (!ev::isFunction(cb)) return ev::undefined();
            auto held = std::make_shared<ev::Persistent>(cb);
            const uint32_t compId = currentCompartmentId();
            postHostTask([held, text, compId]() {
                CompartmentScope scope(compartmentById(compId));
                if (!scope.entered()) return;
                Value v = ev::fromUtf8(text);
                ev::CallResult r = ev::call(held->get(), ev::undefined(), std::span<const Value>(&v, 1));
                if (r.thrown) reportBronzeError("DataTransferItem.getAsString", r.value);
            });
            return ev::undefined();
        });
        return item.get();
    });
    dt.set("items", items);
    return ev::setPrototype(dt.get(), dataTransferHostClass().prototype());
}

}  // namespace

const HostClass& mouseEventHostClass() { return g_mouseEventClass; }
const HostClass& keyboardEventHostClass() { return g_keyboardEventClass; }
const HostClass& wheelEventHostClass() { return g_wheelEventClass; }
const HostClass& focusEventHostClass() { return g_focusEventClass; }
const HostClass& customEventHostClass() { return g_customEventClass; }

void installDomEventTypes() {
    // Bind to the constructor classes from js/events.js and brokit
    g_mouseEventClass.bind("MouseEvent");
    g_keyboardEventClass.bind("KeyboardEvent");
    g_wheelEventClass.bind("WheelEvent");
    g_focusEventClass.bind("FocusEvent");
    // bronze's builtin CustomEvent, always installed.
    g_customEventClass.bind("CustomEvent");
    bindEventClasses();
    installEventHooks();
}

int legacyKeyCodeFor(const std::string& code, const std::string& key) {
    if (key == "Enter") return 13;
    if (key == "Backspace") return 8;
    if (key == "Tab") return 9;
    if (key == "Escape") return 27;
    if (key == " " || key == "Space") return 32;
    if (key == "ArrowLeft") return 37;
    if (key == "ArrowUp") return 38;
    if (key == "ArrowRight") return 39;
    if (key == "ArrowDown") return 40;
    if (key == "Delete") return 46;
    if (key == "Home") return 36;
    if (key == "End") return 35;
    if (key == "PageUp") return 33;
    if (key == "PageDown") return 34;
    if (key == "Insert") return 45;
    if (key == "Shift") return 16;
    if (key == "Control") return 17;
    if (key == "Alt") return 18;
    if (key == "Meta") return code == "MetaRight" ? 93 : 91;
    if (code.size() == 7 && code.rfind("Numpad", 0) == 0) {
        char c = code[6];
        if (c >= '0' && c <= '9') return 96 + (c - '0');
    }
    if (key == "CapsLock") return 20;
    // Media and volume keys, as Chromium on Windows reports them (VK_*).
    if (key == "AudioVolumeMute") return 173;
    if (key == "AudioVolumeDown") return 174;
    if (key == "AudioVolumeUp") return 175;
    if (key == "MediaTrackNext") return 176;
    if (key == "MediaTrackPrevious") return 177;
    if (key == "MediaStop") return 178;
    if (key == "MediaPlayPause") return 179;
    if (key == "NumLock") return 144;
    if (key == "ScrollLock") return 145;
    // A Latin letter wherever the layout has it (AZERTY's A is KeyQ), else the
    // key's place.
    if (key.size() == 1 && std::isalpha(static_cast<unsigned char>(key[0])))
        return std::toupper(static_cast<unsigned char>(key[0]));
    if (code.size() == 4 && code.rfind("Key", 0) == 0) {
        char c = code[3];
        if (c >= 'A' && c <= 'Z') return c;
        if (c >= 'a' && c <= 'z') return c - 'a' + 'A';
    }
    if (code.size() == 6 && code.rfind("Digit", 0) == 0) {
        char c = code[5];
        if (c >= '0' && c <= '9') return c;
    }
    if (code.size() >= 2 && code[0] == 'F') {
        try {
            int n = std::stoi(code.substr(1));
            if (n >= 1 && n <= 24) return 111 + n;
        } catch (...) {}
    }
    if (key.size() == 1) {
        char c = key[0];
        if (c >= 'a' && c <= 'z') return c - 'a' + 'A';
        if (c >= 'A' && c <= 'Z') return c;
        if (c >= '0' && c <= '9') return c;
    }
    return 0;
}

void populateMouseEvent(ObjectBuilder& b, dom::Event& e) {
    if (auto* m = dynamic_cast<dom::MouseEvent*>(&e)) {
        b.set("clientX", ev::fromDouble(m->clientX()));
        b.set("clientY", ev::fromDouble(m->clientY()));
        b.set("x", ev::fromDouble(m->clientX()));
        b.set("y", ev::fromDouble(m->clientY()));
        b.set("pageX", ev::fromDouble(m->pageX()));
        b.set("pageY", ev::fromDouble(m->pageY()));
        b.set("screenX", ev::fromDouble(m->screenX()));
        b.set("screenY", ev::fromDouble(m->screenY()));
        b.set("offsetX", ev::fromDouble(m->offsetX()));
        b.set("offsetY", ev::fromDouble(m->offsetY()));
        b.set("movementX", ev::fromDouble(m->movementX()));
        b.set("movementY", ev::fromDouble(m->movementY()));
        b.set("button", ev::fromDouble(m->button()));
        b.set("buttons", ev::fromDouble(m->buttons()));
        b.set("which", ev::fromDouble(m->button() >= 0 ? m->button() + 1 : 0));
        b.set("detail", ev::fromDouble(m->detail()));
        b.set("ctrlKey", ev::fromBool(m->ctrlKey()));
        b.set("shiftKey", ev::fromBool(m->shiftKey()));
        b.set("altKey", ev::fromBool(m->altKey()));
        b.set("metaKey", ev::fromBool(m->metaKey()));
        // Pointer events ride on MouseEvent in this DOM (dom/event.h), and a
        // compiled handler duck-types them exactly as a JS one does.
        if (isPointerEventType(e.type())) {
            b.set("pointerId", ev::fromDouble(m->pointerId()));
            Value ptype = ev::fromUtf8(m->pointerType());
            b.set("pointerType", ptype);
            b.set("isPrimary", ev::fromBool(m->isPrimaryPointer()));
            b.set("width", ev::fromDouble(1.0));
            b.set("height", ev::fromDouble(1.0));
            double pressure = m->pressure();
            if (pressure < 0.0) pressure = m->buttons() != 0 ? 0.5 : 0.0;
            b.set("pressure", ev::fromDouble(pressure));
            b.set("tangentialPressure", ev::fromDouble(m->tangentialPressure()));
            b.set("tiltX", ev::fromDouble(m->tiltX()));
            b.set("tiltY", ev::fromDouble(m->tiltY()));
            b.set("twist", ev::fromDouble(m->twist()));
            if (!m->coalescedPoints().empty() || !m->predictedPoints().empty()) installPointerLists(b, *m);
        }
        if (auto* w = dynamic_cast<dom::WheelEvent*>(&e)) {
            b.set("deltaX", ev::fromDouble(w->deltaX()));
            b.set("deltaY", ev::fromDouble(w->deltaY()));
            b.set("deltaZ", ev::fromDouble(w->deltaZ()));
            b.set("deltaMode", ev::fromDouble(w->deltaMode()));
        }
    }
}

void populateKeyboardEvent(ObjectBuilder& b, dom::Event& e) {
    if (auto* k = dynamic_cast<dom::KeyboardEvent*>(&e)) {
        b.set("key", ev::fromUtf8(k->key()));
        b.set("code", ev::fromUtf8(k->code()));
        b.set("repeat", ev::fromBool(k->repeat()));
        b.set("isComposing", ev::fromBool(k->isComposing()));
        b.set("location", ev::fromDouble(k->location()));
        b.set("ctrlKey", ev::fromBool(k->ctrlKey()));
        b.set("shiftKey", ev::fromBool(k->shiftKey()));
        b.set("altKey", ev::fromBool(k->altKey()));
        b.set("metaKey", ev::fromBool(k->metaKey()));
        int kc = legacyKeyCodeFor(k->code(), k->key());
        b.set("keyCode", ev::fromDouble(kc));
        b.set("which", ev::fromDouble(kc));
        b.set("charCode", ev::fromDouble(0.0));
        // What js/events.js getModifierState() reads.
        if (k->otherModifiers())
            b.define("_otherModifiers", ev::fromDouble(k->otherModifiers()), {.writable = false, .enumerable = false});
    }
}

void populateInputAndFormEvents(ObjectBuilder& b, dom::Event& e) {
    if (auto* inp = dynamic_cast<dom::InputEvent*>(&e)) {
        if (inp->data().empty()) {
            b.set("data", ev::null());
        } else {
            b.set("data", ev::fromUtf8(inp->data()));
        }
        b.set("inputType", ev::fromUtf8(inp->inputType()));
        b.set("isComposing", ev::fromBool(inp->isComposing()));
        if (!inp->targetRanges().empty()) {
            // js/events.js makes the StaticRange of them when it is asked for.
            const dom::TargetRange& r = inp->targetRanges().front();
            ArrayBuilder points;
            points.push(hostNodeValue(r.start));
            points.push(ev::fromDouble(r.startOffset));
            points.push(hostNodeValue(r.end));
            points.push(ev::fromDouble(r.endOffset));
            b.define("_targetPoints", points.get(), {true, false, true});
        }
        if (inp->transfer()) {
            Value transfer = transferValue(inp->transfer());
            b.set("dataTransfer", transfer);
        } else {
            b.set("dataTransfer", ev::null());
        }
    }

    if (auto* comp = dynamic_cast<dom::CompositionEvent*>(&e)) {
        b.set("data", ev::fromUtf8(comp->data()));
    }
    if (auto* text = dynamic_cast<dom::TextEvent*>(&e)) b.set("data", ev::fromUtf8(text->data()));

    // SubmitEvent — which control triggered the submit.
    if (auto* sub = dynamic_cast<dom::SubmitEvent*>(&e)) {
        dom::Element* who = sub->submitter();
        Value v = who ? hostElementValue(who) : ev::null();
        b.set("submitter", v);
    }

    if (auto* tog = dynamic_cast<dom::ToggleEvent*>(&e)) {
        b.set("oldState", ev::fromUtf8(tog->oldState()));
        b.set("newState", ev::fromUtf8(tog->newState()));
        Value from = tog->relatedNode() ? hostNodeValue(tog->relatedNode()) : ev::null();
        b.set("source", from);
    }
    if (auto* cmd = dynamic_cast<dom::CommandEvent*>(&e)) {
        b.set("command", ev::fromUtf8(cmd->command()));
        Value from = cmd->relatedNode() ? hostNodeValue(cmd->relatedNode()) : ev::null();
        b.set("source", from);
    }
    if (auto* snap = dynamic_cast<dom::SnapEvent*>(&e)) {
        Value block = snap->snapTargetBlock() ? hostElementValue(snap->snapTargetBlock()) : ev::null();
        b.set("snapTargetBlock", block);
        Value across = snap->snapTargetInline() ? hostElementValue(snap->snapTargetInline()) : ev::null();
        b.set("snapTargetInline", across);
    }

    // CSS animation / transition events — what the event is about. The
    // engine fills these in; they never reached the page before.
    if (auto* an = dynamic_cast<dom::AnimationEvent*>(&e)) {
        b.set("animationName", ev::fromUtf8(an->animationName()));
        b.set("elapsedTime", ev::fromDouble(an->elapsedTime()));
        b.set("pseudoElement", ev::fromUtf8(an->pseudoElement()));
    }
    if (auto* tr = dynamic_cast<dom::TransitionEvent*>(&e)) {
        b.set("propertyName", ev::fromUtf8(tr->propertyName()));
        b.set("elapsedTime", ev::fromDouble(tr->elapsedTime()));
        b.set("pseudoElement", ev::fromUtf8(tr->pseudoElement()));
    }
}

void populateClipboardEvent(ObjectBuilder& b, dom::Event& e) {
    if (auto* clip = dynamic_cast<dom::ClipboardEvent*>(&e)) {
        // Shared with the event: what a copy or cut listener sets here goes
        // to the clipboard, in place of the selection, when it cancels the
        // event. A paste's data is read only.
        const std::shared_ptr<dom::ClipboardFormats> formats = clip->formats();
        const bool writable = e.type() != "paste";
        ObjectBuilder dt;
        dt.def("getData", 1, [formats](Value, std::span<const Value> a) {
            return ev::fromUtf8(formats->get(clipboardFormat(argAt(a, 0))));
        });
        dt.def("setData", 2, [formats, writable](Value, std::span<const Value> a) {
            if (a.size() < 2) return ev::throwTypeError("DataTransfer.setData: 2 arguments required");
            const ev::Persistent text(a[1]);
            const std::string format = clipboardFormat(a[0]);
            const std::string data = hostDomString(text.get());
            if (!writable) return ev::undefined();
            // The first one replaces the selection's text.
            if (!formats->written) formats->byType.clear();
            formats->written = true;
            formats->set(format, data);
            return ev::undefined();
        });
        dt.def("clearData", 1, [formats, writable](Value, std::span<const Value> a) {
            const std::string format = ev::isUndefined(argAt(a, 0)) ? std::string() : clipboardFormat(a[0]);
            if (!writable) return ev::undefined();
            formats->written = true;
            formats->clear(format);
            return ev::undefined();
        });
        std::vector<std::pair<std::string, std::string>> texts;
        for (const char* type : {"text/plain", "text/html"})
            if (std::string s = formats->get(type); !s.empty()) texts.emplace_back(type, std::move(s));
        // A pasted image is a file on the web: `files` holds an
        // "image.png" File, `items` a {kind: 'file'} entry whose getAsFile
        // gives it, and `types` says "Files" — what a paste handler written
        // for Chromium looks for.
        auto images = std::make_shared<std::vector<dom::ClipboardItem>>();
        for (const auto& it : clip->items())
            if (!it.bytes.empty() && it.mime.rfind("image/", 0) == 0) images->push_back(it);

        std::vector<std::string> typeList;
        for (const auto& t : texts) typeList.push_back(t.first);
        if (!images->empty()) typeList.push_back("Files");
        Value typesArr = hostArrayOf(typeList.size(), [&typeList](size_t i) {
            return ev::fromUtf8(typeList[i]);
        });
        dt.set("types", typesArr);

        Value filesArr = hostArrayOf(images->size(), [&images](size_t i) {
            return makeClipboardFile((*images)[i]);
        });
        dt.set("files", filesArr);
        const size_t textItems = texts.size();
        Value itemsArr = hostArrayOf(textItems + images->size(), [&](size_t i) -> Value {
            ObjectBuilder item;
            // Nothing pasted is a file on the disk.
            item.def("getAsFileSystemHandle", 0, [](Value, std::span<const Value>) {
                ev::Persistent p(ev::createPromise());
                ev::resolvePromise(p.get(), ev::null());
                return p.get();
            });
            if (i < textItems) {
                item.set("kind", ev::fromUtf8("string"));
                item.set("type", ev::fromUtf8(texts[i].first));
                item.def("getAsFile", 0, [](Value, std::span<const Value>) { return ev::null(); });
                item.def("getAsString", 1, [text = texts[i].second](Value, std::span<const Value> a) {
                    Value cb = argAt(a, 0);
                    if (!ev::isFunction(cb)) return ev::undefined();
                    auto held = std::make_shared<ev::Persistent>(cb);
                    const uint32_t compId = currentCompartmentId();
                    postHostTask([held, text, compId]() {
                        CompartmentScope scope(compartmentById(compId));
                        if (!scope.entered()) return;
                        ev::Persistent s(ev::fromUtf8(text));
                        Value v = s.get();
                        ev::CallResult r = ev::call(held->get(), ev::undefined(), std::span<const Value>(&v, 1));
                        if (r.thrown) reportBronzeError("DataTransferItem.getAsString", r.value);
                    });
                    return ev::undefined();
                });
                return item.get();
            }
            const size_t k = i - textItems;
            item.set("kind", ev::fromUtf8("file"));
            item.set("type", ev::fromUtf8((*images)[k].mime));
            item.def("getAsFile", 0, [images, k](Value, std::span<const Value>) {
                return makeClipboardFile((*images)[k]);
            });
            item.def("getAsString", 1, [](Value, std::span<const Value>) { return ev::undefined(); });
            return item.get();
        });
        dt.set("items", itemsArr);
        b.set("clipboardData", ev::setPrototype(dt.get(), dataTransferHostClass().prototype()));
    }
}

Value hostMakeEvent(const char* className, const char* type, Value init) {
    ev::Persistent initP(init);
    ev::GlobalValue cls = ev::globalValue(className);
    if (!cls.found || !ev::isFunction(cls.value)) {
        LOG_ERROR("[bronze:event] %s is not installed", className);
        return ev::undefined();
    }
    ev::Persistent ctor(cls.value);
    ev::Persistent typeV(ev::fromUtf8(type));
    Value args[2] = {typeV.get(), initP.get()};
    ev::CallResult made = ev::construct(ctor.get(), std::span<const Value>(args, 2));
    if (made.thrown) {
        reportBronzeError(className, made.value);
        return ev::undefined();
    }
    return made.value;
}

}  // namespace bro::bronze_host
