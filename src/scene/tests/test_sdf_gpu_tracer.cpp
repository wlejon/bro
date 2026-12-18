#include "scene/sdf_gpu_tracer.h"
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "scene/scene_renderer.h"

#include <bromesh/isosurface/jit/sdf_compiler.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace bro::scene;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    if (++g_failures <= 40) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

void testSpirvCompilationAndFormalAudit() {
    bromesh::SdfGraph g;
    const int s0 = g.sphere(1.2f);
    const int b0 = g.box({0.8f, 0.8f, 0.8f});
    const int tb = g.translate(b0, {0.6f, 0.2f, -0.3f});
    const int su = g.opSmoothUnion(s0, tb, 0.35f);
    const int cyl = g.cylinder(0.35f, 1.5f);
    const int sub = g.opSmoothSubtraction(su, cyl, 0.1f);
    const int tor = g.torus(1.4f, 0.2f);
    const int rot = g.rotateY(tor, 0.5f);
    const int u0 = g.opUnion(sub, rot);
    const int noise = g.noise3D({1.0f, 1.0f, 1.0f}, 0.02f);
    const int root = g.displace(u0, noise);
    g.setRoot(root);

    // 1. Grid SPIR-V shader (eval_sdf_gpu)
    const auto gridWords = SdfGpuTracer::compileGridSpirv(g, root);
    check(gridWords.size() > 32, "grid SPIR-V binary is non-empty");
    if (!gridWords.empty()) {
        check(gridWords[0] == 0x07230203u, "grid SPIR-V magic number is 0x07230203");
        check(gridWords[1] == 0x00010500u, "grid SPIR-V version is 1.5 (0x00010500)");
    }

    const auto gridAudit = SdfGpuTracer::auditSpirvBinary(gridWords);
    if (!gridAudit.ok) {
        for (const auto& d : gridAudit.diagnostics) {
            std::fprintf(stderr, "grid audit diagnostic: %s\n", d.c_str());
        }
    }
    check(gridAudit.parseOk, "grid SPIR-V binary parses cleanly");
    check(gridAudit.structuralOk, "grid SPIR-V passes structural CFG verification");
    check(gridAudit.dominanceOk, "grid SPIR-V passes SSA dominance verification");
    check(gridAudit.barriersUniform, "grid SPIR-V passes barrier uniformity verification");
    check(gridAudit.sharedBoundsOk, "grid SPIR-V passes shared-memory bounds verification");
    check(gridAudit.divSqrtOk, "grid SPIR-V passes division/sqrt safety verification");
    check(gridAudit.hazardCount == 0, "grid SPIR-V has zero static hazards");
    check(gridAudit.provenSafeDivisions == gridAudit.divisionCount,
          "grid SPIR-V proves every division/sqrt safe");
    check(gridAudit.ok, "grid SPIR-V full audit report is ok()");

    // 2. Raymarch + soft shadow + AO SPIR-V shader (trace_sdf_rays)
    SdfTraceConfig cfg;
    cfg.maxSteps = 96;
    cfg.shadowSteps = 48;
    cfg.aoSteps = 5;
    const auto rayWords = SdfGpuTracer::compileRaymarchSpirv(g, cfg, root);
    check(rayWords.size() > 64, "raymarch SPIR-V binary is non-empty");
    if (!rayWords.empty()) {
        check(rayWords[0] == 0x07230203u, "raymarch SPIR-V magic number is 0x07230203");
        check(rayWords[1] == 0x00010500u, "raymarch SPIR-V version is 1.5 (0x00010500)");
    }

    const auto rayAudit = SdfGpuTracer::auditSpirvBinary(rayWords);
    if (!rayAudit.ok) {
        for (const auto& d : rayAudit.diagnostics) {
            std::fprintf(stderr, "raymarch audit diagnostic: %s\n", d.c_str());
        }
    }
    check(rayAudit.parseOk, "raymarch SPIR-V binary parses cleanly");
    check(rayAudit.structuralOk, "raymarch SPIR-V passes structural CFG verification");
    check(rayAudit.dominanceOk, "raymarch SPIR-V passes SSA dominance verification");
    check(rayAudit.barriersUniform, "raymarch SPIR-V passes barrier uniformity verification");
    check(rayAudit.sharedBoundsOk, "raymarch SPIR-V passes shared-memory bounds verification");
    check(rayAudit.divSqrtOk, "raymarch SPIR-V passes division/sqrt safety verification");
    check(rayAudit.hazardCount == 0, "raymarch SPIR-V has zero static hazards");
    check(rayAudit.divisionCount > 0 && rayAudit.provenSafeDivisions == rayAudit.divisionCount,
          "raymarch SPIR-V proves all divisions and square roots safe");
    check(rayAudit.ok, "raymarch SPIR-V full audit report is ok()");
}

