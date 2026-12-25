// Roads out of OpenStreetMap or a layer of lines, cut at their junctions.

#include "geo/roads.h"

#include "geo/measure.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace bro::geo {

namespace {

using Mode = TravelProfile::Mode;

const std::map<std::string, double, std::less<>>& usual(Mode m) {
    static const std::map<std::string, double, std::less<>> kCar{
        {"motorway", 110}, {"motorway_link", 60}, {"trunk", 90}, {"trunk_link", 50}, {"primary", 65}, {"primary_link", 45}, {"secondary", 55},
        {"secondary_link", 40}, {"tertiary", 45}, {"tertiary_link", 35}, {"unclassified", 35}, {"residential", 28}, {"living_street", 10}, {"service", 15}, {"road", 30}};
    static const std::map<std::string, double, std::less<>> kBike{
        {"primary", 17}, {"primary_link", 17}, {"secondary", 17}, {"secondary_link", 17}, {"tertiary", 17}, {"tertiary_link", 17}, {"unclassified", 17},
        {"residential", 17}, {"living_street", 14}, {"service", 14}, {"road", 16}, {"cycleway", 18}, {"track", 12}, {"path", 11}, {"footway", 5},
        {"pedestrian", 6}, {"bridleway", 6}, {"steps", 2}};
    static const std::map<std::string, double, std::less<>> kFoot{
        {"primary", 5}, {"primary_link", 5}, {"secondary", 5}, {"secondary_link", 5}, {"tertiary", 5}, {"tertiary_link", 5}, {"unclassified", 5},
        {"residential", 5}, {"living_street", 5}, {"service", 5}, {"road", 5}, {"cycleway", 5}, {"track", 4.8}, {"path", 4.5}, {"footway", 5},
        {"pedestrian", 5}, {"bridleway", 4.5}, {"steps", 2.5}};
    return m == Mode::Car ? kCar : m == Mode::Bike ? kBike : kFoot;
}

// "50", "30 mph", "none", "DE:urban"; 0 when it says nothing.
double speedOf(const std::string& s) {
    if (s == "none") return 130;
    if (s == "walk" || s.ends_with(":walk") || s.ends_with(":living_street")) return 7;
    if (s.ends_with(":urban")) return 50;
    if (s.ends_with(":rural")) return 90;
    if (s.ends_with(":motorway")) return 120;
    const double v = std::strtod(s.c_str(), nullptr);
    return v > 0 && v < 400 ? s.find("mph") != std::string::npos ? v * 1.609344 : v : 0;
}

// Who may go: the most particular tag there is.
int allowed(const std::string* v) {
    if (!v) return -1;
    return *v == "no" || *v == "private" || *v == "agricultural" || *v == "forestry" || *v == "use_sidepath" || *v == "military" || *v == "emergency" ? 0 : 1;
}
template <class Tag>
bool open(Mode m, Tag&& tag, bool otherwise) {
    static constexpr const char* kKeys[3][4] = {{"motorcar", "motor_vehicle", "vehicle", "access"}, {"bicycle", "vehicle", "access", nullptr}, {"foot", "access", nullptr, nullptr}};
    for (const char* k : kKeys[static_cast<size_t>(m)])
        if (k)
            if (const int a = allowed(tag(k)); a >= 0) return a != 0;
    return otherwise;
}

}  // namespace

