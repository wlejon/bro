// dynamics::Structure: something built (a tower, a bridge, a wall) standing in a World, which
// anything with enough behind it breaks.
//
// It is given as members, boxes with a mass and what their material holds, and the ties
// between members that touch (or nearly: two tied apart, a column stopped under a floor and
// on again above it, are joined across the gap by the faces they turn to each other). Each
// member is cut into cells about `chunk` across, joined to their neighbours across the
// faces they share: the structure is that graph. While it stands it has no bodies. A member
// that something moving comes near is given a fixed body for as long as the thing is
// there, so it is met as a wall is.
//
// It bends before it breaks. A joint stretched holds what its section does (sigma x the
// face's area) the whole way, and parts once it has gone its member's `give`. What meets a
// standing cell dents it the step it meets it: the standing cells about the point are
// pushed the way it goes, most at the point and none at the dent's reach, and every joint
// across which the push differs is bent by the difference. The blow spends its energy
// bending them, and the dent is as wide as it has to be for that to tear nothing (to
// 20 m, and no wider than it spreads while a fast blow lasts: a small fast thing punches
// through): a heavier blow crumples a face deeper and broader, and the thing that struck
// rests in the dent. Only one more than the widest dent takes punches through, as wide as
// it is, and goes on with the cells it tore loose. Each dent is kept (dents()), so a
// picture can bend the faces of the cells by it smoothly where the cells themselves only
// move. What comes loose in one piece is
// one body of many boxes, which breaks where it is struck. Where it lands it comes apart by
// what the landing has to spend: cell by cell at the place, and further out in blocks that
// are larger the further they are. While it is pushed where it touches, the push has to
// reach every cell of it: a section asked to pull, shear or bend more than its joints hold
// parts, so a tower does not tip over whole. A loose cell pressed harder than it bears is
// crushed: it is gone, and named in crushed().
//
// After damage, and while anything rests on it, the weight of what still stands and of what
// rests there is sent down the joints again to the ground, shared between every way down by
// what each holds that way and how little further round it goes. A joint holds what its
// section does (pressed: crush; pulled or sheared: sigma), or `safety` times what it
// carried as built if that is more, whichever way the load now comes. One asked for more
// yields: it stretches, faster the more it is over, and holds more the further it has
// gone, and everything it held up sinks with it. So what is a little too heavy sags and
// stops; what is far too heavy sags until the joint has gone its give and parts, or,
// bearing, until the cell under it is crushed out (a few per cent of its height). Cells left
// with no way to the ground fall.
#pragma once

#include "dynamics/world.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::dynamics {

struct MemberDesc {
    std::uint32_t frame = 0;   // which of the structure's frames its box is in
    float c[3] = {0, 0, 0};    // centre, in the frame
    float h[3] = {0.5f, 0.5f, 0.5f};
    float mass = 1000.0f;      // kg
    float sigma = 3.0e6f;      // Pa: what its material holds pulled or sheared
    float crush = 3.0e7f;      // Pa: pressed
    float give = 0.02f;        // m: how far a joint of it stretches before it lets go
    bool anchored = false;     // held by the ground
};

struct TieDesc {
    std::uint32_t a = 0, b = 0;  // two members that touch
};

struct StructureDesc {
    std::vector<Pose> frames;
    std::vector<MemberDesc> members;
    std::vector<TieDesc> ties;
    float chunk = 1.2f;    // m: the size of the cells
    float safety = 2.0f;   // a joint holds this many times what it carried as built
    float friction = 0.7f;
    float restitution = 0.0f;
    int maxPieces = 0;     // 0: unlimited loose bodies
    std::uint32_t layers = 1;
    std::uint32_t mask = 0xffffffffu;
    std::string material;  // acoustic material inherited by held walls and broken pieces
};

// Aggregated fracture event emitted when joints part or cells crush in a step.
struct FractureInfo {
    std::uint32_t body = kWorld;
    float point[3] = {0, 0, 0};
    float area = 0.0f;     // total broken face area (m^2)
    float energy = 0.0f;   // total fracture energy (J)
    float size = 1.0f;     // characteristic chunk size (m)
    bool crushed = false;
};

