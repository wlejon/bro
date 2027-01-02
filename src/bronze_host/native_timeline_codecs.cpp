// Live subsystem binary codecs & structural diff builders for bro.timeline:
// Box3D dynamics, SceneGraph hierarchies, bro.table columnar stores, and JS/TypedArray state.

#include "bronze_host/native_timeline_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace bro::bronze_host::timeline_detail {

namespace {

struct DynBodySnap {
    uint32_t id = 0;
    uint8_t exists = 0;
    uint8_t awake = 0;
    double px = 0, py = 0, pz = 0;
    float qx = 0, qy = 0, qz = 0, qw = 1;
    float vx = 0, vy = 0, vz = 0;
    float wx = 0, wy = 0, wz = 0;
};

struct SceneNodeSnap {
    uint32_t id = 0;
    uint8_t type = 0;
    uint8_t visible = 1;
    std::string name;
    float pos[3] = {};
    float rot[3] = {};
    float scale[3] = {1, 1, 1};
    uint8_t extraKind = 0;
    float extra[8] = {};
};

Value callJsonStringify(Value val, bool& threw, Value& exc) {
    threw = false;
    auto gJson = ev::globalValue("JSON");
    if (!gJson.found || !ev::isObject(gJson.value)) return ev::undefined();
    Value fn = ev::getProperty(gJson.value, "stringify");
    Value argv[1] = {val};
    auto r = ev::call(fn, gJson.value, std::span<const Value>(argv, 1));
    if (r.thrown) { threw = true; exc = r.value; return ev::undefined(); }
    return r.value;
}

Value callJsonParse(const std::string& jsonStr, bool& threw, Value& exc) {
    threw = false;
    auto gJson = ev::globalValue("JSON");
    if (!gJson.found || !ev::isObject(gJson.value)) return ev::undefined();
    Value fn = ev::getProperty(gJson.value, "parse");
    ev::Persistent arg(ev::fromUtf8(jsonStr));
    Value argv[1] = {arg.get()};
    auto r = ev::call(fn, gJson.value, std::span<const Value>(argv, 1));
    if (r.thrown) { threw = true; exc = r.value; return ev::undefined(); }
    return r.value;
}

bool encodeDynamics(const TrackRecord& tr, std::vector<uint8_t>& out, std::string& err) {
    bro::dynamics::World* w = dynamics_detail::worldOf(tr.worldId);
    if (!w) { err = "timeline track '" + tr.name + "': dynamics world destroyed"; return false; }
    BinWriter bw;
    bw.bytes("BDYN", 4);
    bw.u32(tr.fullWorldSnapshot ? 2u : 1u);
    bw.u32(static_cast<uint32_t>(tr.bodyIds.size()));
    for (uint32_t bid : tr.bodyIds) {
        bw.u32(bid);
        const bool exists = w->hasBody(bid);
        bw.u8(exists ? 1 : 0);
        if (!exists) {
            bw.u8(0); bw.u16(0);
            for (int i = 0; i < 3; ++i) bw.f64(0.0);
            for (int i = 0; i < 10; ++i) bw.f32(0.0f);
            continue;
        }
        bw.u8(w->isAwake(bid) ? 1 : 0);
        bw.u16(0);
        bro::dynamics::PoseD pd = w->poseD(bid);
        float lv[3] = {0, 0, 0}, av[3] = {0, 0, 0};
        w->velocity(bid, lv, av);
        bw.f64(pd.p[0]); bw.f64(pd.p[1]); bw.f64(pd.p[2]);
        bw.f32(pd.q[0]); bw.f32(pd.q[1]); bw.f32(pd.q[2]); bw.f32(pd.q[3]);
        bw.f32(lv[0]); bw.f32(lv[1]); bw.f32(lv[2]);
        bw.f32(av[0]); bw.f32(av[1]); bw.f32(av[2]);
    }
    if (tr.fullWorldSnapshot) {
        std::vector<uint8_t> snap;
        if (!w->takeWorldSnapshot(snap)) {
            err = "timeline track '" + tr.name + "': failed to capture Box3D world snapshot";
            return false;
        }
        bw.u32(static_cast<uint32_t>(snap.size()));
        if (!snap.empty()) bw.bytes(snap.data(), snap.size());
    }
    out = std::move(bw.buf);
    return true;
}

bool decodeDynamics(const std::vector<uint8_t>& bytes, std::vector<DynBodySnap>& snaps,
                    const uint8_t** worldSnapPtr = nullptr, size_t* worldSnapSize = nullptr) {
    if (worldSnapPtr) *worldSnapPtr = nullptr;
    if (worldSnapSize) *worldSnapSize = 0;
    BinReader br{bytes.data(), bytes.size(), 0};
    char magic[4] = {};
    uint32_t ver = 0, count = 0;
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BDYN", 4) != 0) return false;
    if (!br.u32(ver) || (ver != 1 && ver != 2) || !br.u32(count)) return false;
    snaps.clear();
    snaps.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        DynBodySnap s{};
        uint16_t pad = 0;
        if (!br.u32(s.id) || !br.u8(s.exists) || !br.u8(s.awake) || !br.u16(pad)) return false;
        if (!br.f64(s.px) || !br.f64(s.py) || !br.f64(s.pz)) return false;
        if (!br.f32(s.qx) || !br.f32(s.qy) || !br.f32(s.qz) || !br.f32(s.qw)) return false;
        if (!br.f32(s.vx) || !br.f32(s.vy) || !br.f32(s.vz)) return false;
        if (!br.f32(s.wx) || !br.f32(s.wy) || !br.f32(s.wz)) return false;
        snaps.push_back(s);
    }
    if (ver == 2) {
        uint32_t snapLen = 0;
        if (!br.u32(snapLen) || !br.avail(snapLen)) return false;
        if (worldSnapPtr) *worldSnapPtr = bytes.data() + br.pos;
        if (worldSnapSize) *worldSnapSize = snapLen;
        br.pos += snapLen;
    }
    return true;
}

