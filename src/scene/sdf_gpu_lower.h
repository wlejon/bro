#pragma once

#include <bromesh/isosurface/sdf_graph.h>

#if defined(BROMESH_HAS_BRASS_JIT)
#include <brass/codegen/sdf_builder.hpp>

namespace bro::scene {

brass::Value* safeSqrt(brass::codegen::SdfKernelBuilder& kb, brass::Value* v);
brass::Value* safeLength2(brass::codegen::SdfKernelBuilder& kb, brass::Value* a, brass::Value* b);
brass::Value* safeLength3(brass::codegen::SdfKernelBuilder& kb, brass::Value* a, brass::Value* b, brass::Value* c);
brass::Value* lowerSdfNodeSpirv(brass::codegen::SdfKernelBuilder& kb,
                                const bromesh::SdfGraph& graph, int nodeId,
                                brass::Value* x, brass::Value* y, brass::Value* z);

} // namespace bro::scene
#endif
