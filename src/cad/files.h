#pragma once

// Solids and outlines as files.

#include "cad/build.h"

namespace bro::cad {

// ---- outlines (outline.cpp) ----------------------------------------------------------

/// The border of a flat face in its plane: z of the frame is the way out of it.
Profile outlineOf(const Body& b, int face, Frame& at);
struct Cutting {
    Body rest;                // what is behind the plane; empty when nothing is
    std::vector<int> faces;   // of `rest`, in the plane
};
/// Cut by a plane; what is before it (toward its normal) goes.
Cutting cutBy(const Body& b, V3 o, V3 normal);

struct Sheet {
    std::string layer;
    Profile outline;
};
/// AutoCAD's exchange format, release 12: lines, arcs, circles, and splines as
/// polylines no further than `chord` off. In millimetres.
std::string writeDxf(const std::vector<Sheet>& sheets, double chord);
/// A path's data, y down, arcs as arcs.
std::string svgPath(const Profile& p, double chord);

// ---- meshes (files.cpp) --------------------------------------------------------------

std::vector<uint8_t> writeStl(const Skin& s);
struct Named {
    std::string name;
    const Skin* skin = nullptr;
    uint32_t color = 0;  // 0xRRGGBB, with `colored`
    bool colored = false;
};
std::string writeObj(const std::vector<Named>& parts);
/// The model part of a 3MF package.
std::string write3mfModel(const std::vector<Named>& parts);

// ---- STEP ----------------------------------------------------------------------------

struct StepPart {
    std::string name;
    const Body* body = nullptr;
    int color = -1;  // 0xRRGGBB, or none
};
/// ISO 10303-21, schema AUTOMOTIVE_DESIGN (AP214) or AP242's.
std::string writeStep(const std::vector<StepPart>& parts, bool ap242);
/// A product of a file: a part with solids of its own, an assembly of the nodes
/// that name it as their parent, or both.
struct StepNode {
    std::string name;
    int parent = -1;           // before it in the list; -1 stands by itself
    Motion place;              // in the parent
    std::vector<size_t> bodies;  // which solids, where they were drawn
};
/// Nodes with the same solids and no children are written as one product.
std::string writeStepTree(const std::vector<StepNode>& nodes, const std::vector<const Body*>& bodies, bool ap242);
/// `colors` go with the solids: 0xRRGGBB, or -1 for none.
std::string writeStepTree(const std::vector<StepNode>& nodes, const std::vector<const Body*>& bodies, bool ap242, const std::vector<int>& colors);
struct StepRead {
    struct Part {
        std::string name;
        Body body;
        int color = -1;  // 0xRRGGBB where the file gives the whole solid one
    };
    std::vector<Part> parts;      // each solid once, where it was drawn
    std::vector<StepNode> nodes;  // where they are; a part that is used twice is in two
    std::vector<std::string> warnings;
};
/// The solids of a file, in millimetres. A solid with a face that is not read is
/// left out and told of in the warnings.
StepRead readStep(const std::string& text);

// ---- DXF (dxf_read.cpp) --------------------------------------------------------------

struct DxfRead {
    std::vector<Sheet> sheets;  // the closed rings of each layer
    struct Open {
        std::string layer;
        std::vector<V2> points;
    };
    std::vector<Open> open;  // what closes with nothing
    std::vector<std::string> warnings;
};
/// The lines, arcs, circles, ellipses, polylines and splines of a DXF file as text,
/// with those of its blocks where they are put, in millimetres. Ends nearer than
/// `gap` are one.
DxfRead readDxf(const std::string& text, double gap);

/// A file's number where a count or a flag stands; 0 for what is no such thing.
inline int wholeOf(double v) { return v > -1e9 && v < 1e9 ? static_cast<int>(v) : 0; }
/// A number as short as it can be written and read back.
std::string numberOf(double v);

}  // namespace bro::cad