RawWays roadsOfOsm(const OsmFile& file, const TravelProfile& p) {
    RawWays out;
    out.signal = p.signal;
    std::vector<int64_t> refs;
    std::unordered_map<std::string, uint32_t> names{{"", 0}};
    const auto& speeds = usual(p.mode);
    file.read(kOsmWays, nullptr, [&](OsmBlock& b) {
        for (size_t i = 0; i < b.wayIds.size(); ++i) {
            const uint32_t from = b.refAt[i], to = b.refAt[i + 1];
            if (to - from < 2) continue;
            const auto tag = [&](std::string_view k) { return b.tag(b.wayTagAt, b.wayTags, i, k); };
            const std::string* road = tag("highway");
            const std::string* route = road ? nullptr : tag("route");
            const bool ferry = route && *route == "ferry";
            if (!road && !ferry) continue;
            double v = ferry ? 20 : 0;
            if (road) {
                if (const auto own = p.speeds.find(*road); own != p.speeds.end()) v = own->second;
                else if (const auto it = speeds.find(*road); it != speeds.end()) v = it->second;
                else if (p.mode != Mode::Car && open(p.mode, [&](const char* k) { return std::string_view(k) == "access" ? nullptr : tag(k); }, false)) v = p.mode == Mode::Bike ? 14 : 5;
            }
            if (!(v > 0) || !open(p.mode, tag, true)) continue;
            if (const std::string* area = tag("area"); area && *area == "yes" && p.mode == Mode::Car) continue;
            double there = v, back = v;
            if (p.mode == Mode::Car && road && !p.speeds.contains(*road)) {
                const auto limit = [&](const char* key, double& s) {
                    if (const std::string* t = tag(key))
                        if (const double k = speedOf(*t); k > 0) s = k * 0.88;
                };
                limit("maxspeed", there);
                back = there;
                limit("maxspeed:forward", there);
                limit("maxspeed:backward", back);
            }
            if (p.top > 0) there = std::min(there, p.top), back = std::min(back, p.top);
            if (p.mode != Mode::Foot) {
                const std::string* way = tag("oneway");
                const std::string* junction = tag("junction");
                bool one = way ? *way == "yes" || *way == "1" || *way == "true" : (junction && *junction == "roundabout") || (road && (*road == "motorway" || *road == "motorway_link"));
                bool against = way && (*way == "-1" || *way == "reverse");
                if (p.mode == Mode::Bike) {
                    const std::string *both = tag("oneway:bicycle"), *lane = tag("cycleway");
                    if ((both && *both == "no") || (lane && lane->starts_with("opposite"))) one = against = false;
                }
                if (one) back = 0;
                if (against) there = 0;
            }
            const std::string *name = tag("name"), *ref = tag("ref");
            const std::string text = name ? *name : ref ? *ref : std::string();
            const auto [it, added] = names.try_emplace(text, static_cast<uint32_t>(out.names.size()));
            if (added) out.names.push_back(text);
            const auto at = static_cast<uint32_t>(refs.size());
            refs.insert(refs.end(), b.refs.begin() + from, b.refs.begin() + to);
            out.ways.push_back({b.wayIds[i], at, static_cast<uint32_t>(refs.size()), static_cast<float>(there), static_cast<float>(back), it->second});
        }
    });
    if (out.ways.empty()) fail("the file has no roads for this way of travelling");
    OsmPlaces places;
    places.want(refs);
    places.fill(file);
    out.at.resize(places.size());
    for (uint32_t i = 0; i < out.at.size(); ++i) out.at[i] = places.place(i);
    // Ways that lead out of the file end where their nodes do.
    std::vector<RawWays::Way> ways;
    out.refs.reserve(refs.size());
    for (RawWays::Way w : out.ways) {
        const uint32_t from = w.from, to = w.to;
        w.from = static_cast<uint32_t>(out.refs.size());
        for (uint32_t k = from; k <= to; ++k) {
            const uint32_t n = k < to ? places.index(refs[k]) : ~0u;
            if (n != ~0u && !std::isnan(out.at[n].x)) {
                out.refs.push_back(n);
                continue;
            }
            w.to = static_cast<uint32_t>(out.refs.size());
            if (w.to - w.from > 1) ways.push_back(w);
            w.from = w.to;
        }
    }
    out.ways = std::move(ways);
    std::mutex lock;
    file.read(kOsmNodes, [&](OsmBlock& b) {
        for (size_t i = 0; i < b.nodeIds.size(); ++i) {
            if (b.nodeTagAt[i] == b.nodeTagAt[i + 1]) continue;
            const auto tag = [&](std::string_view k) { return b.tag(b.nodeTagAt, b.nodeTags, i, k); };
            const std::string *barrier = tag("barrier"), *road = tag("highway");
            const bool lights = road && *road == "traffic_signals" && p.signal > 0;
            // What stands in a car's way unless it is said to let it through.
            const bool shut = barrier && !open(p.mode, tag, p.mode != Mode::Car || (*barrier != "bollard" && *barrier != "block" && *barrier != "cycle_barrier" && *barrier != "jersey_barrier" && *barrier != "log" && *barrier != "stile"));
            if (!lights && !shut) continue;
            const uint32_t n = places.index(b.nodeIds[i]);
            if (n == ~0u) continue;
            const std::lock_guard hold(lock);
            if (shut) out.blocked.push_back(n);
            else out.signals.push_back(n);
        }
    }, nullptr);
    if (p.mode != Mode::Foot)
        file.read(kOsmRelations, nullptr, [&](OsmBlock& b) {
            for (size_t i = 0; i < b.relationIds.size(); ++i) {
                const auto tag = [&](std::string_view k) { return b.tag(b.relationTagAt, b.relationTags, i, k); };
                const std::string* type = tag("type");
                if (!type || *type != "restriction") continue;
                const std::string* what = tag("restriction");
                if (!what) what = tag(p.mode == Mode::Car ? "restriction:motorcar" : "restriction:bicycle");
                if (!what || (!what->starts_with("no_") && !what->starts_with("only_"))) continue;
                if (const std::string* except = tag("except"); except && except->find(p.mode == Mode::Car ? "motorcar" : "bicycle") != std::string::npos) continue;
                RawWays::Rule r{~0u, 0, 0, what->starts_with("only_")};
                for (uint32_t k = b.memberAt[i]; k < b.memberAt[i + 1]; ++k) {
                    const auto& m = b.members[k];
                    const std::string& role = b.strings[m.role];
                    if (role == "from" && m.type == 1) r.from = m.id;
                    else if (role == "to" && m.type == 1) r.to = m.id;
                    else if (role == "via" && m.type == 0) r.via = places.index(m.id);
                }
                if (r.via != ~0u && r.from && r.to) out.rules.push_back(r);
            }
        });
    // In no order that hangs on the threads.
    std::sort(out.blocked.begin(), out.blocked.end());
    std::sort(out.signals.begin(), out.signals.end());
    return out;
}

