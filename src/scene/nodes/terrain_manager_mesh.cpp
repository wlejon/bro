#include "scene/nodes/terrain_manager.h"
#include "scene/scene_graph.h"
#include "scene/nodes/mesh_node.h"
#include "util/log.h"

#include <bromesh/primitives/primitives.h>
#include <bromesh/manipulation/normals.h>
#include <bromesh/voxel/voxel_chunk.h>

#include <brokernel/brokernel.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>

namespace bro::scene {

using bromath::Vec3;
using bromath::Quat;

namespace {

// The built-in height generator: three simplex FBm fields (the detail noise,
// the continental amplitude modulation, the mountain ridges) sampled at
// off + index * step, each field with its own offset, step and seed, then
// combined into a height. brokernel's CPU build of std::noise, so a chunk's
// heights come from the same noise the kernels and shaders use.
constexpr const char* kTerrainHeightsSource = R"(
import std::noise::*;

@kernel @cpu @grid(2)
fn terrain_heights(g: grid<2>, out: write_store<f32, 2>,
                   off_x: f32, off_z: f32, step: f32, seed: i32,
                   octaves: i32, gain: f32, lacunarity: f32, inv_amp: f32,
                   base_height: f32, height_amp: f32,
                   c_on: i32, c_off_x: f32, c_off_z: f32, c_step: f32, c_seed: i32,
                   c_min: f32, c_max: f32,
                   m_on: i32, m_off_x: f32, m_off_z: f32, m_step: f32, m_seed: i32,
                   m_octaves: i32, m_inv_amp: f32, m_amp: f32) {
    let ix = g.x() as f32;
    let iz = g.y() as f32;

    let raw = fbm_simplex<f32, 2>(vec2<f32>(off_x + ix * step, off_z + iz * step),
                                  octaves, lacunarity, gain, 0.0, seed);
    // Normalised but not clamped: the full height range is kept.
    let t = (raw * inv_amp + 1.0) * 0.5;

    // Continental modulation scales the amplitude regionally.
    var amp_scale: f32 = 1.0;
    if (c_on != 0) {
        let cn = fbm_simplex<f32, 2>(vec2<f32>(c_off_x + ix * c_step, c_off_z + iz * c_step),
                                     3, 2.0, 0.5, 0.0, c_seed);
        amp_scale = c_min + clamp(cn * 0.5 + 0.5, 0.0, 1.0) * (c_max - c_min);
    }

    var h = base_height + (t - 0.5) * 2.0 * height_amp * amp_scale;

    // Mountain ridges, gated by the continental field: they rise only where
    // the amplitude scale is high, the gate squared to sharpen it.
    if (m_on != 0) {
        let mn = fbm_simplex<f32, 2>(vec2<f32>(m_off_x + ix * m_step, m_off_z + iz * m_step),
                                     m_octaves, 2.0, 0.5, 0.0, m_seed) * m_inv_amp;
        let ridge = 1.0 - abs(mn);
        var gate = clamp((amp_scale - c_min) / max(c_max - c_min, 0.01), 0.0, 1.0);
        gate = gate * gate;
        h += ridge * m_amp * gate;
    }

    out[g.x(), g.y()] = h;
}
)";

// The compiled kernel, made once (null when it would not build).
const brokernel::CompiledKernel* terrainHeightsKernel() {
    static std::once_flag s_once;
    static std::unique_ptr<brokernel::CompileResult> s_result;
    static const brokernel::CompiledKernel* s_kernel = nullptr;
    std::call_once(s_once, [] {
        brokernel::Compiler compiler;
        brokernel::CompileOptions opts;
        opts.entry_name = "terrain_heights";
        opts.emit_spirv = false;
        s_result = std::make_unique<brokernel::CompileResult>(
            compiler.compile_source(kTerrainHeightsSource, "terrain_heights.bk", opts));
        const brokernel::CompiledKernel* k =
            s_result->ok ? s_result->find_kernel("terrain_heights") : nullptr;
        if (!k || !k->has_cpu_build()) {
            LOG_ERROR("terrain: the height kernel did not build: %s",
                      !s_result->ok ? s_result->error_message().c_str()
                      : k            ? k->cpu_error().c_str()
                                     : "no terrain_heights kernel");
            return;
        }
        s_kernel = k;
    });
    return s_kernel;
}

// The sum of an FBm's octave amplitudes, at least 1: what divides its output
// to bring it near [-1, 1].
float fbmAmplitude(int octaves, float gain) {
    float amp = 0.0f;
    float g = 1.0f;
    for (int i = 0; i < octaves; i++) {
        amp += g;
        g *= gain;
    }
    return std::max(amp, 1.0f);
}

} // namespace

