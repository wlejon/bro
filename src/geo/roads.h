#pragma once

// Networks to travel on: roads between junctions, the graph of them with turns
// that are forbidden, and a contraction hierarchy (Geisberger and others) over it,
// which answers a way across a country from some hundred junctions.

#include "geo/index.h"
#include "geo/osm.h"

#include <map>
#include <optional>

namespace bro::geo {

inline constexpr uint32_t kNever = ~0u;

struct TravelProfile {
    enum class Mode : uint8_t { Car, Bike, Foot };
    Mode mode = Mode::Car;
    std::map<std::string, double> speeds;  // km/h by `highway`, over the usual ones; 0 closes them
    double top = 0;                        // no faster than this; 0: no bound
    double signal = 6;                     // seconds at traffic lights
};

/// Ways through points, before they are cut at junctions. Points are numbers.
struct RawWays {
    struct Way {
        int64_t id;
        uint32_t from, to;         // of refs
        float forward, backward;   // km/h, 0 when closed
        uint32_t name;             // of names
    };
    std::vector<Way> ways;
    std::vector<uint32_t> refs;
    std::vector<std::string> names{""};
    std::vector<Pt> at;
    struct Rule {
        uint32_t via;
        int64_t from, to;
        bool only;
    };
    std::vector<Rule> rules;
    std::vector<uint32_t> blocked, signals;
    double signal = 0;  // seconds
    bool sphere = true;
};
RawWays roadsOfOsm(const OsmFile& file, const TravelProfile& profile);
/// Lines that meet where they share a vertex. `speed` and `oneway` name columns
/// ("" for none): km/h, and true, "yes", 1 or -1.
RawWays roadsOfLayer(const Layer& l, const std::string& speed, const std::string& oneway, double kmh);

struct Snap {
    uint32_t road = kNever;
    double t = 0;       // 0 to 1 along it
    double away = 0;    // metres from the place asked for
    Pt at;
};

struct Leg {
    double seconds = kInf, metres = 0;
};

struct Route : Leg {
    bool found = false;
    std::vector<Pt> line;
    struct Step {
        uint32_t name;
        double seconds, metres;
        uint32_t point;   // of the line, where it begins
        double turn;      // degrees, right positive, from the step before
    };
    std::vector<Step> steps;
    std::vector<uint32_t> roads;  // twice the road, and one when against it
};

class Network {
public:
    /// Contracts the graph, on all cores; `told(share)` hears how far it is.
    explicit Network(RawWays raw, const std::function<void(double)>& told = nullptr);
    /// What `save` gave.
    explicit Network(std::span<const uint8_t> saved);
    std::vector<uint8_t> save() const;

    size_t roads() const { return length_.size(); }
    size_t junctions() const { return rank_.size(); }
    size_t shortcuts() const { return shortcuts_; }
    Box box() const { return box_; }
    std::span<const Pt> shape(uint32_t road) const { return std::span<const Pt>(shape_).subspan(shapeAt_[road], shapeAt_[road + 1] - shapeAt_[road]); }
    const std::string& name(uint32_t n) const { return names_[n]; }
    Layer layer() const;

    /// The nearest roads within `reach` metres, nearest first. Roads cut off from
    /// the rest are passed over.
    std::vector<Snap> snap(Pt p, double reach, size_t most) const;
    Route route(const Snap& from, const Snap& to) const;
    /// Seconds and metres from each to each, a row for each of `from`.
    std::vector<Leg> matrix(std::span<const Snap> from, std::span<const Snap> to) const;

    struct Reached {
        std::vector<uint32_t> roads;               // directed, as in Route
        std::vector<std::pair<double, double>> t;  // seconds at their beginning, and the share that is in reach
    };
    Reached within(const Snap& from, double seconds) const;
    /// What is reached, as lines with `from` and `to` seconds.
    Layer reachedLines(const Reached& r, double seconds) const;
    /// What is reached within each of the times, as areas (`minutes`), with paths
    /// off the roads at `offRoad` km/h.
    Layer isochrones(const Snap& from, std::span<const double> seconds, double offRoad) const;