RawWays roadsOfLayer(const Layer& l, const std::string& speed, const std::string& oneway, double kmh) {
    RawWays out;
    out.sphere = l.geographic();
    const Column *sc = speed.empty() ? nullptr : l.find(speed), *oc = oneway.empty() ? nullptr : l.find(oneway), *nc = l.find("name");
    if (!speed.empty() && !sc) fail("the layer has no property '" + speed + "'");
    if (!oneway.empty() && !oc) fail("the layer has no property '" + oneway + "'");
    struct Hash {
        size_t operator()(const Pt& p) const { return std::hash<double>()(p.x + 0.0) * 31 ^ std::hash<double>()(p.y + 0.0); }
    };
    std::unordered_map<Pt, uint32_t, Hash> ids;
    std::unordered_map<std::string, uint32_t> names{{"", 0}};
    for (size_t f = 0; f < l.size(); ++f) {
        const double v = sc ? (sc->kind(f) == Cell::Number ? sc->num(f) : 0) : kmh;
        double there = v, back = v;
        if (oc) {
            const Cell c = oc->at(f);
            if (c.text == "yes" || ((c.kind == Cell::Bool || c.kind == Cell::Number) && c.num > 0)) back = 0;
            else if (c.text == "-1" || (c.kind == Cell::Number && c.num < 0)) there = 0;
        }
        uint32_t name = 0;
        if (nc && nc->kind(f) == Cell::Text) {
            const auto [it, added] = names.try_emplace(nc->text(f), static_cast<uint32_t>(out.names.size()));
            if (added) out.names.push_back(it->first);
            name = it->second;
        }
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            if (l.kinds[p] != Part::Line || !(v > 0)) continue;
            const auto from = static_cast<uint32_t>(out.refs.size());
            for (const Pt& q : l.part(p)) {
                const auto [it, added] = ids.try_emplace(q, static_cast<uint32_t>(out.at.size()));
                if (added) out.at.push_back(q);
                out.refs.push_back(it->second);
            }
            out.ways.push_back({static_cast<int64_t>(f), from, static_cast<uint32_t>(out.refs.size()), static_cast<float>(there), static_cast<float>(back), name});
        }
    }
    if (out.ways.empty()) fail("the layer has no lines to travel on");
    return out;
}

// ---- the graph -----------------------------------------------------------------------------