// A cell as built.
struct CellInfo {
    std::uint32_t member = 0;
    Pose pose;
    float h[3] = {0, 0, 0};
    float mass = 0;
};

// Where a cell that is not standing is now.
struct CellMove {
    std::uint32_t cell = 0;
    Pose pose;
};

// The faces of a cell its neighbours have parted from: bit 2 * axis + 1 for the + face and
// 2 * axis for the - face, in the cell's own frame.
struct CellFaces {
    std::uint32_t cell = 0;
    std::uint32_t faces = 0;
};

// A blow's dent: the cells as built about `point` pushed along `dir` by `depth` times
// (1 - (r / reach)²)², r their distance from it. Each cell is moved by it at its centre;
// a picture bends its faces by it. A thing pushing on through the same place deepens the
// dent it made there.
struct DentInfo {
    float point[3] = {0, 0, 0};
    float dir[3] = {0, 0, 0};
    float reach = 0;
    float depth = 0;
};

// A box cut through a member (Structure::open): about `center` from the member's centre as
// built, `half` along its axes.
struct OpeningInfo {
    std::uint32_t member = 0;
    float center[3] = {0, 0, 0};
    float half[3] = {0, 0, 0};
};

// Cells that came loose together: one body.
struct PieceInfo {
    std::uint32_t body = 0;
    int cells = 0;
    float mass = 0;
    float away = 0;  // metres its cells' centre has come from where they stood
};

struct StructureCounts {
    int cells = 0;
    int standing = 0;   // cells that have not come loose
    int pieces = 0;     // loose bodies
    int held = 0;       // members with a fixed body now
    int joints = 0;     // joints that hold
    int bent = 0;       // standing cells bent from where they were built
    float deepest = 0;  // m: the furthest a cell has been bent
    float dented = 0;   // m: the deepest dent one blow made
    float sunk = 0;     // m: the furthest a cell has sunk as what held it up yielded
    int yielding = 0;   // joints stretching now, overloaded
    int dents = 0;      // dents kept (dents())
    int dentEdits = 0;  // times one was taken or deepened: a change in it is a change in dents()
    double solveMs = 0; // the last sending of the weight
};

inline constexpr std::int32_t kStanding = -1;
inline constexpr std::int32_t kGone = -2;

// A structure as built, before it is in a world: its members cut into cells, the cells
// joined, and the weight each joint carries as built (under `gravity`). Made from a
// description alone, on any thread, and adopted by World::addStructure, which only copies
// it in and gives a body to whatever of it does not reach the ground. The cutting and
// tying is all but the whole of what standing a structure up costs, so a structure made
// ahead costs the thread that steps the world next to nothing.
struct StructurePlan;
std::shared_ptr<const StructurePlan> planStructure(const StructureDesc& d, const float gravity[3]);
// Its cells as built, as Structure::cells() will give them.
const std::vector<CellInfo>& planCells(const StructurePlan& plan);

namespace snap_detail {
struct StructureSnap;
}

class Structure {
public:
    Structure(World& world, std::uint32_t index, const StructurePlan& plan);
    ~Structure();
    Structure(const Structure&) = delete;
    Structure& operator=(const Structure&) = delete;