bool restoreDynamics(const TrackRecord& tr, const std::vector<uint8_t>& bytes, std::string& err) {
    bro::dynamics::World* w = dynamics_detail::worldOf(tr.worldId);
    if (!w) { err = "timeline track '" + tr.name + "': dynamics world destroyed"; return false; }
    std::vector<DynBodySnap> snaps;
    const uint8_t* worldSnapPtr = nullptr;
    size_t worldSnapSize = 0;
    if (!decodeDynamics(bytes, snaps, &worldSnapPtr, &worldSnapSize)) {
        err = "timeline track '" + tr.name + "': corrupt dynamics blob";
        return false;
    }
    if (worldSnapPtr && worldSnapSize > 0) {
        if (!w->restoreWorldSnapshot(worldSnapPtr, worldSnapSize)) {
            err = "timeline track '" + tr.name + "': failed to restore Box3D world snapshot";
            return false;
        }
        return true;
    }
    for (const auto& s : snaps) {
        if (!s.exists || !w->hasBody(s.id)) continue;
        bro::dynamics::PoseD pd{};
        pd.p[0] = s.px; pd.p[1] = s.py; pd.p[2] = s.pz;
        pd.q[0] = s.qx; pd.q[1] = s.qy; pd.q[2] = s.qz; pd.q[3] = s.qw;
        w->setPoseD(s.id, pd);
        float lv[3] = {s.vx, s.vy, s.vz};
        float av[3] = {s.wx, s.wy, s.wz};
        w->setVelocity(s.id, lv, av);
        if (s.awake) w->wake(s.id);
    }
    return true;
}

void collectSubtreeNodes(scene::SceneNode* n, std::vector<scene::SceneNode*>& out) {
    if (!n) return;
    out.push_back(n);
    for (auto* ch : n->children()) collectSubtreeNodes(ch, out);
}

bool encodeScene(const TrackRecord& tr, std::vector<uint8_t>& out, std::string& err) {
    auto tok = tr.sceneToken.lock();
    if (!tok || !tok->graph) { err = "timeline track '" + tr.name + "': SceneGraph destroyed"; return false; }
    scene::SceneGraph* g = tok->graph;
    std::vector<scene::SceneNode*> nodes;
    if (tr.sceneNodeIds.empty()) {
        collectSubtreeNodes(g->root(), nodes);
    } else {
        for (uint32_t nid : tr.sceneNodeIds) {
            if (auto* n = g->resolveNode(nid)) nodes.push_back(n);
        }
    }
    BinWriter bw;
    bw.bytes("BSCN", 4);
    bw.u32(1);
    bw.u32(static_cast<uint32_t>(nodes.size()));
    for (scene::SceneNode* n : nodes) {
        bw.u32(n->id());
        bw.u8(static_cast<uint8_t>(n->type()));
        bw.u8(n->visible() ? 1 : 0);
        bw.str32(n->name());
        const auto& p = n->position();
        const auto& r = n->rotationEuler();
        const auto& s = n->scale();
        bw.f32(p.x); bw.f32(p.y); bw.f32(p.z);
        bw.f32(r.x); bw.f32(r.y); bw.f32(r.z);
        bw.f32(s.x); bw.f32(s.y); bw.f32(s.z);
        if (n->type() == scene::SceneNode::Type::Mesh) {
            auto* m = static_cast<scene::MeshNode*>(n);
            bw.u8(1);
            bw.f32(m->color()[0]); bw.f32(m->color()[1]); bw.f32(m->color()[2]); bw.f32(m->color()[3]);
            bw.f32(m->roughness()); bw.f32(m->metallic()); bw.f32(m->emissive()); bw.f32(0.0f);
        } else if (n->type() == scene::SceneNode::Type::Light) {
            auto* l = static_cast<scene::LightNode*>(n);
            bw.u8(2);
            bw.f32(l->color().x); bw.f32(l->color().y); bw.f32(l->color().z);
            bw.f32(l->direction().x); bw.f32(l->direction().y); bw.f32(l->direction().z);
            bw.f32(l->intensity()); bw.f32(0.0f);
        } else if (n->type() == scene::SceneNode::Type::Camera) {
            auto* c = static_cast<scene::CameraNode*>(n);
            bw.u8(3);
            bw.f32(c->fovRadians()); bw.f32(c->nearZ()); bw.f32(c->farZ());
            bw.f32(c->perspective() ? 1.0f : 0.0f);
            bw.f32(c->orthoHeight()); bw.f32(c->aspect()); bw.f32(0.0f); bw.f32(0.0f);
        } else {
            bw.u8(0);
            for (int i = 0; i < 8; ++i) bw.f32(0.0f);
        }
    }
    out = std::move(bw.buf);
    return true;
}