void Network::build(const RawWays& raw, std::vector<std::pair<uint32_t, Arc>>& arcs) {
    sphere_ = raw.sphere;
    names_ = raw.names;
    const size_t points = raw.at.size();
    enum : uint8_t { kOnce = 1, kJunction = 2, kBlocked = 4, kSignal = 8, kRule = 16, kNear = 32 };
    std::vector<uint8_t> mark(points);
    for (const auto& w : raw.ways)
        for (uint32_t k = w.from; k < w.to; ++k) {
            uint8_t& m = mark[raw.refs[k]];
            m |= (m & kOnce) || k == w.from || k + 1 == w.to ? kJunction | kOnce : kOnce;
        }
    for (const uint32_t n : raw.blocked) mark[n] |= kBlocked | kJunction;
    for (const uint32_t n : raw.signals) mark[n] |= kSignal | kJunction;
    for (const auto& r : raw.rules) mark[r.via] |= kRule;

    std::vector<uint32_t> ends;  // both of each road
    for (const auto& w : raw.ways) {
        uint32_t from = w.from;
        for (uint32_t k = w.from + 1; k < w.to; ++k) {
            if (!(mark[raw.refs[k]] & kJunction)) continue;
            double metres = 0;
            for (uint32_t i = from; i <= k; ++i) {
                shape_.push_back(raw.at[raw.refs[i]]);
                box_.add(shape_.back());
                if (i > from) {
                    const Pt a = shape_[shape_.size() - 2], b = shape_.back();
                    metres += sphere_ ? distance(a, b) : std::hypot(b.x - a.x, b.y - a.y);
                }
            }
            shapeAt_.push_back(static_cast<uint32_t>(shape_.size()));
            length_.push_back(static_cast<float>(metres));
            nameOf_.push_back(w.name);
            way_.push_back(w.id);
            for (const auto& [speed, end] : {std::pair{w.forward, raw.refs[k]}, std::pair{w.backward, raw.refs[from]}}) {
                double c = speed > 0 ? metres * 360 / speed : 0;
                if (mark[end] & kSignal) c += raw.signal * 100;
                cost_.push_back(speed > 0 ? static_cast<uint32_t>(std::clamp(c, 1.0, 1e9)) : kNever);
            }
            ends.push_back(raw.refs[from]);
            ends.push_back(raw.refs[k]);
            from = k;
        }
    }
    const size_t roads = length_.size();
    if (roads > 0x3FFFFFFFu) fail("the network has too many roads");
    const auto to = [&](uint32_t d) { return ends[d ^ 1]; };    // of a directed road
    const auto from = [&](uint32_t d) { return ends[d]; };
    // Turning round at the next junction would get about a rule, so junctions
    // beside one do not have it either.
    for (size_t r = 0; r < roads; ++r)
        for (const uint32_t k : {0u, 1u})
            if (mark[ends[r * 2 + k]] & kRule) mark[ends[r * 2 + (k ^ 1)]] |= kNear;
    const auto split = [&](uint32_t n) { return (mark[n] & (kBlocked | kRule | kNear)) != 0; };

    // Directed roads by the junctions they come to and go from, for split ones.
    std::unordered_map<uint32_t, std::vector<uint32_t>> in, off;
    for (uint32_t d = 0; d < roads * 2; ++d) {
        if (cost_[d] == kNever) continue;
        if (split(to(d))) in[to(d)].push_back(d);
        if (split(from(d))) off[from(d)].push_back(d);
    }
    // A node for each junction, and for each way into a split one.
    std::vector<uint32_t> node(points, kNever);
    uint32_t nodes = 0;
    head_.assign(roads * 2, kNever);
    for (uint32_t d = 0; d < roads * 2; ++d) {
        if (cost_[d] == kNever) continue;
        for (const uint32_t n : {from(d), to(d)})
            if (!split(n) && node[n] == kNever) node[n] = nodes++;
        head_[d] = split(to(d)) ? nodes++ : node[to(d)];
    }
    std::unordered_map<uint32_t, std::vector<RawWays::Rule>> rules;
    for (const auto& r : raw.rules) rules[r.via].push_back(r);
    std::vector<std::vector<uint32_t>> splitTails(roads * 2);
    for (const auto& [n, arriving] : in) {
        const auto leaving = off.find(n);
        if ((mark[n] & kBlocked) || leaving == off.end()) continue;
        const auto its = rules.find(n);
        for (const uint32_t a : arriving) {
            std::vector<uint32_t> may;
            for (const uint32_t b : leaving->second) {
                if (b == (a ^ 1)) continue;
                bool ok = true;
                if (its != rules.end())
                    for (const auto& r : its->second) {
                        if (r.from != way_[a / 2]) continue;
                        if (r.only ? r.to != way_[b / 2] : r.to == way_[b / 2] && r.from != r.to) ok = false;
                    }
                if (ok) may.push_back(b);
            }
            if (may.empty() && cost_[a ^ 1] != kNever) may.push_back(a ^ 1);  // a dead end
            for (const uint32_t b : may) splitTails[b].push_back(head_[a]);
        }
    }
    tailAt_.assign(1, 0);
    for (uint32_t d = 0; d < roads * 2; ++d) {
        if (cost_[d] != kNever) {
            if (split(from(d))) tails_.insert(tails_.end(), splitTails[d].begin(), splitTails[d].end());
            else tails_.push_back(node[from(d)]);
        }
        tailAt_.push_back(static_cast<uint32_t>(tails_.size()));
    }
    const auto dm = [&](uint32_t d) { return static_cast<uint32_t>(std::lround(length_[d / 2] * 10)); };
    for (uint32_t d = 0; d < roads * 2; ++d)
        for (uint32_t k = tailAt_[d]; k < tailAt_[d + 1]; ++k)
            if (tails_[k] != head_[d]) arcs.push_back({tails_[k], {head_[d], cost_[d], dm(d), d | 0x80000000u}});
    rank_.assign(nodes, 0);

    // Parts of the network that hang together, by either direction.
    std::vector<uint32_t> up(nodes);
    std::iota(up.begin(), up.end(), 0u);
    const auto root = [&](uint32_t i) {
        while (up[i] != i) i = up[i] = up[up[i]];
        return i;
    };
    for (const auto& [a, arc] : arcs)
        if (const uint32_t x = root(a), y = root(arc.to); x != y) up[std::max(x, y)] = std::min(x, y);
    std::vector<uint32_t> count(nodes);
    uint32_t most = 0;
    for (uint32_t i = 0; i < nodes; ++i) most = std::max(most, ++count[root(i)]);
    cut_.assign(roads, 0);
    for (uint32_t d = 0; d < roads * 2; ++d)
        if (cost_[d] != kNever && count[root(head_[d])] < std::min(200u, most / 10)) cut_[d / 2] = 1;
}