// -------------------------------------------------------------------------
// Heightmap generation (noise → height values, LOD-aware)
// -------------------------------------------------------------------------

void TerrainManager::generateHeightmap(ChunkEntry& entry, int cx, int cz, int lod) {
    int gridW = config_.chunkSizeX + 1;
    int gridH = config_.chunkSizeZ + 1;
    int paddedW = gridW + 2;
    int paddedH = gridH + 2;
    size_t count = static_cast<size_t>(gridW) * gridH;
    size_t paddedCount = static_cast<size_t>(paddedW) * paddedH;
    entry.heightmap.resize(count);
    entry.heightmapPadded.resize(paddedCount);

    float effCellSize = lodCellSize(lod);

    // The interior grid is strictly derived from the padded one: row z is the
    // padded row z+1, offset one column in. Both the provider path and the noise
    // path below end with this.
    auto copyInterior = [&]() {
        for (int z = 0; z < gridH; z++) {
            std::memcpy(entry.heightmap.data() + static_cast<size_t>(z) * gridW,
                        entry.heightmapPadded.data()
                            + static_cast<size_t>(z + 1) * paddedW + 1,
                        sizeof(float) * gridW);
        }
    };

    // An external height source pre-empts the built-in generator entirely.
    // Returning false falls through to the noise below, so a provider can serve
    // only the chunks it has data for.
    if (heightSource_) {
        const float worldX0 =
            config_.origin.x + (static_cast<float>(cx) * config_.chunkSizeX - 1.0f) * effCellSize;
        const float worldZ0 =
            config_.origin.z + (static_cast<float>(cz) * config_.chunkSizeZ - 1.0f) * effCellSize;
        if (heightSource_(cx, cz, lod, entry.heightmapPadded.data(),
                          paddedW, paddedH, effCellSize, worldX0, worldZ0)) {
            copyInterior();
            return;
        }
    }

    // Sample the noise fields over a 1-voxel-wider grid on every side. The
    // outer ring is shared with the neighbouring chunks' boundary rows, which
    // lets heightmapGrid and greedyMesh produce seam-free normals and faces
    // at chunk edges.
    //
    // Each noise field has its own world-space step, so the skirt offset is
    // field-specific (shift the origin back by one step).
    auto fieldOffset = [&](float step, int chunk, int chunkSize) {
        return chunk * chunkSize * step - step;
    };
    const float step = effCellSize * config_.noiseFrequency;
    const float cstep = effCellSize * config_.continentFrequency;
    const float mstep = effCellSize * config_.mountainFrequency;
    const bool continentOn = config_.continentFrequency > 0.0f;
    const bool mountainOn = config_.mountainFrequency > 0.0f;

    const brokernel::CompiledKernel* k = terrainHeightsKernel();
    std::string err;
    if (!k || !k->dispatch_cpu(
            brokernel::GridShape(static_cast<uint32_t>(paddedW), static_cast<uint32_t>(paddedH)),
            {brokernel::KernelArg::store(entry.heightmapPadded),
             fieldOffset(step, cx, config_.chunkSizeX), fieldOffset(step, cz, config_.chunkSizeZ),
             step, config_.seed, config_.noiseOctaves, config_.noiseGain, config_.noiseLacunarity,
             1.0f / fbmAmplitude(config_.noiseOctaves, config_.noiseGain),
             config_.baseHeight, config_.heightAmplitude,
             static_cast<int32_t>(continentOn),
             fieldOffset(cstep, cx, config_.chunkSizeX), fieldOffset(cstep, cz, config_.chunkSizeZ),
             cstep, config_.seed + 7777, config_.continentMin, config_.continentMax,
             static_cast<int32_t>(mountainOn),
             fieldOffset(mstep, cx, config_.chunkSizeX), fieldOffset(mstep, cz, config_.chunkSizeZ),
             mstep, config_.seed + 55555, config_.mountainOctaves,
             1.0f / fbmAmplitude(config_.mountainOctaves, 0.5f), config_.mountainAmplitude},
            nullptr, &err)) {
        if (k) LOG_ERROR("terrain: the height kernel failed: %s", err.c_str());
        std::fill(entry.heightmapPadded.begin(), entry.heightmapPadded.end(), config_.baseHeight);
    }

    // Copy the interior region into the plain heightmap for gameplay queries.
    copyInterior();
}