bool decodeScene(const std::vector<uint8_t>& bytes, std::vector<SceneNodeSnap>& snaps) {
    BinReader br{bytes.data(), bytes.size(), 0};
    char magic[4] = {};
    uint32_t ver = 0, count = 0;
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BSCN", 4) != 0) return false;
    if (!br.u32(ver) || ver != 1 || !br.u32(count)) return false;
    snaps.clear();
    snaps.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        SceneNodeSnap s{};
        if (!br.u32(s.id) || !br.u8(s.type) || !br.u8(s.visible) || !br.str32(s.name)) return false;
        for (int k = 0; k < 3; ++k) if (!br.f32(s.pos[k])) return false;
        for (int k = 0; k < 3; ++k) if (!br.f32(s.rot[k])) return false;
        for (int k = 0; k < 3; ++k) if (!br.f32(s.scale[k])) return false;
        if (!br.u8(s.extraKind)) return false;
        for (int k = 0; k < 8; ++k) if (!br.f32(s.extra[k])) return false;
        snaps.push_back(std::move(s));
    }
    return true;
}

bool restoreScene(const TrackRecord& tr, const std::vector<uint8_t>& bytes, std::string& err) {
    auto tok = tr.sceneToken.lock();
    if (!tok || !tok->graph) { err = "timeline track '" + tr.name + "': SceneGraph destroyed"; return false; }
    scene::SceneGraph* g = tok->graph;
    std::vector<SceneNodeSnap> snaps;
    if (!decodeScene(bytes, snaps)) { err = "timeline track '" + tr.name + "': corrupt scene blob"; return false; }
    for (const auto& s : snaps) {
        scene::SceneNode* n = g->resolveNode(s.id);
        if (!n && !s.name.empty()) n = g->findByName(s.name);
        if (!n) continue;
        n->setVisible(s.visible != 0);
        n->setPosition(s.pos[0], s.pos[1], s.pos[2]);
        n->setRotationEuler(s.rot[0], s.rot[1], s.rot[2]);
        n->setScale(s.scale[0], s.scale[1], s.scale[2]);
        if (s.extraKind == 1 && n->type() == scene::SceneNode::Type::Mesh) {
            auto* m = static_cast<scene::MeshNode*>(n);
            m->setColor(s.extra[0], s.extra[1], s.extra[2], s.extra[3]);
            m->setRoughness(s.extra[4]); m->setMetallic(s.extra[5]); m->setEmissive(s.extra[6]);
        } else if (s.extraKind == 2 && n->type() == scene::SceneNode::Type::Light) {
            auto* l = static_cast<scene::LightNode*>(n);
            l->setColor(s.extra[0], s.extra[1], s.extra[2]);
            l->setDirection({s.extra[3], s.extra[4], s.extra[5]});
            l->setIntensity(s.extra[6]);
        } else if (s.extraKind == 3 && n->type() == scene::SceneNode::Type::Camera) {
            auto* c = static_cast<scene::CameraNode*>(n);
            c->setFovRadians(s.extra[0]); c->setNearZ(s.extra[1]); c->setFarZ(s.extra[2]);
            c->setPerspective(s.extra[3] > 0.5f); c->setOrthoHeight(s.extra[4]); c->setAspect(s.extra[5]);
        }
    }
    return true;
}

bool encodeTable(const TrackRecord& tr, std::vector<uint8_t>& out, bool& threw, Value& exc, std::string& err) {
    threw = false;
    Value tbl = tr.tableJs->get();
    Value fn = ev::getProperty(tbl, "toBytes");
    auto r = ev::call(fn, tbl, {});
    if (r.thrown) { threw = true; exc = r.value; return false; }
    auto ta = ev::typedArrayInfo(r.value);
    if (!ta) { err = "timeline track '" + tr.name + "': table.toBytes() did not return Uint8Array"; return false; }
    out.assign(ta.data, ta.data + ta.byteLength);
    return true;
}

