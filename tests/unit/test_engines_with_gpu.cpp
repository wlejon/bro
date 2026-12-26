// Engines one after another in one process that draw with the GPU: each has a
// device of its own, and its page, its WebGL and scene canvases and its compute
// kernels come out as the first one's did, with one that has no GPU between.
#include "bronze_host/host_runtime_bridge.h"
#include "engine/control.h"
#include "engine/engine.h"
#include "engine/launcher.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using bro::engine::Engine;

namespace {

constexpr int kWidth = 320, kHeight = 240;
int g_failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

void makeApp(const fs::path& dir) {
    fs::create_directories(dir);
    std::ofstream(dir / "bro.json") << R"({"name": "gpu", "id": "test.engines-with-gpu"})";
    std::ofstream(dir / "index.html") << R"HTML(<!DOCTYPE html><style>
body { margin: 0; background: #fff }
div, canvas { position: absolute; top: 20px; width: 80px; height: 80px }
</style>
<div style="left: 10px; background: #00f"></div>
<canvas id="gl" width="80" height="80" style="left: 110px"></canvas>
<canvas id="scene" width="80" height="80" style="left: 210px"></canvas>
<script>
globalThis.contexts = '';
const gl = document.getElementById('gl').getContext('webgl2');
if (gl) {
  contexts += 'gl ';
  gl.clearColor(0, 1, 0, 1);
  gl.clear(gl.COLOR_BUFFER_BIT);
}
const scene = document.getElementById('scene').getContext('scene');
if (scene) {
  contexts += 'scene';
  scene.setToneMap({ mode: 'linear', gamma: 1.0 });
  scene.createLight({ type: 'directional', direction: [0, 0, -1], color: [1, 1, 1], intensity: 2 });
  scene.createMesh({ mesh: 'box', color: 'red', x: 0, y: 0, z: 0 });
  scene.setCamera({ fov: 40, near: 0.1, far: 100, position: [0, 0, 3], target: [0, 0, 0] });
}
globalThis.compute = async () => {
  const mod = bro.kernel.compile(`
@kernel @grid(1)
pub fn squares(g: grid<1>, src: read_store<f32, 1>, dst: write_store<f32, 1>) {
    dst.write(src.read() * src.read());
}`);
  const src = bro.kernel.createBuffer(Float32Array.from({ length: 64 }, (_, i) => i));
  const dst = bro.kernel.createBuffer(256);
  mod.kernel('squares').dispatch(64, src, dst);
  const data = new Float32Array(64);
  await dst.read(data);
  return [data[3], data[63]].join();
};
</script>
)HTML";
}

std::unique_ptr<Engine> start(const fs::path& dir, bool gpu) {
    bro::engine::EngineConfig config;
    if (!bro::engine::resolveLaunchTarget(dir.string(), config)) {
        std::fprintf(stderr, "FAIL: no app at %s\n", dir.string().c_str());
        std::exit(1);
    }
    bro::engine::publishLaunchEnv(config);
    config.displayMode = bro::engine::DisplayMode::Headless;
    config.noGpu = !gpu;
    config.showSplash = false;
    config.graphics.width = kWidth;
    config.graphics.height = kHeight;
    auto engine = std::make_unique<Engine>(config);
    engine->run();
    engine->flush();
    return engine;
}

std::string eval(Engine& engine, const std::string& code) {
    struct Answer {
        bool done = false;
        std::string text;
    };
    auto answer = std::make_shared<Answer>();
    engine.control().dispatch({"eval", code}, [answer](bool ok, std::string text) {
        answer->text = ok ? std::move(text) : "threw: " + text;
        answer->done = true;
    });
    for (int i = 0; !answer->done && i < 1000; ++i) engine.advanceTime(1);
    return answer->done ? answer->text : "did not settle";
}

// Whether the frame's pixel at (x, y) is all of one channel and little of the others.
void expectColour(const std::vector<uint8_t>& frame, int x, int y, int channel, const std::string& what) {
    if (frame.size() < size_t(kWidth) * kHeight * 4) {
        check(false, what + ": the frame has " + std::to_string(frame.size()) + " bytes");
        return;
    }
    const uint8_t* p = &frame[(size_t(y) * kWidth + size_t(x)) * 4];
    bool ok = p[channel] > 150;
    for (int c = 0; c < 3; ++c) ok = ok && (c == channel || p[c] < 100);
    check(ok, what + ": the pixel is " + std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]));
}

}  // namespace

int main() {
    bro::bronze_host::registerHostRuntimeBridge();
    const fs::path dir = fs::absolute("engines_with_gpu");
    makeApp(dir);
    for (int i = 0; i < 4; ++i) {
        const bool gpu = i != 2;
        const std::string which = "engine " + std::to_string(i + 1);
        auto engine = start(dir, gpu);
        if (gpu && !engine->vulkanContext()) {
            if (i > 0) check(false, which + " has no GPU, though the first had");
            else std::printf("SKIP: no GPU\n");
            return i > 0 ? 1 : 77;
        }
        const std::string contexts = eval(*engine, "contexts");
        check(contexts == (gpu ? "gl scene" : ""), which + "'s contexts: '" + contexts + "'");
        const std::vector<uint8_t> frame = engine->capturePixels();
        expectColour(frame, 50, 60, 2, which + "'s page");
        if (!gpu) continue;
        expectColour(frame, 150, 60, 1, which + "'s WebGL canvas");
        expectColour(frame, 250, 60, 0, which + "'s scene");
        const std::string computed = eval(*engine, "compute()");
        check(computed == "9,3969", which + "'s kernel: " + computed);
    }
    if (g_failures == 0) std::printf("test_engines_with_gpu OK\n");
    return g_failures == 0 ? 0 : 1;
}