// -------------------------------------------------------------------------
// Curvature — applied to mesh vertices (not heightmap) so colors stay correct
// -------------------------------------------------------------------------

// Map a flat-plane point onto the sphere surface.
// Sphere center is at (0, -R, 0), so the surface at the "north pole" is the origin.
// Returns world-space position with sphere center offset applied.
Vec3 TerrainManager::sphereAnchor(float flatX, float flatZ) const {
    float R = config_.planetRadius;
    float lon = flatX / R;
    float lat = flatZ / R;
    Quat q = bromath::qmul(bromath::qaxisAngle({0, 0, 1}, -lon), bromath::qaxisAngle({1, 0, 0}, lat));
    Vec3 p = bromath::qrotate(q, {0, R, 0});
    return {p.x, p.y - R, p.z};
}

void TerrainManager::applyCurvatureToMesh(bromesh::MeshData& mesh,
                                           float chunkCenterX, float chunkCenterZ) const {
    if (config_.planetRadius <= 0.0f) return;
    float R = config_.planetRadius;
    size_t vertCount = mesh.vertexCount();

    Vec3 anchor = sphereAnchor(chunkCenterX, chunkCenterZ);

    for (size_t i = 0; i < vertCount; i++) {
        float localX = mesh.positions[i * 3 + 0];
        float h      = mesh.positions[i * 3 + 1];
        float localZ = mesh.positions[i * 3 + 2];

        // Map each vertex onto the sphere and express relative to anchor
        float lon = (chunkCenterX + localX) / R;
        float lat = (chunkCenterZ + localZ) / R;
        Quat q = bromath::qmul(bromath::qaxisAngle({0, 0, 1}, -lon), bromath::qaxisAngle({1, 0, 0}, lat));
        Vec3 spherePos = bromath::qrotate(q, {0, R + h, 0});

        mesh.positions[i * 3 + 0] = spherePos.x - anchor.x;
        mesh.positions[i * 3 + 1] = (spherePos.y - R) - anchor.y;
        mesh.positions[i * 3 + 2] = spherePos.z - anchor.z;
    }
}

// -------------------------------------------------------------------------
// Vertex coloring helpers
// -------------------------------------------------------------------------