void testSphereTracingAccuracy() {
    // Analytic sphere of radius 1.5 at the origin
    bromesh::SdfGraph sphereGraph;
    sphereGraph.sphere(1.5f);

    SdfRay centerRay;
    centerRay.origin = {0.0f, 0.0f, 5.0f};
    centerRay.dir = {0.0f, 0.0f, -1.0f};
    centerRay.tMin = 0.0f;
    centerRay.tMax = 20.0f;

    SdfTraceConfig cfg;
    cfg.maxSteps = 128;
    cfg.hitEpsilon = 1e-4f;

    const SdfTraceHit hit = SdfGpuTracer::traceRay(sphereGraph, centerRay, cfg);
    check(hit.hit, "sphere-trace hits sphere of radius 1.5 from z=5");
    check(std::fabs(hit.t - 3.5f) < 1e-3f, "sphere-trace hit distance t matches analytic 3.5");
    check(std::fabs(hit.position.z - 1.5f) < 1e-3f, "sphere-trace hit position z matches 1.5");
    check(std::fabs(hit.normal.z - 1.0f) < 1e-3f &&
          std::fabs(hit.normal.x) < 1e-3f &&
          std::fabs(hit.normal.y) < 1e-3f,
          "sphere-trace normal at (0,0,1.5) is (0,0,1)");

    // Off-axis ray hitting sphere at x = 0.9, y = 0.0 -> z = sqrt(1.5^2 - 0.9^2) = 1.2
    SdfRay offAxisRay;
    offAxisRay.origin = {0.9f, 0.0f, 4.0f};
    offAxisRay.dir = {0.0f, 0.0f, -1.0f};
    offAxisRay.tMax = 20.0f;
    const SdfTraceHit offHit = SdfGpuTracer::traceRay(sphereGraph, offAxisRay, cfg);
    check(offHit.hit, "off-axis ray hits sphere at x=0.9");
    check(std::fabs(offHit.t - (4.0f - 1.2f)) < 1.5e-3f,
          "off-axis sphere hit t matches analytic 2.8");
    check(std::fabs(offHit.normal.x - (0.9f / 1.5f)) < 2e-3f &&
          std::fabs(offHit.normal.z - (1.2f / 1.5f)) < 2e-3f,
          "off-axis sphere normal matches analytic (0.6, 0, 0.8)");

    // Miss ray passing outside sphere radius
    SdfRay missRay;
    missRay.origin = {2.5f, 0.0f, 5.0f};
    missRay.dir = {0.0f, 0.0f, -1.0f};
    missRay.tMax = 20.0f;
    const SdfTraceHit missHit = SdfGpuTracer::traceRay(sphereGraph, missRay, cfg);
    check(!missHit.hit, "ray passing outside sphere misses cleanly");

    // A batch of 64 rays matches each ray traced alone
    std::vector<SdfRay> batchRays(64);
    for (int i = 0; i < 64; ++i) {
        const float u = (static_cast<float>(i % 8) - 3.5f) * 0.25f;
        const float v = (static_cast<float>(i / 8) - 3.5f) * 0.25f;
        batchRays[static_cast<size_t>(i)].origin = {u, v, 5.0f};
        batchRays[static_cast<size_t>(i)].dir = {0.0f, 0.0f, -1.0f};
        batchRays[static_cast<size_t>(i)].tMax = 20.0f;
    }
    std::vector<SdfTraceHit> batchHits;
    const bool batchOk = SdfGpuTracer::traceRays(sphereGraph, batchRays, batchHits, cfg, -1);
    check(batchOk && batchHits.size() == batchRays.size(), "traceRays produces 64 hits");

    bool allMatch = true;
    for (size_t i = 0; i < batchRays.size(); ++i) {
        const SdfTraceHit single = SdfGpuTracer::traceRay(sphereGraph, batchRays[i], cfg);
        if (single.hit != batchHits[i].hit ||
            std::fabs(single.t - batchHits[i].t) > 1e-5f) {
            allMatch = false;
            break;
        }
    }
    check(allMatch, "batched traceRays matches single-ray traceRay exactly");
}