bool restoreTable(const TrackRecord& tr, const std::vector<uint8_t>& bytes, bool& threw, Value& exc, std::string& err) {
    threw = false;
    auto gBro = ev::globalValue("bro");
    if (!gBro.found || !ev::isObject(gBro.value)) {
        err = "timeline track '" + tr.name + "': bro.table unavailable";
        return false;
    }
    Value tableNs = ev::getProperty(gBro.value, "table");
    Value fromBytesFn = ev::getProperty(tableNs, "fromBytes");
    ev::Persistent buf(makeUint8Array(bytes));
    Value arg1[1] = {buf.get()};
    auto rFrom = ev::call(fromBytesFn, tableNs, std::span<const Value>(arg1, 1));
    if (rFrom.thrown) { threw = true; exc = rFrom.value; return false; }
    ev::Persistent tmpTbl(rFrom.value);

    Value qFn = ev::getProperty(tmpTbl.get(), "query");
    auto rQ = ev::call(qFn, tmpTbl.get(), {});
    if (rQ.thrown) { threw = true; exc = rQ.value; return false; }
    ev::Persistent qObj(rQ.value);
    Value toArrFn = ev::getProperty(qObj.get(), "toArray");
    auto rRows = ev::call(toArrFn, qObj.get(), {});
    if (rRows.thrown) { threw = true; exc = rRows.value; return false; }
    ev::Persistent rows(rRows.value);

    Value liveTbl = tr.tableJs->get();
    Value clrFn = ev::getProperty(liveTbl, "clear");
    auto rClr = ev::call(clrFn, liveTbl, {});
    if (rClr.thrown) { threw = true; exc = rClr.value; return false; }

    if (jsArrayLen(rows.get()) > 0) {
        Value insFn = ev::getProperty(liveTbl, "insertMany");
        Value insArg[1] = {rows.get()};
        auto rIns = ev::call(insFn, liveTbl, std::span<const Value>(insArg, 1));
        if (rIns.thrown) { threw = true; exc = rIns.value; return false; }
    }
    return true;
}

bool encodeState(const TrackRecord& tr, std::vector<uint8_t>& out, bool& threw, Value& exc, std::string& err) {
    threw = false;
    auto r = ev::call(tr.getterFn->get(), ev::undefined(), {});
    if (r.thrown) { threw = true; exc = r.value; return false; }
    ev::Persistent val(r.value);
    BinWriter bw;
    bw.bytes("BSTA", 4);
    if (ev::isUndefined(val.get())) {
        bw.u8(0);
    } else if (auto ta = ev::typedArrayInfo(val.get())) {
        bw.u8(2);
        bw.u8(static_cast<uint8_t>(ta.elementKind));
        bw.u32(static_cast<uint32_t>(ta.elementCount));
        bw.u32(static_cast<uint32_t>(ta.byteLength));
        bw.bytes(ta.data, ta.byteLength);
    } else {
        Value jsStr = callJsonStringify(val.get(), threw, exc);
        if (threw) return false;
        if (!ev::isString(jsStr)) {
            err = "timeline track '" + tr.name + "': state value is not JSON-serializable";
            return false;
        }
        bw.u8(1);
        bw.str32(ev::toUtf8(jsStr));
    }
    out = std::move(bw.buf);
    return true;
}

bool restoreState(const TrackRecord& tr, const std::vector<uint8_t>& bytes, bool& threw, Value& exc, std::string& err) {
    threw = false;
    BinReader br{bytes.data(), bytes.size(), 0};
    char magic[4] = {};
    uint8_t tag = 0;
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BSTA", 4) != 0 || !br.u8(tag)) {
        err = "timeline track '" + tr.name + "': corrupt state blob";
        return false;
    }
    ev::Persistent restored(ev::undefined());
    if (tag == 0) {
        restored.set(ev::undefined());
    } else if (tag == 1) {
        std::string s;
        if (!br.str32(s)) { err = "timeline track '" + tr.name + "': truncated JSON state"; return false; }
        Value parsed = callJsonParse(s, threw, exc);
        if (threw) return false;
        restored.set(parsed);
    } else if (tag == 2) {
        uint8_t kind = 0;
        uint32_t elemCount = 0, byteLen = 0;
        if (!br.u8(kind) || !br.u32(elemCount) || !br.u32(byteLen) || !br.avail(byteLen)) {
            err = "timeline track '" + tr.name + "': truncated TypedArray state";
            return false;
        }
        Value ta = ev::createTypedArray(static_cast<bronze::ElementKind>(kind), elemCount);
        if (auto info = ev::typedArrayInfo(ta); info && byteLen > 0) {
            std::memcpy(info.data, br.data + br.pos, std::min<size_t>(info.byteLength, byteLen));
        }
        restored.set(ta);
    } else {
        err = "timeline track '" + tr.name + "': unknown state tag";
        return false;
    }
    Value arg[1] = {restored.get()};
    auto r = ev::call(tr.setterFn->get(), ev::undefined(), std::span<const Value>(arg, 1));
    if (r.thrown) { threw = true; exc = r.value; return false; }
    return true;
}

// ---------------------------------------------------------------------------
// DOM subtree + form-control live state codec
// ---------------------------------------------------------------------------

