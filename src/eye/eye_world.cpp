#include "eye/eye_world.h"
#include "eye/eye_color.h"
#include "eye/eye_motion.h"

#include "engine/audio_acoustics.h"
#include "engine/audio_emitter_manager.h"
#include "engine/engine.h"
#include "scene/debug_views.h"
#include "scene/nodes/light_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "scene/vulkan/frame/scene_view_inspect.h"

#include <broaudio/ear/ear.h>
#include <broaudio/ear/spatial.h>
#include <broaudio/engine.h>
#include <bromath/vec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace bro::eye {

namespace {

constexpr double kRadToDeg = 180.0 / std::numbers::pi;

void pushIssue(EyeWorldResult& res, const char* severity, const char* kind,
               const std::string& msg, const EyeRect& bounds = {}, double value = 0.0) {
    EyeIssue iss;
    iss.severity = severity;
    iss.kind = kind;
    iss.message = msg;
    iss.rect = bounds;
    iss.hasSpatial = true;
    iss.value = value;
    if (iss.severity == "error") ++res.errorCount;
    else if (iss.severity == "warning") ++res.warningCount;
    res.issues.push_back(std::move(iss));
}

double srgbToLinY(uint8_t r, uint8_t g, uint8_t b) {
    auto lin = [](uint8_t c) -> double {
        const double s = c / 255.0;
        return s <= 0.04045 ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b);
}

bool unprojectWorld(const scene::vk::InspectCamera& cam, int x, int y, int w, int h, float d,
                    double outW[3]) {
    if (!(d > 1e-7f) || w <= 0 || h <= 0) return false;
    const double cx = 2.0 * (x + 0.5) / w - 1.0;
    const double cy = 2.0 * (y + 0.5) / h - 1.0;
    const bromath::Mat4& ip = cam.invProj;
    double v[4];
    for (int r = 0; r < 4; ++r) {
        v[r] = ip.at(r, 0) * cx + ip.at(r, 1) * cy + ip.at(r, 2) * d + ip.at(r, 3);
    }
    if (!(std::abs(v[3]) > 1e-12)) return false;
    const double vx = v[0] / v[3], vy = v[1] / v[3], vz = v[2] / v[3];
    for (int c = 0; c < 3; ++c) {
        outW[c] = cam.eye[c] + cam.relView.at(0, c) * vx + cam.relView.at(1, c) * vy + cam.relView.at(2, c) * vz;
    }
    return true;
}

const char* envLabel(engine::AcousticEnvironment e) {
    switch (e) {
    case engine::AcousticEnvironment::Interior: return "interior";
    case engine::AcousticEnvironment::StreetCanyon: return "street_canyon";
    case engine::AcousticEnvironment::Canopy: return "canopy";
    default: return "open";
    }
}

void analyzeRadiometry(scene::SceneGraph& graph, engine::Engine* eng,
                       const std::vector<uint8_t>& beauty, const std::vector<float>& depth,
                       const scene::vk::InspectCamera& cam, int w, int h,
                       EyeWorldResult& res) {
    auto& rad = res.radiometry;
    rad.analyzed = true;
    const size_t totalPx = static_cast<size_t>(w) * h;
    size_t skyCount = 0;
    std::vector<double> surfL;
    surfL.reserve(totalPx / 2);

    std::vector<float> linY(totalPx, 0.0f);
    for (size_t i = 0; i < totalPx; ++i) {
        const uint8_t* p = &beauty[i * 4];
        linY[i] = static_cast<float>(srgbToLinY(p[0], p[1], p[2]));
        if (!(depth[i] > 1e-7f)) {
            ++skyCount;
        } else {
            surfL.push_back(color::srgbToOklab(p[0], p[1], p[2]).L);
        }
    }

    rad.skyRatio = static_cast<double>(skyCount) / std::max<size_t>(1, totalPx);
    if (!surfL.empty()) {
        double sumL = 0.0;
        for (double v : surfL) sumL += v;
        rad.surfaceMeanL = sumL / static_cast<double>(surfL.size());
        const size_t p05Idx = (surfL.size() * 5) / 100;
        std::nth_element(surfL.begin(), surfL.begin() + p05Idx, surfL.end());
        rad.unlitShadowFloor = surfL[p05Idx];
    }

    // Isolated firefly detection on non-sky pixels (>6x 3x3 neighborhood median).
    size_t fireflyCount = 0;
    size_t testedSurf = 0;
    float neigh[8];
    for (int y = 1; y + 1 < h; ++y) {
        for (int x = 1; x + 1 < w; ++x) {
            const size_t idx = static_cast<size_t>(y) * w + x;
            if (!(depth[idx] > 1e-7f)) continue;
            ++testedSurf;
            const float cY = linY[idx];
            if (cY <= 0.72f) continue;
            int nCnt = 0;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const size_t ni = static_cast<size_t>(y + dy) * w + (x + dx);
                    if (depth[ni] > 1e-7f && nCnt < 8) neigh[nCnt++] = linY[ni];
                }
            }
            if (nCnt < 6) continue;
            for (int i = 1; i < nCnt; ++i) {
                const float key = neigh[i];
                int j = i - 1;
                while (j >= 0 && neigh[j] > key) {
                    neigh[j + 1] = neigh[j];
                    --j;
                }
                neigh[j + 1] = key;
            }
            const float med = neigh[nCnt / 2];
            if (cY > std::max(0.75f, med * 6.0f)) ++fireflyCount;
        }
    }
    rad.fireflyRatio = testedSurf > 0 ? static_cast<double>(fireflyCount) / static_cast<double>(testedSurf) : 0.0;
    if (rad.fireflyRatio > 0.002) {
        pushIssue(res, "warning", "fireflies",
                  "Isolated bright firefly pixels exceed threshold", {}, rad.fireflyRatio);
    }

    // Detect sealed interior room and check for unlit light-leaks.
    bool hasInteriorLight = false;
    bool hasEmissive = false;
    std::vector<bromath::Vec3> dirLights;
    if (graph.root()) {
        graph.root()->traverse([&](scene::SceneNode* n) {
            if (!n) return;
            for (const scene::SceneNode* p = n; p; p = p->parent()) {
                if (!p->visible()) return;
            }
            if (n->type() == scene::SceneNode::Type::Light) {
                auto* ln = static_cast<scene::LightNode*>(n);
                if (ln->intensity() > 0.01f) {
                    if (ln->kind() == scene::LightNode::Kind::Directional) {
                        dirLights.push_back(bromath::vnorm(ln->direction()));
                    } else {
                        hasInteriorLight = true;
                    }
                }
            } else if (n->type() == scene::SceneNode::Type::Mesh) {
                auto* mn = static_cast<scene::MeshNode*>(n);
                if (mn->emissive() > 0.05f || mn->effectiveUnlit()) hasEmissive = true;
            }
        });
    }

    bool enclosed6Axis = false;
    bool sunBlocked = true;
    if (eng && rad.skyRatio < 0.02) {
        const float origin[3] = {
            static_cast<float>(cam.eye[0]),
            static_cast<float>(cam.eye[1]),
            static_cast<float>(cam.eye[2]),
        };
        static constexpr float kAxes[6][3] = {
            {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
        };
        int hits = 0;
        for (int a = 0; a < 6; ++a) {
            const auto hHit = eng->worldAudio().acoustics().raycast(eng->worldAudio(), origin, kAxes[a], 30.0f);
            if (hHit.hit && hHit.transmission < 0.25f) ++hits;
        }
        enclosed6Axis = (hits == 6);
        for (const auto& dl : dirLights) {
            const float toSun[3] = {-dl.x, -dl.y, -dl.z};
            const auto sh = eng->worldAudio().acoustics().raycast(eng->worldAudio(), origin, toSun, 50.0f);
            if (!sh.hit || sh.transmission >= 0.25f) sunBlocked = false;
        }
    }
    rad.enclosed = enclosed6Axis || (rad.skyRatio < 0.01 && eng &&
                                     eng->worldAudio().acoustics().stats().environment ==
                                         engine::AcousticEnvironment::Interior);
    if (rad.enclosed && rad.skyRatio < 0.01 && !hasInteriorLight && !hasEmissive && sunBlocked &&
        rad.surfaceMeanL > 0.12) {
        rad.lightLeakSuspected = true;
        pushIssue(res, "error", "light-leak",
                  "Sealed interior room with no interior lights shows elevated surface luminance",
                  {}, rad.surfaceMeanL);
    }
}