void Network::index() {
    std::vector<Box> boxes(length_.size());
    for (uint32_t r = 0; r < boxes.size(); ++r)
        for (const Pt& p : shape(r)) boxes[r].add(p);
    tree_ = BoxTree(boxes);
}

Network::Network(RawWays raw, const std::function<void(double)>& told) {
    std::vector<std::pair<uint32_t, Arc>> arcs;
    build(raw, arcs);
    raw = {};
    outAt_.assign(rank_.size() + 1, 0);
    for (const auto& a : arcs) ++outAt_[a.first + 1];
    std::partial_sum(outAt_.begin(), outAt_.end(), outAt_.begin());
    out_.resize(arcs.size());
    std::vector<uint32_t> at(outAt_.begin(), outAt_.end() - 1);
    for (const auto& a : arcs) out_[at[a.first]++] = a.second;
    contract(std::move(arcs), told);
    index();
}

Layer Network::layer() const {
    Layer l;
    l.name = "roads";
    l.epsg = sphere_ ? 4326 : 0;
    for (uint32_t r = 0; r < roads(); ++r) {
        l.add(Part::Line, shape(r));
        l.cell("way", Cell::number(static_cast<double>(way_[r])));
        l.cell("name", names_[nameOf_[r]].empty() ? Cell() : Cell::string(names_[nameOf_[r]]));
        l.cell("metres", Cell::number(length_[r]));
        l.cell("forward", cost_[r * 2] == kNever ? Cell() : Cell::number(seconds(r * 2)));
        l.cell("backward", cost_[r * 2 + 1] == kNever ? Cell() : Cell::number(seconds(r * 2 + 1)));
        l.closeFeature();
    }
    return l;
}

// ---- kept on disk ---------------------------------------------------------------------------

namespace {
constexpr char kMagic[8] = {'b', 'r', 'o', 'n', 'e', 't', '0', '1'};
}