struct DomFormSnap {
    std::string value;
    uint8_t hasChecked = 0;
    uint8_t checked = 0;
    int32_t selectedIndex = -1;
};

bool encodeDom(const TrackRecord& tr, std::vector<uint8_t>& out, bool& threw, Value& exc, std::string& err) {
    threw = false;
    ev::Persistent root(tr.domRootJs->get());
    Value htmlV = ev::getProperty(root.get(), "innerHTML");
    std::string html = ev::isString(htmlV) ? ev::toUtf8(htmlV) : "";
    Value styleObj = ev::getProperty(root.get(), "style");
    std::string cssText;
    if (ev::isObject(styleObj)) {
        Value ct = ev::getProperty(styleObj, "cssText");
        if (ev::isString(ct)) cssText = ev::toUtf8(ct);
    }

    Value qsaFn = ev::getProperty(root.get(), "querySelectorAll");
    std::vector<DomFormSnap> forms;
    if (ev::isFunction(qsaFn)) {
        ev::Persistent sel(ev::fromUtf8("input,textarea,select"));
        Value argv[1] = {sel.get()};
        auto r = ev::call(qsaFn, root.get(), std::span<const Value>(argv, 1));
        if (r.thrown) { threw = true; exc = r.value; return false; }
        ev::Persistent list(r.value);
        const uint32_t n = jsArrayLen(list.get());
        forms.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            ev::Persistent el(ev::getElement(list.get(), i));
            DomFormSnap fs{};
            Value vv = ev::getProperty(el.get(), "value");
            if (ev::isString(vv)) fs.value = ev::toUtf8(vv);
            Value cv = ev::getProperty(el.get(), "checked");
            if (ev::isBool(cv)) { fs.hasChecked = 1; fs.checked = ev::toBool(cv) ? 1 : 0; }
            Value sv = ev::getProperty(el.get(), "selectedIndex");
            if (ev::isNumber(sv)) fs.selectedIndex = static_cast<int32_t>(ev::toDouble(sv));
            forms.push_back(std::move(fs));
        }
    }

    BinWriter bw;
    bw.bytes("BDOM", 4);
    bw.u32(1);
    bw.str32(html);
    bw.str32(cssText);
    bw.u32(static_cast<uint32_t>(forms.size()));
    for (const auto& f : forms) {
        bw.str32(f.value);
        bw.u8(f.hasChecked);
        bw.u8(f.checked);
        bw.u32(static_cast<uint32_t>(f.selectedIndex));
    }
    out = std::move(bw.buf);
    return true;
}

bool decodeDom(const std::vector<uint8_t>& bytes, std::string& html, std::string& cssText,
               std::vector<DomFormSnap>& forms) {
    BinReader br{bytes.data(), bytes.size(), 0};
    char magic[4] = {};
    uint32_t ver = 0, count = 0;
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BDOM", 4) != 0) return false;
    if (!br.u32(ver) || ver != 1 || !br.str32(html) || !br.str32(cssText) || !br.u32(count)) return false;
    forms.clear();
    forms.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        DomFormSnap f{};
        uint32_t si = 0;
        if (!br.str32(f.value) || !br.u8(f.hasChecked) || !br.u8(f.checked) || !br.u32(si)) return false;
        f.selectedIndex = static_cast<int32_t>(si);
        forms.push_back(std::move(f));
    }
    return true;
}

bool jsReflectSet(Value target, const char* key, Value val, bool& threw, Value& exc) {
    threw = false;
    ev::Persistent tRoot(target);
    ev::Persistent vRoot(val);
    ev::Persistent kRoot(ev::fromUtf8(key));
    Value refl = ev::getProperty(ev::getRealmGlobal(), "Reflect");
    Value setFn = ev::isObject(refl) ? ev::getProperty(refl, "set") : ev::undefined();
    if (!ev::isFunction(setFn)) return false;
    Value argv[3] = {tRoot.get(), kRoot.get(), vRoot.get()};
    auto r = ev::call(setFn, refl, std::span<const Value>(argv, 3));
    if (r.thrown) { threw = true; exc = r.value; return false; }
    return true;
}