void TerrainManager::colorizeByHeight(bromesh::MeshData& mesh) {
    size_t vertCount = mesh.vertexCount();
    mesh.colors.resize(vertCount * 4);

    auto samplePalette = [&](int matID, float& r, float& g, float& b) {
        int matCount = static_cast<int>(config_.palette.size() / 4);
        if (matID < 0 || matID >= matCount) { r = g = b = 0.5f; return; }
        int off = matID * 4;
        r = config_.palette[off];
        g = config_.palette[off + 1];
        b = config_.palette[off + 2];
    };

    float seaF = static_cast<float>(config_.seaLevel);
    float grassTop = seaF + config_.heightAmplitude * 0.6f;
    float stoneBot = seaF + config_.heightAmplitude * 0.85f;

    for (size_t i = 0; i < vertCount; i++) {
        float y = mesh.positions[i * 3 + 1];
        float r, g, b;

        if (y <= seaF) {
            samplePalette(5, r, g, b);
        } else if (y <= grassTop) {
            float t = (y - seaF) / std::max(grassTop - seaF, 0.01f);
            float gr, gg, gb, dr, dg, db;
            samplePalette(1, gr, gg, gb);
            samplePalette(2, dr, dg, db);
            r = gr + (dr - gr) * t * t;
            g = gg + (dg - gg) * t * t;
            b = gb + (db - gb) * t * t;
        } else if (y <= stoneBot) {
            float t = (y - grassTop) / std::max(stoneBot - grassTop, 0.01f);
            float dr, dg, db, sr, sg, sb;
            samplePalette(2, dr, dg, db);
            samplePalette(3, sr, sg, sb);
            r = dr + (sr - dr) * t;
            g = dg + (sg - dg) * t;
            b = db + (sb - db) * t;
        } else {
            samplePalette(3, r, g, b);
        }

        float ny = mesh.normals.empty() ? 1.0f : mesh.normals[i * 3 + 1];
        float shade = 0.7f + 0.3f * std::max(ny, 0.0f);
        mesh.colors[i * 4 + 0] = r * shade;
        mesh.colors[i * 4 + 1] = g * shade;
        mesh.colors[i * 4 + 2] = b * shade;
        mesh.colors[i * 4 + 3] = 1.0f;
    }
}

// -------------------------------------------------------------------------
// Mesh building — mode-aware, LOD-aware
// -------------------------------------------------------------------------

