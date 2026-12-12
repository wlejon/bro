#pragma once
// Zero-copy / SIMD bridges connecting bro.table & Timeline to GPU SharedBuffers,
// InstancedMeshNode, and GaussianSplatNode.

#include "embed/embed.h"
#include "embed/embed_object_builder.h"

#include <brotable/table.h>

namespace bro::bronze_host {

bronze::Value exportSnapshotToTensor(const brotable::TableSnapshot& snap,
                                     bronze::Value colsArg,
                                     bronze::Value optsArg);

void attachTableEcsMembers(bronze::embed::ObjectBuilder& proto);
void attachSnapshotEcsMembers(bronze::embed::ObjectBuilder& proto);
void attachTimelineEcsMembers(bronze::embed::ObjectBuilder& proto);

}  // namespace bro::bronze_host