bool restoreDom(const TrackRecord& tr, const std::vector<uint8_t>& bytes, bool& threw, Value& exc, std::string& err) {
    threw = false;
    std::string html, cssText;
    std::vector<DomFormSnap> forms;
    if (!decodeDom(bytes, html, cssText, forms)) {
        err = "timeline track '" + tr.name + "': corrupt DOM blob";
        return false;
    }
    ev::Persistent root(tr.domRootJs->get());
    Value curHtmlV = ev::getProperty(root.get(), "innerHTML");
    std::string curHtml = ev::isString(curHtmlV) ? ev::toUtf8(curHtmlV) : "";
    if (curHtml != html) {
        if (!jsReflectSet(root.get(), "innerHTML", ev::fromUtf8(html), threw, exc)) return false;
    }
    Value styleObj = ev::getProperty(root.get(), "style");
    if (ev::isObject(styleObj)) {
        if (!jsReflectSet(styleObj, "cssText", ev::fromUtf8(cssText), threw, exc)) return false;
    }
    Value qsaFn = ev::getProperty(root.get(), "querySelectorAll");
    if (ev::isFunction(qsaFn) && !forms.empty()) {
        ev::Persistent sel(ev::fromUtf8("input,textarea,select"));
        Value argv[1] = {sel.get()};
        auto r = ev::call(qsaFn, root.get(), std::span<const Value>(argv, 1));
        if (r.thrown) { threw = true; exc = r.value; return false; }
        ev::Persistent list(r.value);
        const uint32_t n = std::min<uint32_t>(jsArrayLen(list.get()), static_cast<uint32_t>(forms.size()));
        for (uint32_t i = 0; i < n; ++i) {
            ev::Persistent el(ev::getElement(list.get(), i));
            if (!jsReflectSet(el.get(), "value", ev::fromUtf8(forms[i].value), threw, exc)) return false;
            if (forms[i].hasChecked) {
                if (!jsReflectSet(el.get(), "checked", ev::fromBool(forms[i].checked != 0), threw, exc)) return false;
            }
            if (forms[i].selectedIndex >= 0) {
                if (!jsReflectSet(el.get(), "selectedIndex", ev::fromDouble(static_cast<double>(forms[i].selectedIndex)), threw, exc)) return false;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Dynamic entity lifecycle codec (spawn / destroy / restore)
// ---------------------------------------------------------------------------

bool encodeEntities(const TrackRecord& tr, std::vector<uint8_t>& out, bool& threw, Value& exc, std::string& err) {
    threw = false;
    ev::Persistent hooks(tr.entHooksJs->get());
    Value listFn = ev::getProperty(hooks.get(), "list");
    Value serFn = ev::getProperty(hooks.get(), "serialize");
    auto rList = ev::call(listFn, hooks.get(), {});
    if (rList.thrown) { threw = true; exc = rList.value; return false; }
    ev::Persistent idsArr(rList.value);
    const uint32_t n = jsArrayLen(idsArr.get());

    std::map<std::string, std::string> snapped;
    for (uint32_t i = 0; i < n; ++i) {
        ev::Persistent idV(ev::getElement(idsArr.get(), i));
        std::string idKey = ev::isString(idV.get()) ? ev::toUtf8(idV.get())
                          : (ev::isNumber(idV.get()) ? std::to_string(static_cast<int64_t>(ev::toDouble(idV.get()))) : "");
        if (idKey.empty()) { err = "timeline track '" + tr.name + "': entity id must be string or number"; return false; }
        Value arg[1] = {idV.get()};
        auto rSer = ev::call(serFn, hooks.get(), std::span<const Value>(arg, 1));
        if (rSer.thrown) { threw = true; exc = rSer.value; return false; }
        Value jsStr = callJsonStringify(rSer.value, threw, exc);
        if (threw) return false;
        snapped[idKey] = ev::isString(jsStr) ? ev::toUtf8(jsStr) : "null";
    }

    BinWriter bw;
    bw.bytes("BENT", 4);
    bw.u32(1);
    bw.u32(static_cast<uint32_t>(snapped.size()));
    for (const auto& [k, v] : snapped) {
        bw.str32(k);
        bw.str32(v);
    }
    out = std::move(bw.buf);
    return true;
}

bool decodeEntities(const std::vector<uint8_t>& bytes, std::map<std::string, std::string>& out) {
    BinReader br{bytes.data(), bytes.size(), 0};
    char magic[4] = {};
    uint32_t ver = 0, count = 0;
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BENT", 4) != 0) return false;
    if (!br.u32(ver) || ver != 1 || !br.u32(count)) return false;
    out.clear();
    for (uint32_t i = 0; i < count; ++i) {
        std::string k, v;
        if (!br.str32(k) || !br.str32(v)) return false;
        out.emplace(std::move(k), std::move(v));
    }
    return true;
}

bool restoreEntities(const TrackRecord& tr, const std::vector<uint8_t>& bytes, bool& threw, Value& exc, std::string& err) {
    threw = false;
    std::map<std::string, std::string> target;
    if (!decodeEntities(bytes, target)) { err = "timeline track '" + tr.name + "': corrupt entities blob"; return false; }

    ev::Persistent hooks(tr.entHooksJs->get());
    ev::Persistent listFn(ev::getProperty(hooks.get(), "list"));
    ev::Persistent destroyFn(ev::getProperty(hooks.get(), "destroy"));
    ev::Persistent spawnFn(ev::getProperty(hooks.get(), "spawn"));
    ev::Persistent restoreFn(ev::getProperty(hooks.get(), "restore"));

    auto rList = ev::call(listFn.get(), hooks.get(), {});
    if (rList.thrown) { threw = true; exc = rList.value; return false; }
    ev::Persistent curArr(rList.value);
    const uint32_t curN = jsArrayLen(curArr.get());
    std::map<std::string, size_t> liveMap;
    std::vector<ev::Persistent> liveRoots;
    liveRoots.reserve(curN);
    for (uint32_t i = 0; i < curN; ++i) {
        liveRoots.emplace_back(ev::getElement(curArr.get(), i));
        Value v = liveRoots.back().get();
        std::string k = ev::isString(v) ? ev::toUtf8(v) : std::to_string(static_cast<int64_t>(ev::toDouble(v)));
        liveMap[k] = liveRoots.size() - 1;
    }

    // 1. Destroy entities not present in target snapshot
    for (const auto& [k, rootIdx] : liveMap) {
        if (!target.count(k)) {
            Value arg[1] = {liveRoots[rootIdx].get()};
            auto r = ev::call(destroyFn.get(), hooks.get(), std::span<const Value>(arg, 1));
            if (r.thrown) { threw = true; exc = r.value; return false; }
        }
    }
    // 2. Spawn missing entities & restore surviving ones
    for (const auto& [k, jsonState] : target) {
        Value parsed = callJsonParse(jsonState, threw, exc);
        if (threw) return false;
        ev::Persistent stRoot(parsed);
        ev::Persistent keyVal(ev::fromUtf8(k));
        auto it = liveMap.find(k);
        if (it == liveMap.end()) {
            Value argv[2] = {keyVal.get(), stRoot.get()};
            auto r = ev::call(spawnFn.get(), hooks.get(), std::span<const Value>(argv, 2));
            if (r.thrown) { threw = true; exc = r.value; return false; }
        } else if (ev::isFunction(restoreFn.get())) {
            Value argv[2] = {liveRoots[it->second].get(), stRoot.get()};
            auto r = ev::call(restoreFn.get(), hooks.get(), std::span<const Value>(argv, 2));
            if (r.thrown) { threw = true; exc = r.value; return false; }
        }
    }
    return true;
}

}  // namespace

Value makeUint8Array(const std::vector<uint8_t>& bytes) {
    Value ta = ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(bytes.size()));
    if (!bytes.empty()) {
        if (auto info = ev::typedArrayInfo(ta)) {
            std::memcpy(info.data, bytes.data(), std::min<size_t>(info.byteLength, bytes.size()));
        }
    }
    return ta;
}

bool encodeTrack(const TrackRecord& tr, std::vector<uint8_t>& out, bool& threw, Value& exc, std::string& err) {
    threw = false;
    switch (tr.kind) {
        case TrackKind::Dynamics: return encodeDynamics(tr, out, err);
        case TrackKind::Scene:    return encodeScene(tr, out, err);
        case TrackKind::Table:    return encodeTable(tr, out, threw, exc, err);
        case TrackKind::State:    return encodeState(tr, out, threw, exc, err);
        case TrackKind::Dom:      return encodeDom(tr, out, threw, exc, err);
        case TrackKind::Entities: return encodeEntities(tr, out, threw, exc, err);
    }
    return false;
}

bool restoreTrack(const TrackRecord& tr, const std::vector<uint8_t>& bytes, bool& threw, Value& exc, std::string& err) {
    threw = false;
    switch (tr.kind) {
        case TrackKind::Dynamics: return restoreDynamics(tr, bytes, err);
        case TrackKind::Scene:    return restoreScene(tr, bytes, err);
        case TrackKind::Table:    return restoreTable(tr, bytes, threw, exc, err);
        case TrackKind::State:    return restoreState(tr, bytes, threw, exc, err);
        case TrackKind::Dom:      return restoreDom(tr, bytes, threw, exc, err);
        case TrackKind::Entities: return restoreEntities(tr, bytes, threw, exc, err);
    }
    return false;
}

void populateTrackDiff(const std::string& kind, const std::vector<uint8_t>& bytesA,
                       const std::vector<uint8_t>& bytesB, ObjectBuilder& entry) {
    if (kind == "dynamics") {
        std::vector<DynBodySnap> sA, sB;
        const uint8_t *worldA = nullptr, *worldB = nullptr;
        size_t sizeA = 0, sizeB = 0;
        if (!decodeDynamics(bytesA, sA, &worldA, &sizeA) || !decodeDynamics(bytesB, sB, &worldB, &sizeB)) return;
        // Everything the world holds that differs, by name: what tells two peers' worlds apart
        // when no pose does.
        constexpr size_t kMaxNames = 64;
        bro::dynamics::World::SnapshotDiff world;
        if (worldA && worldB &&
            !bro::dynamics::World::diffWorldSnapshots(worldA, sizeA, worldB, sizeB, kMaxNames, world)) {
            entry.set("changedRecords", ev::null());  // they could not be listed
        } else if (worldA && worldB) {
            ev::Persistent names(ev::makeArray(0));
            uint32_t n = 0;
            for (const auto& name : world.names)
                names.set(ev::setElement(names.get(), n++, ev::fromUtf8(name)));
            entry.set("changedRecords", names.get());
            entry.set("changedRecordCount", ev::fromDouble(static_cast<double>(world.count)));
        }
        std::unordered_map<uint32_t, DynBodySnap> mapA;
        for (const auto& x : sA) mapA[x.id] = x;
        ev::Persistent bodiesArr(ev::makeArray(0));
        uint32_t idx = 0;
        for (const auto& y : sB) {
            auto f = mapA.find(y.id);
            if (f == mapA.end()) continue;
            const auto& x = f->second;
            double posDist = std::hypot(y.px - x.px, y.py - x.py, y.pz - x.pz);
            double velDist = std::hypot(y.vx - x.vx, y.vy - x.vy, y.vz - x.vz);
            double qdot = std::abs(x.qx * y.qx + x.qy * y.qy + x.qz * y.qz + x.qw * y.qw);
            double rotDiff = 1.0 - std::min(1.0, qdot);
            if (posDist > 1e-7 || velDist > 1e-7 || rotDiff > 1e-7) {
                ObjectBuilder bObj;
                bObj.set("bodyId", ev::fromDouble(static_cast<double>(dynamics_detail::namedId(y.id))));
                bObj.set("posDist", ev::fromDouble(posDist));
                bObj.set("velDist", ev::fromDouble(velDist));
                bObj.set("rotDiff", ev::fromDouble(rotDiff));
                bodiesArr.set(ev::setElement(bodiesArr.get(), idx++, bObj.get()));
            }
        }
        entry.set("changedBodies", bodiesArr.get());
    } else if (kind == "scene") {
        std::vector<SceneNodeSnap> sA, sB;
        if (!decodeScene(bytesA, sA) || !decodeScene(bytesB, sB)) return;
        std::unordered_map<uint32_t, SceneNodeSnap> mapA;
        for (const auto& x : sA) mapA[x.id] = x;
        ev::Persistent nodesArr(ev::makeArray(0));
        uint32_t idx = 0;
        for (const auto& y : sB) {
            auto f = mapA.find(y.id);
            if (f == mapA.end()) continue;
            const auto& x = f->second;
            ev::Persistent props(ev::makeArray(0));
            uint32_t pIdx = 0;
            auto diff3 = [](const float p[3], const float q[3]) {
                return std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]) > 1e-6f;
            };
            if (x.visible != y.visible) props.set(ev::setElement(props.get(), pIdx++, ev::fromUtf8("visible")));
            if (diff3(x.pos, y.pos)) props.set(ev::setElement(props.get(), pIdx++, ev::fromUtf8("position")));
            if (diff3(x.rot, y.rot)) props.set(ev::setElement(props.get(), pIdx++, ev::fromUtf8("rotation")));
            if (diff3(x.scale, y.scale)) props.set(ev::setElement(props.get(), pIdx++, ev::fromUtf8("scale")));
            bool extraDiff = (x.extraKind != y.extraKind);
            for (int k = 0; k < 8 && !extraDiff; ++k) {
                if (std::abs(x.extra[k] - y.extra[k]) > 1e-6f) extraDiff = true;
            }
            if (extraDiff) props.set(ev::setElement(props.get(), pIdx++, ev::fromUtf8("materialOrNodeData")));
            if (pIdx > 0) {
                ObjectBuilder nObj;
                nObj.set("id", ev::fromDouble(static_cast<double>(y.id)));
                nObj.set("name", ev::fromUtf8(y.name));
                nObj.set("changedProps", props.get());
                nodesArr.set(ev::setElement(nodesArr.get(), idx++, nObj.get()));
            }
        }
        entry.set("changedNodes", nodesArr.get());
    } else if (kind == "entities") {
        std::map<std::string, std::string> eA, eB;
        if (decodeEntities(bytesA, eA) && decodeEntities(bytesB, eB)) {
            ev::Persistent spawned(ev::makeArray(0)), destroyed(ev::makeArray(0)), modified(ev::makeArray(0));
            uint32_t sI = 0, dI = 0, mI = 0;
            for (const auto& [k, v] : eB) {
                auto it = eA.find(k);
                if (it == eA.end()) spawned.set(ev::setElement(spawned.get(), sI++, ev::fromUtf8(k)));
                else if (it->second != v) modified.set(ev::setElement(modified.get(), mI++, ev::fromUtf8(k)));
            }
            for (const auto& [k, _] : eA) {
                if (!eB.count(k)) destroyed.set(ev::setElement(destroyed.get(), dI++, ev::fromUtf8(k)));
            }
            entry.set("spawned", spawned.get());
            entry.set("destroyed", destroyed.get());
            entry.set("modified", modified.get());
        }
    } else {
        entry.set("bytesA", ev::fromDouble(static_cast<double>(bytesA.size())));
        entry.set("bytesB", ev::fromDouble(static_cast<double>(bytesB.size())));
    }
}

}  // namespace bro::bronze_host::timeline_detail