void TerrainManager::buildChunkMesh(ChunkEntry& entry, int cx, int cz, int lod) {
    auto* g = graph();
    if (!g) return;   // graph reclaimed with its canvas — nothing to mesh into
    if (entry.heightmap.empty()) return;

    int gridW = config_.chunkSizeX + 1;
    int gridH = config_.chunkSizeZ + 1;
    float effCellSize = lodCellSize(lod);

    bromesh::MeshData mesh;

    int paddedW = gridW + 2;

    switch (config_.meshMode) {
    default:
    case 0: {
        mesh = bromesh::heightmapGrid(entry.heightmapPadded.data(),
                                      gridW, gridH, effCellSize, /*border=*/1);
        break;
    }
    case 1: {
        mesh = bromesh::heightmapGrid(entry.heightmapPadded.data(),
                                      gridW, gridH, effCellSize, /*border=*/1);
        mesh = bromesh::computeFlatNormals(mesh);
        break;
    }
    case 2: {
        float step = std::max(config_.terraceStep, 0.25f);
        // Scale terrace step with LOD, but cap to avoid giant flat mesas
        if (lod > 0) {
            float scale = lodCellSize(lod) / config_.cellSize;
            step *= std::sqrt(scale);  // sqrt scaling instead of linear
        }
        // Quantize the padded heightmap so the boundary skirt is quantized to
        // the same steps as the interior — critical for flat seams to line up.
        std::vector<float> quantized(entry.heightmapPadded.size());
        for (size_t i = 0; i < entry.heightmapPadded.size(); i++) {
            quantized[i] = std::floor(entry.heightmapPadded[i] / step) * step;
        }
        mesh = bromesh::heightmapGrid(quantized.data(),
                                      gridW, gridH, effCellSize, /*border=*/1);
        mesh = bromesh::computeFlatNormals(mesh);
        break;
    }
    case 3: {
        int sizeX = config_.chunkSizeX;
        int sizeZ = config_.chunkSizeZ;

        // Size Y to the tallest column across the padded grid so neighbour
        // skirt voxels (which participate in visibility) still fit.
        float maxH = 0.0f;
        for (float h : entry.heightmapPadded) maxH = std::max(maxH, h);
        int sizeY = std::max(static_cast<int>(maxH) + 2, 4);

        // Build a voxel grid with a 1-voxel X/Z halo filled from the padded
        // heightmap so greedyMesh sees the neighbour's boundary column as a
        // solid wall and suppresses the inner face — no double-sided seam.
        int paddedX = sizeX + 2;
        int paddedZ = sizeZ + 2;
        bromesh::VoxelChunk voxels(paddedX, sizeY, paddedZ, effCellSize);
        voxels.fill(0);

        float seaF = static_cast<float>(config_.seaLevel);
        for (int pz = 0; pz < paddedZ; pz++) {
            for (int px = 0; px < paddedX; px++) {
                float fh = entry.heightmapPadded[pz * paddedW + px];
                int h = static_cast<int>(fh);
                if (h < 1) h = 1;
                if (h >= sizeY) h = sizeY - 1;

                for (int y = 0; y <= h && y < sizeY; y++) {
                    uint8_t mat;
                    if (y == 0)          mat = 4;
                    else if (y == h)     mat = (h <= (int)seaF) ? 5 : 1;
                    else if (y >= h - 3) mat = (h <= (int)seaF) ? 5 : 2;
                    else                 mat = 3;
                    voxels.setVoxel(px, y, pz, mat);
                }
            }
        }
        voxels.markDirty();

        mesh = voxels.buildMesh(
            config_.palette.empty() ? nullptr : config_.palette.data(),
            static_cast<int>(config_.palette.size() / 4),
            /*borderX=*/1, /*borderY=*/0, /*borderZ=*/1);

        if (!entry.meshNode) {
            entry.meshNode = g->createMesh("terrain-chunk");
            g->root()->addChild(entry.meshNode);
        }
        if (mesh.positions.empty()) {
            nodeToChunk_.erase(entry.meshNode);
            g->destroyNode(entry.meshNode);
            entry.meshNode = nullptr;
            return;
        }
        entry.meshNode->setMesh(std::move(mesh));

        float chunkW = config_.chunkSizeX * effCellSize;
        float chunkD = config_.chunkSizeZ * effCellSize;
        entry.meshNode->setPosition({
            config_.origin.x + cx * chunkW,
            config_.origin.y,
            config_.origin.z + cz * chunkD});
        nodeToChunk_[entry.meshNode] = {cx, cz, lod};
        return;
    }
    }

    // --- Common path for heightmap-based modes (0, 1, 2) ---
    if (mesh.positions.empty()) return;

    // Colorize BEFORE curvature so colors reflect true elevation, not curved Y
    colorizeByHeight(mesh);

    // Apply curvature to mesh vertices for LOD > 0
    float chunkW = config_.chunkSizeX * effCellSize;
    float chunkD = config_.chunkSizeZ * effCellSize;
    float centerX = cx * chunkW + chunkW * 0.5f;
    float centerZ = cz * chunkD + chunkD * 0.5f;

    // Compute mesh node position (flat or on sphere), then offset by origin
    Vec3 meshPos = {config_.origin.x + centerX, config_.origin.y, config_.origin.z + centerZ};

    if (lod > 0 && config_.planetRadius > 0.0f) {
        Vec3 anchor = sphereAnchor(centerX, centerZ);
        meshPos = {config_.origin.x + anchor.x,
                   config_.origin.y + anchor.y,
                   config_.origin.z + anchor.z};

        applyCurvatureToMesh(mesh, centerX, centerZ);
    }

    if (!entry.meshNode) {
        entry.meshNode = g->createMesh("terrain-chunk");
        g->root()->addChild(entry.meshNode);
    }

    entry.meshNode->setMesh(std::move(mesh));
    entry.meshNode->setPosition(meshPos);

    if (lod == 0) {
        entry.meshNode->setDepthBias(-1.0f, -1.0f);
        entry.meshNode->setNearClipDist(0.0f);
    } else {
        // Clip this LOD's fragments where the finer LOD covers
        float finerCoverage = lodChunkWorldSize(lod - 1) * lodLoadRadius(lod - 1);
        entry.meshNode->setNearClipDist(finerCoverage * 0.9f);
    }

    nodeToChunk_[entry.meshNode] = {cx, cz, lod};
}

} // namespace bro::scene