    const std::vector<CellInfo>& cells() const;
    // Per cell: kStanding, kGone, or the body it is part of.
    void state(std::vector<std::int32_t>& out) const;
    // The cells the last step moved: loose ones, and standing ones it bent.
    const std::vector<CellMove>& moved() const;
    // The cells the last step crushed: they are gone.
    const std::vector<std::uint32_t>& crushed() const;
    // The cells, standing or loose, a neighbour parted from in the last step, with all that
    // is bare of each now: what a picture of them draws broken.
    const std::vector<CellFaces>& bared() const;
    // Aggregated fracture events from the last step or strike().
    const std::vector<FractureInfo>& fractures() const;
    void setMaterial(std::string material);
    const std::string& material() const;
    void pieces(std::vector<PieceInfo>& out) const;
    // Every dent it has taken, in the order it took them.
    void dents(std::vector<DentInfo>& out) const;
    // The cells of a loose body; empty when it is not one of this structure's.
    const std::vector<std::uint32_t>& pieceCells(std::uint32_t body) const;
    // Takes a loose body out of the world; its cells are gone.
    void drop(std::uint32_t body);
    StructureCounts counts() const;
    // The nearest standing cell along a ray (dir need not be unit): `body` is the cell.
    // Loose cells are bodies, which the world's raycast finds.
    RayHit raycast(const float origin[3], const float dir[3], float maxDistance) const;
    // A cell's centre as built and how far it has been bent from there (dents, sag), so a
    // picture that bends its faces by the dents can say where a point on it is drawn.
    // False for no such cell.
    bool cell(std::uint32_t cell, float built[3], float bent[3]) const;
    // For what has no body of its own (a walker's foot, a wheel on a spring), between steps.
    // press: it rests on the structure at `point` with `force` (N) for `dt`: the part down is
    // weight on the standing cell there, sent to the ground with the structure's own, so too
    // much sags it and crushes or parts it. Returns the cell, or -1 when none stands there.
    // strike: it meets the structure at `point` going at `velocity` (into it), `mass` kg and
    // `size` m across: a blow like a body's, the dent as wide as it needs and torn only past
    // the widest, `widest` m across at most (<= 0: as wide as a body's goes): a blow held to
    // a breadth (a ram, a fist) tears through what it cannot dent there, as wide as itself
    // (one cell at the least: a small one breaks out the cell it meets), and what tore goes on
    // with what the dent left of the blow, as a body's would.
    // Returns the dent's depth (m; 0: met as a wall).
    // open: cuts a box out of a member (a window's pane broken, a door): about `center` from
    // its centre as built and `half` along its axes. What is in it is gone, to what meets the
    // member, to raycast, and from a piece of it torn loose; the member holds what it held.
    // False for no such member, or a box that misses it.
    bool open(std::uint32_t member, const float center[3], const float half[3]);
    // Every opening cut, in the order cut.
    void openings(std::vector<OpeningInfo>& out) const;
    std::int32_t press(const float point[3], const float force[3], float dt);
    float strike(const float point[3], const float velocity[3], float mass, float size, float widest = 0);

    // The world's side of it. near: the bodies that are moving, ahead of a step, and the
    // members they near marked (it reads the world and writes only its own, so the world
    // asks it of every structure at once); before: those members given their fixed bodies
    // and those nothing nears let go. meet: a body of this structure about to be touched
    // at a point; false lets the other through for this step. after: once the step is done.
    void near(float dt, const std::vector<Awake>& awake);
    void before();
    // A query's (a capsule moved, or asked what it touches): the members about a box given
    // their fixed bodies, as for a body moving there, so the query meets what stands.
    void holdBox(const float min[3], const float max[3]);
    // The layers it is on, which a query's mask is matched against.
    std::uint32_t layers() const;
    // Standing bounding box (padded for dents/sag); false when nothing stands.
    bool standingBounds(float min[3], float max[3]) const noexcept;
    // Immutable CoW snapshot of standing cells/openings for thread-safe 360 fps raycasts.
    std::shared_ptr<const snap_detail::StructureSnap> snapshot() const;
    bool meet(std::uint32_t mine, std::uint32_t other, const float point[3], const float normal[3]);
    // What rests on it and on its loose bodies, taken from the step's contacts before
    // after(): it reads the world and writes only its own cells, so the world takes every
    // structure's at once.
    void pressNow(float dt);
    void after(float dt);
    // Its weight sent to the ground, when after() found it due: its own cells and joints
    // only, so the world weighs every structure due at once.
    bool weighDue() const;
    void weighNow();
    // Takes every body of it out of the world.
    void clear();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace bro::dynamics
