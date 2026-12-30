#pragma once

// What a brokernel source says about itself, read without compiling it: the
// modules it imports and the functions it defines. A scan of its tokens
// (identifiers, `::` paths, punctuation), with comments and string literals
// skipped, in one pass over the text.

#include <string>
#include <string_view>
#include <vector>

namespace bro::scene {

/// The modules `source` names in its imports, in the order they appear:
///   import a::b;            import a::b as c;     -> a::b
///   from a::b import x;                           -> a::b
///   use a::b::{x, y};       use a::b::*;          -> a::b
///   use a::b::x;            use a::b::x as y;     -> a::b
std::vector<std::string> kernelSourceImports(std::string_view source);

/// Whether `source` defines `fn <name>(` (any generic-free definition).
bool kernelSourceDefinesFn(std::string_view source, std::string_view name);

/// Whether `source` defines `fn vertex(` whose body may modify vertex position
/// (`.pos` assignment, `pos:` literal, `set_vertex_position`, reassigning or
/// passing the `Vertex` struct to a helper, or non-passthrough return).
/// Defaults conservatively to `true` on anything other than clearly
/// varying-only / passthrough hooks; returns `false` when no `fn vertex` exists.
bool kernelSourceModifiesVertexPos(std::string_view source);

/// What a hook's vertex stage is: `kernelSourceDefinesFn(source, "vertex")`
/// and `kernelSourceModifiesVertexPos(source)`, and whether its shadow is cut
/// by an `fn opacity`, remembered per distinct
/// source, since every node given the same hook asks the same question of it.
struct KernelVertexScan {
    bool hasVertex = false;
    bool hasVertexPos = false;
    bool hasOpacity = false;
};
KernelVertexScan scanKernelVertex(const std::string& source);

/// Whether `fn <fn>(` in `source`, or a function of `source` it calls (at any
/// depth), reads a field named `field` (`x.field`): which uniforms a hook's
/// vertex stage reads. Conservative: any `.field` counts, whatever its
/// receiver. False when `source` defines no `fn <fn>`.
bool kernelFnReadsField(std::string_view source, std::string_view fn, std::string_view field);

/// `kernelFnReadsField(source, "vertex", field)`, the source read once however
/// many nodes have it for their hook and however many fields are asked after.
bool kernelVertexReadsField(const std::string& source, const std::string& field);

/// `source` with what only a fragment stage has stood in for, so a compute
/// pass can run its functions (a fragment hook baked for rays): a derivative
/// (`dpdx`, `dpdy`, `fwidth`) is zero, as at a point a pixel no wider (its
/// noise at its finest, no bump from it); a texture's `.sample(...)` is
/// `.sample_lod(..., 0.0)`, at its finest; `front_facing()` is true;
/// `frag_coord()` the origin. Comments and strings as they are.
std::string kernelSourceForCompute(std::string_view source);

}  // namespace bro::scene