void analyzeReflections(engine::Engine* eng,
                        const std::vector<uint8_t>& beauty,
                        const std::vector<uint8_t>& roughPx,
                        const std::vector<uint8_t>& normPx,
                        const std::vector<float>& depth,
                        const scene::vk::InspectCamera& cam,
                        int w, int h,
                        EyeWorldResult& res) {
    auto& ref = res.reflections;
    const size_t totalPx = static_cast<size_t>(w) * h;
    if (roughPx.size() != totalPx * 4 || normPx.size() != totalPx * 4) return;
    ref.analyzed = true;

    size_t surfPx = 0, glossyPx = 0;
    double skyMeanL = 0.0;
    size_t skyCnt = 0;
    for (size_t i = 0; i < totalPx; ++i) {
        if (!(depth[i] > 1e-7f)) {
            skyMeanL += color::srgbToOklab(beauty[i * 4], beauty[i * 4 + 1], beauty[i * 4 + 2]).L;
            ++skyCnt;
            continue;
        }
        ++surfPx;
        if (roughPx[i * 4] < 90) ++glossyPx; // roughness < 0.35
    }
    if (skyCnt > 0) skyMeanL /= static_cast<double>(skyCnt);
    ref.glossyPixelShare = surfPx > 0 ? static_cast<double>(glossyPx) / static_cast<double>(surfPx) : 0.0;
    if (glossyPx < 16) return;

    // 1) Screen-edge SSR smear/clamp check: compare glossy luminance in outer 6%
    // border vs adjacent inner band (6%..12%).
    const int bx = std::max(2, static_cast<int>(w * 0.06));
    const int by = std::max(2, static_cast<int>(h * 0.06));
    double borderDiffSum = 0.0;
    size_t borderPairs = 0;
    for (int y = 0; y < h; y += 2) {
        for (int x = 0; x < w; x += 2) {
            const bool inOuter = (x < bx || x >= w - bx || y < by || y >= h - by);
            if (!inOuter) continue;
            const size_t i = static_cast<size_t>(y) * w + x;
            if (!(depth[i] > 1e-7f) || roughPx[i * 4] >= 90) continue;
            const int ix = std::clamp(x, bx, w - 1 - bx);
            const int iy = std::clamp(y, by, h - 1 - by);
            const size_t ii = static_cast<size_t>(iy) * w + ix;
            if (!(depth[ii] > 1e-7f) || roughPx[ii * 4] >= 90) continue;
            const double lOut = color::srgbToOklab(beauty[i * 4], beauty[i * 4 + 1], beauty[i * 4 + 2]).L;
            const double lIn = color::srgbToOklab(beauty[ii * 4], beauty[ii * 4 + 1], beauty[ii * 4 + 2]).L;
            borderDiffSum += std::abs(lOut - lIn);
            ++borderPairs;
        }
    }
    if (borderPairs >= 16) {
        ref.screenEdgeSmearScore = std::clamp((borderDiffSum / static_cast<double>(borderPairs)) * 2.5, 0.0, 1.0);
        if (ref.screenEdgeSmearScore > 0.45) {
            pushIssue(res, "warning", "reflection-edge-smear",
                      "Glossy reflections show strong discontinuity near screen borders",
                      {}, ref.screenEdgeSmearScore);
        }
    }

    // 2) 3D reflected-ray plausibility on strided glossy pixels.
    const int step = std::max(4, std::min(w, h) / 48);
    size_t checked = 0, plausible = 0;
    for (int y = step / 2; y < h; y += step) {
        for (int x = step / 2; x < w; x += step) {
            const size_t i = static_cast<size_t>(y) * w + x;
            if (!(depth[i] > 1e-7f) || roughPx[i * 4] >= 72) continue; // very glossy (<0.28)
            double wp[3];
            if (!unprojectWorld(cam, x, y, w, h, depth[i], wp)) continue;
            double nx = (normPx[i * 4 + 0] / 255.0) * 2.0 - 1.0;
            double ny = (normPx[i * 4 + 1] / 255.0) * 2.0 - 1.0;
            double nz = (normPx[i * 4 + 2] / 255.0) * 2.0 - 1.0;
            const double nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (nlen < 0.25) continue;
            nx /= nlen; ny /= nlen; nz /= nlen;

            double vx = wp[0] - cam.eye[0], vy = wp[1] - cam.eye[1], vz = wp[2] - cam.eye[2];
            const double vlen = std::sqrt(vx * vx + vy * vy + vz * vz);
            if (vlen < 1e-4) continue;
            vx /= vlen; vy /= vlen; vz /= vlen;

            const double vn = vx * nx + vy * ny + vz * nz;
            const double rx = vx - 2.0 * vn * nx;
            const double ry = vy - 2.0 * vn * ny;
            const double rz = vz - 2.0 * vn * nz;

            const double pixL = color::srgbToOklab(beauty[i * 4], beauty[i * 4 + 1], beauty[i * 4 + 2]).L;
            ++checked;
            bool ok = true;
            if (skyCnt > 64 && skyMeanL > 0.45 && ry > 0.35) {
                bool hitsSky = true;
                if (eng) {
                    const float org[3] = {static_cast<float>(wp[0] + nx * 0.05),
                                          static_cast<float>(wp[1] + ny * 0.05),
                                          static_cast<float>(wp[2] + nz * 0.05)};
                    const float rdir[3] = {static_cast<float>(rx), static_cast<float>(ry), static_cast<float>(rz)};
                    if (eng->worldAudio().acoustics().raycast(eng->worldAudio(), org, rdir, 40.0f).hit) {
                        hitsSky = false;
                    }
                }
                if (hitsSky && pixL < 0.04) ok = false;
            }
            if (ok) ++plausible;
        }
    }
    if (checked >= 8) {
        ref.plausibilityScore = static_cast<double>(plausible) / static_cast<double>(checked);
        if (ref.plausibilityScore < 0.5) {
            pushIssue(res, "warning", "reflection-implausible",
                      "Glossy pixels reflecting open sky render unexpectedly dark",
                      {}, ref.plausibilityScore);
        }
    }
}