    /// A recorded track on the roads (after Newson and Krumm): `sigma` is the
    /// receiver's error in metres. The parts between gaps come as features, with
    /// `metres`, `seconds`, `first` and `last`; `placed` has each point's place.
    Layer match(std::span<const Pt> track, double sigma, double reach, std::vector<Snap>& placed) const;

    double cost(uint32_t directed) const { return cost_[directed]; }

private:
    struct Arc {
        uint32_t to, cost, dm;  // hundredths of a second, tenths of a metre
        uint32_t via;           // a directed road with the top bit, or the node between
    };
    struct Reach;
    struct Start {
        uint32_t node, cost, dm, directed;  // the road it begins or ends on
    };
    void build(const RawWays& raw, std::vector<std::pair<uint32_t, Arc>>& arcs);
    void contract(std::vector<std::pair<uint32_t, Arc>> arcs, const std::function<void(double)>& told);
    void index();
    std::vector<Start> starts(const Snap& s, bool back) const;
    /// All a search from there upward reaches.
    void climb(Reach& r, std::span<const Start> from, bool back) const;
    /// All that is within a cost and a length on the graph itself.
    void spread(Reach& r, std::span<const Start> from, uint64_t cost, uint64_t dm) const;
    void unpack(uint32_t a, uint32_t b, const Arc& arc, std::vector<uint32_t>& roads) const;
    Leg along(const Snap& a, const Snap& b, uint32_t* directed) const;
    void addPart(std::vector<Pt>& line, uint32_t directed, double t0, double t1) const;
    double seconds(uint32_t directed) const { return cost_[directed] / 100.0; }

    // Roads.
    std::vector<Pt> shape_;
    std::vector<uint32_t> shapeAt_{0}, nameOf_, cost_;  // a cost for each direction
    std::vector<float> length_;
    std::vector<int64_t> way_;
    std::vector<std::string> names_;
    std::vector<uint32_t> head_, tailAt_, tails_;  // by directed road: the nodes it leads to and from
    std::vector<uint8_t> cut_;                     // a road of a small part on its own
    // The hierarchy. Nodes are numbered in the order they were contracted.
    std::vector<uint32_t> rank_, upAt_, downAt_;
    std::vector<Arc> up_, down_;
    // The graph itself, for searches of what is near.
    std::vector<uint32_t> outAt_;
    std::vector<Arc> out_;
    size_t shortcuts_ = 0;
    bool sphere_ = true;
    Box box_;
    BoxTree tree_;
};

// ---- rounds (tours.cpp) -------------------------------------------------------------------

struct Stop {
    double load = 0, service = 0;    // seconds spent there
    double opens = 0, closes = kInf;  // seconds from the start of the day
};
struct Vehicle {
    double capacity = kInf, starts = 0, ends = kInf;
    double most = kInf;  // seconds on the way
    size_t depot = 0;    // where it starts and ends: a row of the matrix
    size_t home = 0;
};
struct TourPlan {
    std::vector<std::vector<uint32_t>> rounds;  // stops of each vehicle, in order
    std::vector<uint32_t> left;                 // stops no vehicle could take
    double cost = 0;
};
/// Rounds for the vehicles past all stops at little cost, by taking stops out and
/// putting them back (Christiaens and Vanden Berghe's slack induction). `cost` is
/// n by n seconds; stop i is its row `row[i]`. The same `seed` gives the same plan.
struct TourProblem {
    std::vector<double> cost;
    size_t n = 0;
    std::vector<Stop> stops;
    std::vector<size_t> row;
    std::vector<Vehicle> vehicles;
    bool open = false;        // a round ends at its last stop
    double vehicleCost = 0;   // for each one used, in seconds
    uint32_t steps = 0;       // 0: by the number of stops
    uint32_t seed = 1;
};
TourPlan planTours(const TourProblem& p);

/// NMEA 0183: a point for each fix, with `time`, `quality`, `satellites`, `hdop`,
/// `altitude`, `speed` (m/s) and `course`. Lines with a wrong checksum are left out.
Layer readNmea(std::string_view text);

}  // namespace bro::geo
