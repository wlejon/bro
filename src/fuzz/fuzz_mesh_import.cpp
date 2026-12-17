// Fuzz harness for bromesh untrusted 3D asset parsers (OBJ, PLY, Splat PLY,
// binary STL, MagicaVoxel VOX, glTF/GLB, FBX, Draco).

#include "fuzz_driver.h"

#include <bromesh/io/draco.h>
#include <bromesh/io/fbx.h>
#include <bromesh/io/gltf.h>
#include <bromesh/io/obj.h>
#include <bromesh/io/ply.h>
#include <bromesh/io/splat_ply.h>
#include <bromesh/io/stl.h>
#include <bromesh/io/vox.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define BRO_FUZZ_PID() _getpid()
#else
#include <unistd.h>
#define BRO_FUZZ_PID() getpid()
#endif

namespace {

struct ScratchFile {
    std::filesystem::path dir;
    std::filesystem::path gltfPath;
    std::filesystem::path glbPath;
    std::filesystem::path binPath;

    ScratchFile() {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec) /
              ("bro_fuzz_mesh_" + std::to_string(static_cast<long long>(BRO_FUZZ_PID())));
        std::filesystem::create_directories(dir, ec);
        gltfPath = dir / "input.gltf";
        glbPath = dir / "input.glb";
        binPath = dir / "input.bin";
    }
    ~ScratchFile() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    bool write(const std::filesystem::path& p, const uint8_t* data, size_t n) const {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        if (n > 0) f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
        return static_cast<bool>(f);
    }
};

ScratchFile& scratch() {
    static ScratchFile s;
    return s;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2) return 0;
    const uint8_t selector = data[0] % 8u;
    const uint8_t* payload = data + 1;
    const size_t n = std::min<size_t>(size - 1, 32768);

    auto& sf = scratch();
    switch (selector) {
        case 0:
            if (sf.write(sf.binPath, payload, n)) (void)bromesh::loadOBJ(sf.binPath.string());
            break;
        case 1:
            if (sf.write(sf.binPath, payload, n)) (void)bromesh::loadPLY(sf.binPath.string());
            break;
        case 2:
            if (sf.write(sf.binPath, payload, n)) (void)bromesh::loadSplatPLY(sf.binPath.string());
            break;
        case 3:
            if (sf.write(sf.binPath, payload, n)) (void)bromesh::loadSTL(sf.binPath.string());
            break;
        case 4:
            if (sf.write(sf.binPath, payload, n)) (void)bromesh::loadVOX(sf.binPath.string());
            break;
        case 5:
            if (sf.write(sf.gltfPath, payload, n)) (void)bromesh::loadGLTF(sf.gltfPath.string());
            break;
        case 6:
            if (sf.write(sf.glbPath, payload, n)) (void)bromesh::loadGLTF(sf.glbPath.string());
            break;
        case 7:
            (void)bromesh::decodeDraco(payload, n);
            if (sf.write(sf.binPath, payload, n)) (void)bromesh::loadFBX(sf.binPath.string());
            break;
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
namespace {
template <size_t N>
std::string lit(const char (&s)[N]) {
    return std::string(s, N - 1);
}
}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        // 0: OBJ
        lit("\x00v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\nvt 0 0\nf 1/1/1 2/1/1 3/1/1\n"),
        // 1: ASCII PLY
        lit("\x01ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\n"
            "property float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n"
            "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n"),
        // 2: Splat PLY header
        lit("\x02ply\nformat binary_little_endian 1.0\nelement vertex 1\n"
            "property float x\nproperty float y\nproperty float z\nproperty float opacity\n"
            "property float scale_0\nproperty float scale_1\nproperty float scale_2\n"
            "property float rot_0\nproperty float rot_1\nproperty float rot_2\nproperty float rot_3\n"
            "property float f_dc_0\nproperty float f_dc_1\nproperty float f_dc_2\nend_header\n"
            "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
            "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
            "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x3f\x00\x00\x00\x00"
            "\x00\x00\x00\x00\x00\x00\x00\x00"),
        // 3: Binary STL (80-byte header + 1 tri)
        std::string(1, '\x03') + std::string(80, 'S') + lit("\x01\x00\x00\x00") + std::string(50, '\x00'),
        // 4: MagicaVoxel VOX
        lit("\x04VOX \x96\x00\x00\x00MAIN\x00\x00\x00\x00\x2c\x00\x00\x00"
            "SIZE\x0c\x00\x00\x00\x00\x00\x00\x00\x02\x00\x00\x00\x02\x00\x00\x00\x02\x00\x00\x00"
            "XYZI\x08\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x01"),
        // 5: glTF JSON (including traversal test)
        lit("\x05{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"uri\":\"../../etc/passwd\",\"byteLength\":4}],"
            "\"nodes\":[{\"name\":\"n0\",\"children\":[0]}]}"),
        // 6: GLB header + minimal JSON chunk
        lit("\x06glTF\x02\x00\x00\x00\x30\x00\x00\x00\x1c\x00\x00\x00JSON"
            "{\"asset\":{\"version\":\"2.0\"}}  "),
        // 7: Draco / FBX header
        lit("\x07" "DRACO\x02\x02\x00\x00\x00"),
    };
    return bro::fuzz::runStandalone("bro_fuzz_mesh_import", argc, argv, seeds, 3000, 16384);
}
#endif