void analyzeAudioVisual(engine::Engine* eng,
                        const scene::vk::InspectCamera& cam,
                        const EyeWorldOptions& opts,
                        const EyeWorldResult& partialRes,
                        double visualPeakMotionMs,
                        EyeWorldResult& res) {
    auto& av = res.audiovisual;
    const bool hasClip = !opts.audioSamples.empty() && opts.audioSampleRate > 0 && opts.audioChannels > 0;
    std::vector<broaudio::SpatialPlaybackInfo> playbacks;
    if (eng && eng->audioEngine()) {
        playbacks = eng->audioEngine()->activeSpatialPlaybacks();
    }
    int playingSpatial = 0;
    for (const auto& pb : playbacks) {
        if (pb.playing) ++playingSpatial;
    }
    av.activeSpatialSources = playingSpatial;

    const auto acStats = eng ? eng->worldAudio().acoustics().stats() : engine::AcousticsStats{};
    av.environment = envLabel(acStats.environment);
    av.reverbSend = acStats.reverbSend;
    av.roofShelter = acStats.roofShelter;

    const bool hasAcoustics = eng && acStats.enabled && acStats.raysCastLastFrame > 0;
    if (!hasClip && playingSpatial == 0 && !hasAcoustics) return;
    av.analyzed = true;

    // 1) Enclosure coherence between visual scene and WorldAcoustics.
    if (hasAcoustics && partialRes.radiometry.analyzed) {
        if (partialRes.radiometry.enclosed &&
            acStats.environment == engine::AcousticEnvironment::Open &&
            acStats.reverbSend < 0.12f) {
            av.enclosureMatch = false;
            pushIssue(res, "warning", "av-enclosure-mismatch",
                      "Visually enclosed interior has open-air acoustics (low reverb send)",
                      {}, acStats.reverbSend);
        } else if (!partialRes.radiometry.enclosed &&
                   partialRes.radiometry.skyRatio > 0.35 &&
                   acStats.environment == engine::AcousticEnvironment::Interior) {
            av.enclosureMatch = false;
            pushIssue(res, "warning", "av-enclosure-mismatch",
                      "Visually open-sky scene reports interior acoustics",
                      {}, partialRes.radiometry.skyRatio);
        }
    }

    // 2) Wall occlusion check on active spatial playbacks.
    if (eng && playingSpatial > 0) {
        const float eye[3] = {
            static_cast<float>(cam.eye[0]),
            static_cast<float>(cam.eye[1]),
            static_cast<float>(cam.eye[2]),
        };
        for (const auto& pb : playbacks) {
            if (!pb.playing) continue;
            float d[3] = {pb.pos[0] - eye[0], pb.pos[1] - eye[1], pb.pos[2] - eye[2]};
            const float dist = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (dist <= 0.6f) continue;
            d[0] /= dist; d[1] /= dist; d[2] /= dist;
            const auto hit = eng->worldAudio().acoustics().raycast(eng->worldAudio(), eye, d, dist - 0.35f);
            if (hit.hit && hit.transmission < 0.25f && pb.occlusion < 0.05f) {
                av.occlusionMatch = false;
                pushIssue(res, "error", "av-unoccluded-wall",
                          "Active spatial audio source behind an opaque wall has zero occlusion",
                          {}, pb.occlusion);
                break;
            }
        }
    }

    // 3) Binaural azimuth coherence via bro.ear.spatial.
    if (hasClip) {
        const size_t nFrames = opts.audioSamples.size() / static_cast<size_t>(opts.audioChannels);
        const auto sp = broaudio::ear::analyzeSpatial(opts.audioSamples.data(), nFrames,
                                                      opts.audioChannels, opts.audioSampleRate);
        av.measuredAzimuthDeg = sp.azimuthDeg;
        av.iacc = sp.iacc;
        av.ildDb = sp.ildDb;
        av.itdSec = sp.itdSec;
        av.alignedCentroidHz = sp.alignedCentroidHz;

        bool hasSrc = opts.hasExpectedAudioPos;
        float srcPos[3] = {opts.expectedAudioPos[0], opts.expectedAudioPos[1], opts.expectedAudioPos[2]};
        if (!hasSrc) {
            for (const auto& pb : playbacks) {
                if (pb.playing) {
                    srcPos[0] = pb.pos[0]; srcPos[1] = pb.pos[1]; srcPos[2] = pb.pos[2];
                    hasSrc = true;
                    break;
                }
            }
        }
        if (hasSrc && opts.audioChannels >= 2) {
            const double dx = srcPos[0] - cam.eye[0];
            const double dy = srcPos[1] - cam.eye[1];
            const double dz = srcPos[2] - cam.eye[2];
            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dist > 1e-4) {
                const double rx = cam.relView.at(0, 0), ry = cam.relView.at(0, 1), rz = cam.relView.at(0, 2);
                const double pan = std::clamp((dx * rx + dy * ry + dz * rz) / dist, -1.0, 1.0);
                av.expectedAzimuthDeg = std::asin(pan) * kRadToDeg;
                av.azimuthTested = true;
                if (std::isfinite(sp.azimuthDeg) && sp.azimuthConfidence >= 0.40) {
                    const double errDeg = std::abs(av.expectedAzimuthDeg - sp.azimuthDeg);
                    const bool inverted = (av.expectedAzimuthDeg * sp.azimuthDeg < 0.0) &&
                                          (std::abs(av.expectedAzimuthDeg) > 15.0) &&
                                          (std::abs(sp.azimuthDeg) > 15.0);
                    if (inverted || errDeg > 28.0) {
                        av.azimuthMatch = false;
                        pushIssue(res, "error", "av-azimuth-inversion",
                                  "Measured binaural azimuth disagrees with visual source direction",
                                  {}, errDeg);
                    }
                }
            }
        }

        // 4) Optional AV onset offset when temporal motion also peaked.
        if (std::isfinite(visualPeakMotionMs)) {
            const auto mono = broaudio::ear::monoClip(opts.audioSamples.data(), nFrames,
                                                      opts.audioChannels, opts.audioSampleRate);
            const auto tr = broaudio::ear::transcribe(mono);
            if (!tr.events.empty()) {
                av.avSyncOffsetMs = tr.events[0].onsetTime * 1000.0 - visualPeakMotionMs;
            }
        }
    }
}

} // namespace