void testConeTracedSoftShadowsAndAmbientOcclusion() {
    // Scene: floor plane at y = -1.0 and occluder sphere of radius 0.8 at (0, 0.5, 0)
    bromesh::SdfGraph g;
    const int floorNode = g.plane({0.0f, 1.0f, 0.0f}, 1.0f); // y + 1 = 0 -> y = -1
    const int sph = g.sphere(0.8f);
    const int occluder = g.translate(sph, {0.0f, 0.5f, 0.0f});
    g.opUnion(floorNode, occluder);

    const bromath::Vec3 upLight{0.0f, 1.0f, 0.0f};

    // 1. Directly beneath the sphere at (0, -0.98, 0): full umbra
    const float umbra = SdfGpuTracer::evalSoftShadow(
        g, {0.0f, -0.98f, 0.0f}, upLight, 16.0f, 0.02f, 10.0f, 64);
    check(umbra < 0.02f, "cone-traced soft shadow in umbra is near 0");

    // 2. Grazing the sphere edge at (0.85, -0.98, 0): partial penumbra (0 < s < 1)
    const float penumbra = SdfGpuTracer::evalSoftShadow(
        g, {0.85f, -0.98f, 0.0f}, upLight, 8.0f, 0.02f, 10.0f, 64);
    check(penumbra > 0.05f && penumbra < 0.95f,
          "cone-traced soft shadow in penumbra is smoothly between 0 and 1");

    // 3. Sharper k gives darker/tighter shadow at the same grazing point inside penumbra
    const float softPenumbra = SdfGpuTracer::evalSoftShadow(
        g, {0.95f, -0.98f, 0.0f}, upLight, 4.0f, 0.02f, 10.0f, 64);
    const float sharpPenumbra = SdfGpuTracer::evalSoftShadow(
        g, {0.95f, -0.98f, 0.0f}, upLight, 24.0f, 0.02f, 10.0f, 64);
    check(sharpPenumbra > softPenumbra,
          "higher shadow k produces tighter penumbra than lower shadow k");

    // 4. Far unoccluded point at (4.0, -0.98, 0): fully lit
    const float unoccluded = SdfGpuTracer::evalSoftShadow(
        g, {4.0f, -0.98f, 0.0f}, upLight, 16.0f, 0.02f, 10.0f, 64);
    check(unoccluded > 0.98f, "cone-traced soft shadow far from occluder is near 1");

    // 5. Ambient Occlusion: concave 90-degree corner between floor (y=-1) and wall (x=0)
    bromesh::SdfGraph cornerGraph;
    const int fl = cornerGraph.plane({0.0f, 1.0f, 0.0f}, 1.0f); // y = -1
    const int wall = cornerGraph.box({0.2f, 2.0f, 2.0f});       // wall around x=0
    cornerGraph.opUnion(fl, wall);

    // Point right in the concave crease (x = 0.21, y = -1.0, z = 0.0) with upward normal
    const float creaseAo = SdfGpuTracer::evalAmbientOcclusion(
        cornerGraph, {0.21f, -1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 5, 0.08f, 2.0f);
    // Point on open floor far from the wall (x = 3.0, y = -1.0, z = 0.0)
    const float openAo = SdfGpuTracer::evalAmbientOcclusion(
        cornerGraph, {3.0f, -1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 5, 0.08f, 2.0f);

    check(openAo > 0.95f, "ambient occlusion on open flat floor is near 1.0");
    check(creaseAo < 0.70f && creaseAo < openAo,
          "ambient occlusion in concave CSG crease is significantly darker than open floor");
}

void testLiveCsgParameterUpdateWithoutMeshing() {
    // Interactive CSG scene: SmoothUnion of a sphere at origin and a translated sphere
    bromesh::SdfGraph g;
    const int sA = g.sphere(1.0f);
    const int sB = g.sphere(1.0f);
    const int transB = g.translate(sB, {2.5f, 0.0f, 0.0f});
    const int blendRoot = g.opSmoothUnion(sA, transB, 0.05f);

    // Ray aimed at the midpoint (1.25, 0, 4) -> (0, 0, -1)
    SdfRay midRay;
    midRay.origin = {1.25f, 0.0f, 4.0f};
    midRay.dir = {0.0f, 0.0f, -1.0f};
    midRay.tMax = 15.0f;

    SdfTraceConfig cfg;
    cfg.maxSteps = 128;
    cfg.hitEpsilon = 1e-4f;

    // Initially, spheres of radius 1.0 at x=0 and x=2.5 have a gap around x=1.25
    const SdfTraceHit beforeHit = SdfGpuTracer::traceRay(g, midRay, cfg, blendRoot);
    check(!beforeHit.hit, "midpoint ray initially misses separated spheres (gap at x=1.25)");

    // Mutate Translate node in-place to move second sphere to x=1.4 and widen SmoothUnion k=0.6
    // without any Marching Cubes triangle extraction!
    const bool updatedTrans = SdfGpuTracer::updateNodeParams(g, transB, 1.4f, 0.0f, 0.0f, 0.0f);
    const bool updatedBlend = SdfGpuTracer::updateNodeParams(g, blendRoot, 0.6f, 0.0f, 0.0f, 0.0f);
    check(updatedTrans && updatedBlend, "updateNodeParams mutates CSG graph nodes in-place");

    const SdfTraceHit afterHit = SdfGpuTracer::traceRay(g, midRay, cfg, blendRoot);
    check(afterHit.hit, "midpoint ray immediately hits smooth-blended CSG bridge after live update");
    check(afterHit.t > 2.5f && afterHit.t < 3.6f,
          "live-updated CSG bridge hit distance is physically accurate");

    // Recompile raymarch SPIR-V after parameter mutation and verify zero hazards
    const auto updatedSpirv = SdfGpuTracer::compileRaymarchSpirv(g, cfg, blendRoot);
    const auto updatedAudit = SdfGpuTracer::auditSpirvBinary(updatedSpirv);
    check(updatedAudit.ok && updatedAudit.hazardCount == 0,
          "recompiled SPIR-V after live CSG parameter update passes formal audit");
}

void testVulkanGpuComputeExecution() {
    // Build a CSG scene with floor + smooth-union sphere/box
    bromesh::SdfGraph g;
    const int floorNode = g.plane({0.0f, 1.0f, 0.0f}, 1.0f);
    const int sph = g.sphere(1.0f);
    const int bx = g.box({0.7f, 0.7f, 0.7f});
    const int tbx = g.translate(bx, {0.5f, 0.2f, 0.0f});
    const int csgObj = g.opSmoothUnion(sph, tbx, 0.25f);
    const int root = g.opUnion(floorNode, csgObj);
    g.setRoot(root);

    // 1. 3D Grid evaluation on Vulkan GPU vs the graph's distance function
    const bromath::AABB3 bounds{{-2.0f, -2.0f, -2.0f}, {2.0f, 2.0f, 2.0f}};
    std::vector<float> gpuField;
    const bool gridOk = SdfGpuTracer::evaluateGrid(g, 16, 16, 16, bounds, gpuField, root);
    check(gridOk && gpuField.size() == 16 * 16 * 16, "evaluateGrid produces 16x16x16 SDF grid");

    const auto cpuVol = bromesh::JitSdfCompiler::instance().evaluateVolume(g, 16, 16, 16, bounds, root, false);
    float maxGridDiff = 0.0f;
    for (size_t i = 0; i < gpuField.size() && i < cpuVol.field.size(); ++i) {
        maxGridDiff = std::max(maxGridDiff, std::fabs(gpuField[i] - cpuVol.field[i]));
    }
    check(maxGridDiff < 1e-4f, "Vulkan GPU grid evaluation matches CPU reference within 1e-4");

    // 2. Raymarching + soft shadows + AO on Vulkan GPU: hits on the surface with
    // the field's normal there, shadow and AO in range
    std::vector<SdfRay> rays(36);
    for (int i = 0; i < 36; ++i) {
        const float u = (static_cast<float>(i % 6) - 2.5f) * 0.4f;
        const float v = (static_cast<float>(i / 6) - 2.5f) * 0.4f;
        rays[static_cast<size_t>(i)].origin = {u, v + 0.5f, 4.5f};
        rays[static_cast<size_t>(i)].dir = {0.0f, -0.15f, -1.0f};
        rays[static_cast<size_t>(i)].tMax = 20.0f;
    }

    SdfTraceConfig cfg;
    cfg.maxSteps = 128;
    cfg.shadowSteps = 48;
    cfg.aoSteps = 5;

    std::vector<SdfTraceHit> gpuHits;
    const bool raysOk = SdfGpuTracer::traceRays(g, rays, gpuHits, cfg, root);
    check(raysOk && gpuHits.size() == rays.size(), "traceRays produces 36 hit records");
    check(SdfGpuTracer::cachedVulkanPipelineCount() >= 2,
          "the pipeline cache holds the compiled grid + raymarch pipelines");

    int hits = 0;
    bool surfaceOk = true;
    for (size_t i = 0; i < gpuHits.size(); ++i) {
        const SdfTraceHit& h = gpuHits[i];
        if (!h.hit) continue;
        ++hits;
        const bromath::Vec3 n = SdfGpuTracer::evalNormal(g, h.position, cfg.normalEpsilon, root);
        if (std::fabs(h.distance) > 1e-3f ||
            std::fabs(h.normal.x - n.x) > 5e-3f ||
            std::fabs(h.normal.y - n.y) > 5e-3f ||
            std::fabs(h.normal.z - n.z) > 5e-3f ||
            h.softShadow < 0.0f || h.softShadow > 1.0f ||
            h.ambientOcclusion < 0.0f || h.ambientOcclusion > 1.0f) {
            surfaceOk = false;
            break;
        }
    }
    check(hits > 0, "some GPU rays hit the CSG scene");
    check(surfaceOk, "GPU hits lie on the surface with its normal; soft shadow & AO in [0, 1]");

    // 3. GPU extractMesh (Marching Cubes & Surface Nets) + growing scratch buffer reuse
    bool mcUsedGpu = false;
    const bromesh::MeshData mcMesh = SdfGpuTracer::extractMesh(
        g, 24, 24, 24, bounds, false, 0.0f, true, true, root, &mcUsedGpu);
    check(mcUsedGpu, "extractMesh Marching Cubes executes on Vulkan GPU");
    check(mcMesh.vertexCount() > 0 && mcMesh.hasNormals(),
          "extractMesh Marching Cubes produces non-empty mesh with normals");
    bool mcBoundsOk = true;
    for (size_t i = 0; i < mcMesh.positions.size(); i += 3) {
        if (mcMesh.positions[i] < bounds.min.x - 0.1f || mcMesh.positions[i] > bounds.max.x + 0.1f ||
            mcMesh.positions[i + 1] < bounds.min.y - 0.1f || mcMesh.positions[i + 1] > bounds.max.y + 0.1f ||
            mcMesh.positions[i + 2] < bounds.min.z - 0.1f || mcMesh.positions[i + 2] > bounds.max.z + 0.1f) {
            mcBoundsOk = false;
            break;
        }
    }
    check(mcBoundsOk, "extractMesh Marching Cubes vertices lie within bounds");

    bool snUsedGpu = false;
    const bromesh::MeshData snMesh = SdfGpuTracer::extractMesh(
        g, 20, 20, 20, bounds, true, 0.0f, true, true, root, &snUsedGpu);
    check(snUsedGpu, "extractMesh Surface Nets executes on Vulkan GPU");
    check(snMesh.vertexCount() > 0 && snMesh.hasNormals(),
          "extractMesh Surface Nets produces non-empty mesh with normals");

    // Larger ray batch (64 rays vs previous 36) exercises high-water scratch buffer growth/reuse
    std::vector<SdfRay> largeRays(64);
    for (int i = 0; i < 64; ++i) {
        const float u = (static_cast<float>(i % 8) - 3.5f) * 0.3f;
        const float v = (static_cast<float>(i / 8) - 3.5f) * 0.3f;
        largeRays[static_cast<size_t>(i)].origin = {u, v + 0.5f, 4.5f};
        largeRays[static_cast<size_t>(i)].dir = {0.0f, -0.15f, -1.0f};
        largeRays[static_cast<size_t>(i)].tMax = 20.0f;
    }
    std::vector<SdfTraceHit> largeHits;
    check(SdfGpuTracer::traceRays(g, largeRays, largeHits, cfg, root) && largeHits.size() == 64,
          "traceRays succeeds after growing pooled scratch buffers");

    // 4. MSL codegen for both grid and raymarch + raymarch SPIR-V cache hit determinism
    const std::string gridMsl = SdfGpuTracer::compileGridMsl(g, root);
    const std::string rayMsl = SdfGpuTracer::compileRaymarchMsl(g, cfg, root);
    check(gridMsl.find("#include <metal_stdlib>") != std::string::npos &&
          gridMsl.find("eval_sdf_gpu") != std::string::npos,
          "compileGridMsl produces Metal compute shader");
    check(rayMsl.find("#include <metal_stdlib>") != std::string::npos &&
          rayMsl.find("trace_sdf_rays") != std::string::npos,
          "compileRaymarchMsl produces Metal raymarch compute shader");
    const auto spvA = SdfGpuTracer::compileRaymarchSpirv(g, cfg, root);
    const auto spvB = SdfGpuTracer::compileRaymarchSpirv(g, cfg, root);
    check(!spvA.empty() && spvA == spvB, "compileRaymarchSpirv hits cache deterministically");

    // 5. Custom SDF expression GPU lowering: sin, cos, and signed negative division
    bromesh::SdfGraph exprGraph;
    const int exprRoot = exprGraph.customExpr("sin(x) + cos(y) + z / -2.0");
    exprGraph.setRoot(exprRoot);
    const auto exprSpv = SdfGpuTracer::compileGridSpirv(exprGraph, exprRoot);
    check(exprSpv.size() > 32, "customExpr sin/cos/div SPIR-V compiles");
    const auto exprAudit = SdfGpuTracer::auditSpirvBinary(exprSpv);
    check(exprAudit.ok, "customExpr sin/cos/div SPIR-V passes formal audit");

    const bromath::AABB3 exprBounds{{-2.0f, -2.0f, -2.0f}, {2.0f, 2.0f, 2.0f}};
    std::vector<float> exprGpuGrid;
    const bool exprGpuOk = SdfGpuTracer::evaluateGrid(exprGraph, 8, 8, 8, exprBounds, exprGpuGrid, exprRoot);
    check(exprGpuOk && exprGpuGrid.size() == 8 * 8 * 8, "customExpr evaluateGrid executes on Vulkan GPU");
    const auto exprCpuVol = bromesh::JitSdfCompiler::instance().evaluateVolume(exprGraph, 8, 8, 8, exprBounds, exprRoot, false);
    float exprMaxDiff = 0.0f;
    for (size_t i = 0; i < exprGpuGrid.size() && i < exprCpuVol.field.size(); ++i) {
        exprMaxDiff = std::max(exprMaxDiff, std::fabs(exprGpuGrid[i] - exprCpuVol.field[i]));
    }
    check(exprMaxDiff < 1e-3f, "customExpr GPU grid matches CPU sin(x) + cos(y) + z / -2.0 (maxDiff=" + std::to_string(exprMaxDiff) + ")");
}

} // namespace

int main() {
    // The engine's device, as the tracer finds it in a running engine: the
    // default context, with a frame begun (Engine::beginGpuFrame).
    bro::render::VulkanContextConfig cfg;
    cfg.headless = true;
    cfg.enableValidation = true;
    bro::render::VulkanContext context(cfg);
    if (!context.init()) {
        std::fprintf(stderr, "Failed to initialize headless Vulkan context!\n");
        return 1;
    }
    SceneRenderer::setDefaultVulkanContext(&context);
    context.frames().beginFrame();

    testSpirvCompilationAndFormalAudit();
    testSphereTracingAccuracy();
    testConeTracedSoftShadowsAndAmbientOcclusion();
    testLiveCsgParameterUpdateWithoutMeshing();
    testVulkanGpuComputeExecution();

    SdfGpuTracer::releasePipelines();
    SceneRenderer::setDefaultVulkanContext(nullptr);
    check(bro::render::vulkanValidationErrorCount() == 0, "no Vulkan validation errors");

    std::printf("bro_sdf_gpu_tracer_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