// Every array in turn, each after its length. Of this machine's byte order.
std::vector<uint8_t> Network::save() const {
    std::vector<uint8_t> out(kMagic, kMagic + 8);
    const auto raw = [&](const void* p, size_t n) { out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    const auto put = [&](const auto& v) {
        const uint64_t n = v.size();
        raw(&n, 8);
        raw(v.data(), v.size() * sizeof(v[0]));
    };
    put(shape_), put(shapeAt_), put(nameOf_), put(cost_), put(length_), put(way_), put(head_), put(tailAt_), put(tails_), put(cut_);
    put(rank_), put(upAt_), put(downAt_), put(up_), put(down_), put(outAt_), put(out_);
    std::string names;
    for (const std::string& n : names_) names.append(n).push_back('\0');
    put(names);
    const uint64_t last[2] = {shortcuts_, sphere_};
    raw(last, 16);
    return out;
}

Network::Network(std::span<const uint8_t> s) {
    size_t at = 8;
    const auto broken = [] { fail("the saved network is damaged, or of another version"); };
    if (s.size() < 8 || std::memcmp(s.data(), kMagic, 8) != 0) broken();
    const auto get = [&](auto& v) {
        using T = std::remove_reference_t<decltype(v[0])>;
        uint64_t n = 0;
        if (s.size() - at < 8) broken();
        std::memcpy(&n, s.data() + at, 8);
        at += 8;
        if (n > (s.size() - at) / sizeof(T)) broken();
        v.resize(static_cast<size_t>(n));
        if (n) std::memcpy(v.data(), s.data() + at, v.size() * sizeof(T));
        at += v.size() * sizeof(T);
    };
    get(shape_), get(shapeAt_), get(nameOf_), get(cost_), get(length_), get(way_), get(head_), get(tailAt_), get(tails_), get(cut_);
    get(rank_), get(upAt_), get(downAt_), get(up_), get(down_), get(outAt_), get(out_);
    std::string names;
    get(names);
    for (size_t from = 0; from < names.size();) {
        const size_t end = names.find('\0', from);
        if (end == std::string::npos) broken();
        names_.push_back(names.substr(from, end - from));
        from = end + 1;
    }
    uint64_t last[2];
    if (s.size() - at < 16) broken();
    std::memcpy(last, s.data() + at, 16);
    shortcuts_ = static_cast<size_t>(last[0]);
    sphere_ = last[1] != 0;
    // A file may come from anywhere: every number that leads somewhere is checked.
    const size_t roads = length_.size(), nodes = rank_.size();
    const auto offsets = [&](const std::vector<uint32_t>& v, size_t n, size_t end) {
        if (v.size() != n + 1 || v[0] != 0 || v.back() != end || !std::is_sorted(v.begin(), v.end())) broken();
    };
    offsets(shapeAt_, roads, shape_.size());
    offsets(tailAt_, roads * 2, tails_.size());
    offsets(upAt_, nodes, up_.size());
    offsets(downAt_, nodes, down_.size());
    offsets(outAt_, nodes, out_.size());
    if (nameOf_.size() != roads || cost_.size() != roads * 2 || way_.size() != roads || head_.size() != roads * 2 || cut_.size() != roads) broken();
    for (size_t r = 0; r < roads; ++r)
        if (shapeAt_[r + 1] - shapeAt_[r] < 2 || nameOf_[r] >= names_.size()) broken();
    for (size_t d = 0; d < roads * 2; ++d)
        if (cost_[d] != kNever && head_[d] >= nodes) broken();
    for (const auto* v : {&tails_, &rank_})
        for (const uint32_t n : *v)
            if (n >= nodes) broken();
    // A middle is below both ends, so that unpacking comes to an end.
    for (const auto& [starts, arcs] : {std::pair{&upAt_, &up_}, std::pair{&downAt_, &down_}})
        for (uint32_t n = 0; n < nodes; ++n)
            for (uint32_t k = (*starts)[n]; k < (*starts)[n + 1]; ++k) {
                const Arc& a = (*arcs)[k];
                if (a.to <= n || a.to >= nodes || ((a.via >> 31) ? (a.via & 0x7FFFFFFFu) >= roads * 2 : a.via >= n)) broken();
            }
    for (const Arc& a : out_)
        if (a.to >= nodes || !(a.via >> 31) || (a.via & 0x7FFFFFFFu) >= roads * 2) broken();
    for (const Pt& p : shape_) box_.add(p);
    index();
}

}  // namespace bro::geo