EyeWorldResult auditWorld(scene::SceneGraph& graph, engine::Engine* eng, const EyeWorldOptions& opts) {
    EyeWorldResult res;
    graph.renderForRead();

    std::vector<uint8_t> rgba0;
    std::vector<float> depth0;
    int w = 0, h = 0;
    scene::vk::InspectCamera cam0{};
    if (!graph.renderer().readInspectSnapshot(rgba0, depth0, w, h, cam0) ||
        rgba0.empty() || depth0.size() != static_cast<size_t>(w) * h || w <= 2 || h <= 2) {
        res.ok = false;
        res.score = 0.0;
        pushIssue(res, "error", "snapshot-failed",
                  "Failed to read GPU inspect snapshot (color + depth)");
        return res;
    }

    res.width = w;
    res.height = h;

    // Capture reflection debug views once on frame 0 if needed, then restore beauty.
    std::vector<uint8_t> roughPx, normPx;
    if (opts.checkReflections) {
        const int savedDebug = graph.renderer().debugView();
        const int idRough = scene::debug_views::find("roughness");
        const int idNorms = scene::debug_views::find("normals");
        int rw = 0, rh = 0, nw = 0, nh = 0;
        if (idRough >= 0) {
            graph.renderer().setDebugView(idRough);
            graph.renderForRead();
            roughPx = graph.readTonemapPixelsRGBA(rw, rh);
        }
        if (idNorms >= 0) {
            graph.renderer().setDebugView(idNorms);
            graph.renderForRead();
            normPx = graph.readTonemapPixelsRGBA(nw, nh);
        }
        graph.renderer().setDebugView(savedDebug);
        graph.renderForRead();
        if (rw != w || rh != h) roughPx.clear();
        if (nw != w || nh != h) normPx.clear();
    }

    if (opts.checkRadiometry) {
        analyzeRadiometry(graph, eng, rgba0, depth0, cam0, w, h, res);
    }

    if (opts.checkReflections && !roughPx.empty() && !normPx.empty()) {
        analyzeReflections(eng, rgba0, roughPx, normPx, depth0, cam0, w, h, res);
    }

    // Pillar 3: Temporal stability via 3D ViewInspector + full-res 16x16 tile flicker.
    double visualPeakMotionMs = std::numeric_limits<double>::quiet_NaN();
    const int nFrames = std::clamp(opts.frames, 1, 60);
    if (nFrames >= 2) {
        auto& tmp = res.temporal;
        tmp.analyzed = true;
        tmp.framesCaptured = nFrames;

        scene::vk::ViewInspector inspector;
        std::vector<double> vstats;
        std::vector<uint8_t> unusedImg;
        std::vector<EyeImage> seq;
        seq.reserve(static_cast<size_t>(nFrames));

        auto feedInspector = [&](const scene::vk::InspectCamera& cam,
                                 const std::vector<uint8_t>& rgba,
                                 const std::vector<float>& depth,
                                 int fw, int fh) {
            const size_t n = static_cast<size_t>(fw) * fh;
            std::vector<uint8_t> luma(n);
            for (size_t i = 0; i < n; ++i) luma[i] = scene::vk::ViewInspector::lumaOf(&rgba[i * 4]);
            inspector.inspect(cam, static_cast<uint32_t>(fw), static_cast<uint32_t>(fh),
                              depth.data(), luma.data(), scene::vk::ViewInspector::Image::None,
                              vstats, unusedImg);
        };

        feedInspector(cam0, rgba0, depth0, w, h);
        seq.push_back({w, h, rgba0});

        double sumLumaChg = 0.0, maxLumaMoved = 0.0, sumNormDeg = 0.0, sumDisocc = 0.0;
        int comparedSteps = 0;
        const float dtSec = static_cast<float>(std::clamp(opts.dtMs, 1.0, 250.0) * 0.001);

        for (int k = 1; k < nFrames; ++k) {
            if (opts.onStep) opts.onStep(k, opts.dtMs);
            else graph.tickAnimations(dtSec);
            graph.renderForRead();

            std::vector<uint8_t> rgbaK;
            std::vector<float> depthK;
            int kw = 0, kh = 0;
            scene::vk::InspectCamera camK{};
            if (!graph.renderer().readInspectSnapshot(rgbaK, depthK, kw, kh, camK) ||
                kw != w || kh != h || rgbaK.empty() || depthK.size() != static_cast<size_t>(w) * h) {
                break;
            }
            feedInspector(camK, rgbaK, depthK, kw, kh);
            if (vstats.size() >= scene::vk::ViewInspector::kStatCount &&
                vstats[scene::vk::ViewInspector::kCompared] > 0.5) {
                ++comparedSteps;
                tmp.maxCameraTravel = std::max(tmp.maxCameraTravel, vstats[scene::vk::ViewInspector::kTravel]);
                tmp.maxCameraTurnDeg = std::max(tmp.maxCameraTurnDeg, vstats[scene::vk::ViewInspector::kTurnDeg]);
                sumLumaChg += vstats[scene::vk::ViewInspector::kLuma];
                maxLumaMoved = std::max(maxLumaMoved, vstats[scene::vk::ViewInspector::kLumaMoved]);
                sumNormDeg += vstats[scene::vk::ViewInspector::kNormalDeg];
                sumDisocc += vstats[scene::vk::ViewInspector::kSank] + vstats[scene::vk::ViewInspector::kAppeared];
            }
            seq.push_back({kw, kh, std::move(rgbaK)});
        }

        tmp.framesCaptured = static_cast<int>(seq.size());
        if (comparedSteps > 0) {
            tmp.staticSurfaceLumaChange = sumLumaChg / comparedSteps;
            tmp.staticSurfaceLumaMovedShare = maxLumaMoved;
            tmp.normalStabilityDeg = sumNormDeg / comparedSteps;
            tmp.disocclusionShare = sumDisocc / comparedSteps;
        }

        std::vector<EyeImageView> views;
        views.reserve(seq.size());
        for (const auto& im : seq) views.push_back(im.view());
        const EyeMotionResult mot = analyzeMotion(views);
        tmp.flickerScore = mot.flickerScore;
        tmp.tileFlickerMax = mot.tileFlickerMax;
        tmp.tileFlickerP95 = mot.tileFlickerP95;
        tmp.hotTileCount = mot.hotTileCount;
        tmp.worstTileRect = mot.worstTileRect;

        // Track peak visual motion step time for AV-sync offset.
        double peakDe = 0.0;
        int peakIdx = -1;
        for (size_t s = 0; s < mot.steps.size(); ++s) {
            if (mot.steps[s].deltaEMean > peakDe) {
                peakDe = mot.steps[s].deltaEMean;
                peakIdx = static_cast<int>(s + 1);
            }
        }
        if (peakIdx >= 0 && peakDe > 1.0) visualPeakMotionMs = peakIdx * opts.dtMs;

        const bool cameraStatic = (tmp.maxCameraTravel < 0.01 && tmp.maxCameraTurnDeg < 0.05);
        if (cameraStatic && tmp.staticSurfaceLumaMovedShare > 0.02) {
            const char* sev = tmp.staticSurfaceLumaMovedShare > 0.06 ? "error" : "warning";
            pushIssue(res, sev, "surface-shimmer",
                      "Static-camera 3D surfaces show temporal luminance shimmer",
                      {}, tmp.staticSurfaceLumaMovedShare);
        }
        if (cameraStatic && tmp.tileFlickerMax > 0.30) {
            const char* sev = tmp.tileFlickerMax > 0.55 ? "error" : "warning";
            pushIssue(res, sev, "localized-flicker",
                      "Localized 16x16 pixel tile shows high-frequency luminance flicker",
                      tmp.worstTileRect, tmp.tileFlickerMax);
        }
    }

    if (opts.checkAudio) {
        analyzeAudioVisual(eng, cam0, opts, res, visualPeakMotionMs, res);
    }

    res.score = std::clamp(100.0 - 25.0 * res.errorCount - 10.0 * res.warningCount, 0.0, 100.0);
    res.ok = (res.errorCount == 0);
    return res;
}

} // namespace bro::eye
