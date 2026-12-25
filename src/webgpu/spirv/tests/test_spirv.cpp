// bro_wgsl_spirv_test: shaders that between them use all of WGSL, compiled to
// SPIR-V that brass's verifier takes, and spirv-val where it is installed; what
// is reflected of them; and what the uniformity analysis says.

#include "webgpu/spirv/shader_compiler.h"
#include "webgpu/spirv/spirv_generate.h"

#include <brass/target/spirv/spirv_ir.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace bro::webgpu;
using bro::webgpu::spirv::CompiledShader;

namespace {

int gCases = 0, gWrong = 0;

void expect(bool ok, const std::string& what) {
    ++gCases;
    if (ok) return;
    ++gWrong;
    std::cout << "FAIL " << what << "\n";
}

wgsl::Options everything() {
    wgsl::Options o;
    o.f16 = o.clipDistances = o.dualSourceBlending = o.subgroups = o.primitiveIndex = true;
    return o;
}

// --- spirv-val --------------------------------------------------------------------

std::filesystem::path scratch(const char* name) { return std::filesystem::temp_directory_path() / name; }

int run(const std::string& command) {
#ifdef _WIN32
    return std::system(("\"" + command + "\"").c_str());  // cmd takes one pair of quotes off
#else
    return std::system(command.c_str());
#endif
}

const std::string& validator() {
    static const std::string found = [] {
        std::string exe = "spirv-val";
        if (const char* sdk = std::getenv("VULKAN_SDK"))
            for (const char* name : {"bin/spirv-val", "Bin/spirv-val.exe"}) {
                const std::filesystem::path p = std::filesystem::path(sdk) / name;
                std::error_code none;
                if (std::filesystem::exists(p, none)) exe = p.string();
            }
        const bool there = run("\"" + exe + "\" --version >\"" + scratch("bro_wgsl_probe.txt").string() + "\" 2>&1") == 0;
        if (!there) std::cout << "[SKIP] spirv-val is not installed\n";
        return there ? exe : std::string();
    }();
    return found;
}

std::string validate(const std::vector<uint32_t>& words) {
    if (validator().empty()) return {};
    const std::filesystem::path in = scratch("bro_wgsl_spirv_test.spv"), out = scratch("bro_wgsl_spirv_test.txt");
    std::ofstream(in, std::ios::binary).write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(words.size() * 4));
    if (run("\"" + validator() + "\" --target-env vulkan1.3 \"" + in.string() + "\" >\"" + out.string() + "\" 2>&1") == 0) return {};
    std::stringstream text;
    text << std::ifstream(out).rdbuf();
    return "spirv-val: " + text.str();
}

void check(const std::string& name, const std::vector<uint32_t>& words, bool vulkan = true) {
    std::string why;
    const bool ok = brass::spirv::verify_spirv_module(words, &why);
    expect(ok, name + ": " + why);
    if (!vulkan) return;
    why = validate(words);
    expect(why.empty(), name + ": " + why);
}

/// `vulkan`: whether spirv-val takes it without being told of device features.
CompiledShader good(const std::string& name, const std::string& source, bool vulkan = true) {
    CompiledShader s = spirv::compileShader(source, everything());
    std::string errors;
    for (const CompilationMessage& m : s.messages)
        if (m.type == CompilationMessageType::Error) errors += "\n  " + std::to_string(m.lineNum) + ":" + std::to_string(m.linePos) + " " + m.message;
    expect(errors.empty() && !s.spirv.empty(), name + " compiles" + errors);
    if (!s.spirv.empty()) check(name, s.spirv, vulkan);
    return s;
}

int count(const std::vector<uint32_t>& words, spv::Op op) {
    int n = 0;
    for (size_t i = 5; i < words.size() && words[i] >> 16; i += words[i] >> 16) n += (words[i] & 0xffff) == static_cast<uint32_t>(op);
    return n;
}

// --- shaders ----------------------------------------------------------------------

void memory() {
    good("buffers and pointers", R"(
enable f16;
struct Inner { a: vec3f, b: f32, m: mat2x2f, h: mat3x3h }
struct Globals { x: u32, inner: Inner, list: array<Inner, 3>, plain: mat4x4f, @align(16) twos: array<mat2x2f, 2>, @align(16) h: vec4h }
struct Item { place: vec3f, id: i32, m: mat3x2f, tags: array<u32, 4>, one: f16, three: vec3h }
struct Items { count: atomic<u32>, items: array<Item> }
@group(0) @binding(0) var<uniform> globals: Globals;
@group(0) @binding(1) var<uniform> loose: mat2x2f;
@group(0) @binding(2) var<storage, read_write> items: Items;
@group(0) @binding(3) var<storage> plain: array<vec4f>;
@group(0) @binding(4) var<uniform> many: array<mat2x2f, 4>;
@group(0) @binding(5) var<storage, read_write> one: f32;
var<private> seed: u32 = 7;
var<private> kept: array<vec2f, 5>;
const table = array(1.5, 2.5, 3.5, 4.5);

fn add(p: ptr<function, i32>, by: i32) { *p += by; }
fn addTwice(p: ptr<function, i32>, by: i32) { add(p, by); add(p, by); }
fn itemSum(p: ptr<storage, Item, read_write>, j: u32) -> f32 { return (*p).place.x + p.m[j].y + f32(p.tags[j]); }
fn columnOf(p: ptr<uniform, mat2x2f>, i: i32) -> vec2f { return (*p)[i]; }
fn whole(p: ptr<function, array<i32, 4>>, i: u32) -> i32 { add(&(*p)[i], 2); return (*p)[i & 3]; }
fn next() -> u32 { seed = seed * 1664525u + 1013904223u; return seed; }

@compute @workgroup_size(8, 4) fn main(@builtin(global_invocation_id) id: vec3u) {
  var copy = items.items[id.x];
  copy.place.y = globals.inner.b;
  copy.m[id.y] = globals.inner.m[id.x];
  copy.three = globals.h.xyz * globals.inner.h[1];
  items.items[id.y] = copy;
  let part = globals.list[id.z];
  let both = globals;
  items.items[1].place = part.a + both.inner.a + vec3f(part.m[1], 0) + vec3f(globals.twos[id.x][1][id.y]);
  var n = 3;
  addTwice(&n, 4);
  var numbers = array(1, 2, 3, 4);
  numbers[id.x] = whole(&numbers, id.y);
  items.items[0].id = n + numbers[2];
  one = itemSum(&items.items[id.x], id.y) + columnOf(&loose, n).x + columnOf(&many[id.x], 1).y + loose[1].x + table[id.x];
  one += many[id.z][id.y][id.x] + (globals.plain * vec4f(1)).x;
  kept[id.x] = plain[id.x].xy;
  one += kept[2].x + f32(arrayLength(&plain)) + f32(arrayLength(&items.items)) + f32(next());
  atomicStore(&items.count, atomicLoad(&items.count) + 1);
}
)");
    good("workgroups", R"(
struct Pair { a: atomic<i32>, b: vec2u }
var<workgroup> cells: array<atomic<u32>, 100>;
var<workgroup> pair: Pair;
var<workgroup> flag: vec2f;
@group(0) @binding(0) var<storage, read_write> words: array<atomic<u32>>;
@group(0) @binding(1) var<storage, read_write> list: array<u32, 64>;
fn bump(a: ptr<workgroup, atomic<u32>>) -> u32 { return atomicAdd(a, 1u); }
@compute @workgroup_size(8, 4) fn main(@builtin(local_invocation_index) i: u32, @builtin(local_invocation_id) at: vec3u,
                                       @builtin(workgroup_id) group: vec3u, @builtin(num_workgroups) groups: vec3u) {
  let was = bump(&cells[i * 3]);
  atomicStore(&cells[at.x], was);
  _ = atomicSub(&cells[1], 2); _ = atomicMax(&cells[2], 3); _ = atomicMin(&pair.a, -3);
  _ = atomicAnd(&cells[3], 7); _ = atomicOr(&cells[4], 8); _ = atomicXor(&cells[5], 9);
  workgroupBarrier();
  storageBarrier();
  let old = atomicLoad(&words[i]);
  let r = atomicCompareExchangeWeak(&words[i], old, old + 1);
  if r.exchanged { atomicStore(&words[group.x], r.old_value + u32(atomicExchange(&pair.a, 2)) + groups.y + pair.b.x); }
  let same = workgroupUniformLoad(&flag);
  list[i] = u32(same.x);
}
)");
}

void values() {
    good("arithmetic", R"(
enable f16;
struct In { i: vec3i, u: vec3u, f: vec3f, x: i32, y: u32, z: f32 }
struct Out { i: vec3i, u: vec3u, f: vec3f }
@group(0) @binding(0) var<uniform> in: In;
@group(0) @binding(1) var<storage, read_write> out: Out;
@compute @workgroup_size(1) fn main() {
  let i = in.i; let u = in.u; let f = in.f; let x = in.x; let y = in.y; let z = in.z;
  out.i = i / x + i % vec3i(x, 7, -1) + (i << u) + (i >> vec3u(y)) - (i * x) + ~i + abs(i) + sign(i) + clamp(i, vec3i(x), vec3i(4)) + -i;
  out.u = u / y + u % 5u + (u << vec3u(3)) + (u >> u) + ((u & vec3u(y)) | (u ^ vec3u(1))).zyx + abs(u) + min(u, vec3u(y)) + max(u, u);
  out.f = f / z + f % vec3f(2) + f * z + z * f - f + abs(f) + sign(f) + clamp(f, vec3f(z), vec3f(1)) + clamp(f, vec3f(0), vec3f(1)) + saturate(f);
  let h = vec3h(f); let m = mat3x2f(f.xy, f.yz, f.zx); let s = mat2x2f(f.xy, f.yz);
  out.f += vec3f(h * 2h + h % h) + vec3f(m * f, 0) + f.xy * m + vec3f((s * m)[1], determinant(s)) + vec3f((m + m - m * z)[x], 1) + vec3f(vec2f(mat3x2h(m)[2]), 0);
  out.f += transpose(m)[0] + cross(f, f) + normalize(f) + reflect(f, f) + refract(f, f, z) + faceForward(f, f, f) + mix(f, f, z) + mix(f, f, f);
  out.f += acos(f) + acosh(f) + asin(f) + asinh(f) + atan(f) + atanh(f) + atan2(f, f) + ceil(f) + cos(f) + cosh(f) + degrees(f) + radians(f);
  out.f += exp(f) + exp2(f) + floor(f) + fma(f, f, f) + fract(f) + inverseSqrt(f) + ldexp(f, i) + log(f) + log2(f) + pow(f, f) + round(f);
  out.f += sin(f) + sinh(f) + sqrt(f) + step(f, f) + tan(f) + tanh(f) + trunc(f) + quantizeToF16(f) + smoothstep(f, vec3f(z), f) + smoothstep(vec3f(0), vec3f(1), f);
  out.f += modf(f).whole + frexp(f).fract + vec3f(f32(frexp(z).exp), distance(f, f), length(z));
  out.i += countLeadingZeros(i) + countOneBits(i) + countTrailingZeros(i) + firstLeadingBit(i) + firstTrailingBit(i) + reverseBits(i);
  out.i += extractBits(i, y, 3u) + insertBits(i, i, y, y) + extractBits(i, 3, 5) + vec3i(f) + vec3i(u) + vec3i(h) + vec3i(i > vec3i(x)) + bitcast<vec3i>(f);
  out.u += countLeadingZeros(u) + firstLeadingBit(u) + extractBits(u, y, y) + vec3u(f) + vec3u(i) + vec3u(h) + bitcast<u32>(vec2h(h.xy)) + dot(u, u);
  out.i += dot(i, i) + unpack4xI8(y).xyz + dot4I8Packed(y, y) + select(i, vec3i(x), i < i) + select(i, i, x == 2);
  out.u += unpack4xU8(y).xyz + dot4U8Packed(y, 3u) + pack4xI8(vec4i(x)) + pack4xU8(vec4u(y)) + pack4xI8Clamp(vec4i(x)) + pack4xU8Clamp(vec4u(y));
  out.u += pack4x8snorm(vec4f(z)) + pack4x8unorm(vec4f(z)) + pack2x16snorm(f.xy) + pack2x16unorm(f.xy) + pack2x16float(f.xy);
  out.f += unpack4x8snorm(y).xyz + unpack4x8unorm(y).xyz + vec3f(unpack2x16snorm(y), 0) + vec3f(unpack2x16unorm(y), 0) + vec3f(unpack2x16float(y), dot(f, f));
  if (all(f == f) && any(i != i)) || (z > 1 && !(y >= 3u) && bool(x) && 6 / x > 2) { out.f = vec3f(f32(f16(z) + 1)); }
}
)");
    good("control flow", R"(
@group(0) @binding(0) var<storage, read_write> a: array<i32, 16>;
fn find(n: i32) -> i32 {
  var i = 0;
  loop {
    if a[i] == n { return i; }
    if i > 12 { break; }
    continuing { i++; break if a[i & 15] == 3; }
  }
  while a[i & 15] < n { i += 1; if i == 9 { continue; } a[i & 15] = i; }
  return -1;
}
fn forever() -> i32 { loop { if a[0] == 1 { return 2; } } }
fn chosen(n: i32) -> i32 {
  var r = 0;
  switch n {
    case 0: { }
    case 1, 2: { r = 1; if a[2] > 0 { break; } r = 2; }
    case 3, default: { return 7; }
  }
  for (var i = 0u; i < 16; i++) {
    switch a[i] { case 4: { continue; } default: { r += a[i]; } }
    for (var j = 10; j >= 0; j -= 2) { if j == r { break; } r ^= j; }
  }
  if n > 5 { return r; } else if n > 4 { r = 9; } else { return 1; }
  return r;
}
@compute @workgroup_size(4) fn main(@builtin(global_invocation_id) id: vec3u) { a[id.x] = find(3) + forever() + chosen(i32(id.y)); }
)");
    const CompiledShader known = good("indices that are known to be good", R"(
@group(0) @binding(0) var<storage, read_write> a: array<i32, 16>;
@compute @workgroup_size(16) fn main(@builtin(local_invocation_index) i: u32) {
  a[i] = a[i & 7] + a[(i * 5) % 16] + a[i >> 2];
  for (var j = 0; j < 16; j++) { a[j] += a[j / 2]; }
}
)");
    expect(count(known.spirv, spv::OpExtInst) == 0, "an index that is known to be good is used as it is");
    expect(count(known.spirv, spv::OpPhi) == 0, "a loop that is known to end is not counted");
}

void graphics() {
    const CompiledShader s = good("stages", R"(
enable f16;
enable clip_distances;
enable primitive_index;
struct Between { @builtin(position) @invariant at: vec4f, @location(0) uv: vec2f, @location(1) @interpolate(flat) id: u32,
                 @location(2) @interpolate(linear, sample) n: vec3h, @builtin(clip_distances) clip: array<f32, 2> }
struct In { @builtin(position) at: vec4f, @location(0) uv: vec2f, @location(1) @interpolate(flat) id: u32, @location(2) @interpolate(linear, sample) n: vec3h }
struct Out { @location(0) color: vec4f, @location(2) n: vec4h, @builtin(frag_depth) depth: f32, @builtin(sample_mask) mask: u32 }
@group(1) @binding(0) var<uniform> camera: mat4x4f;
@vertex fn vs(@location(0) p: vec3f, @location(1) c: vec4h, @builtin(vertex_index) i: u32, @builtin(instance_index) k: u32) -> Between {
  var out: Between;
  out.at = camera * vec4f(p, 1);
  out.uv = p.xy;
  out.id = i + k;
  out.n = c.xyz;
  out.clip[1] = p.z;
  return out;
}
@fragment fn fs(in: In, @builtin(front_facing) front: bool, @builtin(sample_index) s: u32, @builtin(sample_mask) mask: u32, @builtin(primitive_index) t: u32) -> Out {
  let d = dpdx(in.uv) + dpdy(in.uv) + fwidth(in.uv) + dpdxCoarse(in.uv) + dpdyFine(in.uv) + fwidthFine(in.uv);
  if !front { discard; }
  return Out(vec4f(d, in.at.z, f32(in.id + t)), vec4h(in.n, 1), in.at.z, mask & (1u << s));
}
)");
    const ShaderReflection& r = s.reflection;
    expect(r.entryPoints.size() == 2 && r.resources.size() == 1, "two stages and a buffer");
    if (r.entryPoints.size() != 2) return;
    const ShaderEntryPoint& vs = r.entryPoints[0];
    const ShaderEntryPoint& fs = r.entryPoints[1];
    expect(vs.stage == ShaderStage::Vertex && vs.clipDistances == 2 && vs.inputs.size() == 2 && vs.inputs[1].type == ScalarType::Float16 && vs.resources.size() == 1 && fs.resources.empty(),
           "the vertex shader's reflection");
    expect(fs.writesFragDepth && fs.writesSampleMask && fs.usesSampleIndex && fs.outputs.size() == 2 && fs.outputs[1].location == 2 && fs.inputs[1].interpolation == ShaderVariable::Interpolation::Flat,
           "the fragment shader's reflection");
    good("two sources", R"(
enable dual_source_blending;
struct Out { @location(0) @blend_src(0) a: vec4f, @location(0) @blend_src(1) b: vec4f }
@fragment fn fs() -> Out { return Out(vec4f(1), vec4f(0, 1, 0, 1)); }
)");
}

void textures() {
    const CompiledShader s = good("textures", R"(
@group(0) @binding(0) var line: texture_1d<f32>;
@group(0) @binding(1) var flat2: texture_2d<f32>;
@group(0) @binding(2) var layers: texture_2d_array<f32>;
@group(0) @binding(3) var solid: texture_3d<f32>;
@group(0) @binding(4) var cube: texture_cube<f32>;
@group(0) @binding(5) var cubes: texture_cube_array<f32>;
@group(0) @binding(6) var ints: texture_2d<i32>;
@group(0) @binding(7) var many: texture_multisampled_2d<u32>;
@group(0) @binding(8) var depth: texture_depth_2d;
@group(0) @binding(9) var depths: texture_depth_2d_array;
@group(0) @binding(10) var depthCube: texture_depth_cube;
@group(0) @binding(11) var depthMany: texture_depth_multisampled_2d;
@group(0) @binding(12) var outside: texture_external;
@group(1) @binding(0) var samp: sampler;
@group(1) @binding(1) var comp: sampler_comparison;
fn through(t: texture_2d<f32>, s: sampler, uv: vec2f) -> vec4f { return textureSample(t, s, uv, vec2i(1, -1)); }
@fragment fn fs(@location(0) uv: vec2f, @location(1) @interpolate(flat) i: i32, @location(2) @interpolate(flat) u: u32) -> @location(0) vec4f {
  let d = vec3f(uv, 1);
  var c = through(flat2, samp, uv) + textureSample(line, samp, uv.x) + textureSample(layers, samp, uv, i) + textureSample(solid, samp, d) + textureSample(cube, samp, d);
  c += textureSample(cubes, samp, d, u) + textureSampleBias(flat2, samp, uv, 1.5) + textureSampleLevel(layers, samp, uv, u, 0.5, vec2i(2, 1));
  c += textureSampleGrad(flat2, samp, uv, uv, uv) + textureSampleGrad(solid, samp, d, d, d) + textureSampleBaseClampToEdge(flat2, samp, uv);
  c += textureGather(1, flat2, samp, uv) + textureGather(depth, samp, uv) + textureGatherCompare(depths, comp, uv, i, 0.5) + vec4f(textureGather(2, ints, samp, uv, vec2i(1, 1)));
  c.x += textureSample(depth, samp, uv) + textureSampleLevel(depthCube, samp, d, i) + textureSampleCompare(depths, comp, uv, u, 0.5) + textureSampleCompareLevel(depthCube, comp, d, 0.5);
  c += textureLoad(line, i, 0) + textureLoad(flat2, vec2i(i), i) + textureLoad(layers, vec2u(u), i, 1) + textureLoad(solid, vec3u(u), 0) + vec4f(textureLoad(ints, vec2(i, i), u));
  c += vec4f(textureLoad(many, vec2u(u), i)) + textureLoad(depth, vec2i(i), 0) + textureLoad(depthMany, vec2u(u), 3);
  c += textureSampleBaseClampToEdge(outside, samp, uv) + textureLoad(outside, vec2i(i)) + f32(textureDimensions(outside).x);
  let size = textureDimensions(line) + textureDimensions(flat2, i).x + textureDimensions(layers).y + textureDimensions(solid, 1).z + textureDimensions(cubes).x + textureDimensions(many).x;
  return c + f32(size + textureNumLayers(layers) + textureNumLayers(cubes) + textureNumLevels(cube) + textureNumSamples(many) + textureNumSamples(depthMany));
}
)");
    const ShaderReflection& r = s.reflection;
    expect(r.resources.size() == 15 && r.resources[12].kind == ShaderResource::Kind::ExternalTexture && r.resources[8].sampleType == TextureSampleType::Depth &&
               r.resources[7].multisampled && r.resources[5].viewDimension == TextureViewDimension::CubeArray && r.resources[14].comparison,
           "the textures' reflection");
    good("storage textures", R"(
@group(0) @binding(0) var a: texture_storage_2d<rgba8unorm, write>;
@group(0) @binding(1) var b: texture_storage_2d_array<r32uint, read_write>;
@group(0) @binding(2) var c: texture_storage_3d<rgba32sint, read>;
@group(0) @binding(3) var d: texture_storage_1d<rg32float, write>;
@group(0) @binding(4) var e: texture_storage_2d<bgra8unorm, write>;
@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3u) {
  textureStore(a, id.xy, vec4f(textureLoad(c, id)));
  textureStore(b, vec2i(id.xy), id.z, textureLoad(b, id.xy, 0) + 1);
  textureBarrier();
  textureStore(d, id.x, vec4f(1));
  textureStore(e, id.xy, vec4f(f32(textureDimensions(a).x + textureDimensions(c).z + textureNumLayers(b))));
}
)");
}

void overrides() {
    const std::string source = R"(
override wide = 4u;
@id(7) override scale: f32;
override twice = scale * 2;
override many = wide * 2 + 1;
override on = many > 4u;
override least: i32 = max(-2, i32(wide) - 9);
var<workgroup> cells: array<f32, many>;
var<private> start = twice + 1;
@group(0) @binding(0) var<storage, read_write> out: array<f32>;
@compute @workgroup_size(wide, 2) fn main(@builtin(local_invocation_index) i: u32) {
  cells[i] = twice + start;
  workgroupBarrier();
  if on { out[i] = cells[many - 1] + f32(least); }
}
)";
    const CompiledShader s = good("overrides", source);
    const ShaderReflection& r = s.reflection;
    expect(r.overrides.size() == 6 && r.overrides[1].key == "7" && !r.overrides[1].hasDefault && r.overrides[2].hasDefault && r.overrides[4].type == ScalarType::Bool, "the overrides' reflection");
    if (r.entryPoints.size() == 1) {
        const ShaderEntryPoint& e = r.entryPoints[0];
        expect(e.workgroupSize == std::array<uint32_t, 3>{4, 2, 1} && e.workgroupSizeOverride == std::array<int32_t, 3>{0, -1, -1} && e.workgroupStorageBytes == 48, "a workgroup's reflection");
    }

    std::vector<wgsl::Message> messages;
    const std::unique_ptr<wgsl::Module> m = wgsl::compile(source, everything(), messages);
    wgsl::OverrideValues values;
    std::string error;
    if (!m || !wgsl::resolveOverrides(*m, m->entryPoints[0], {{"7", 1.5}, {"wide", 8.0}}, values, error)) return expect(false, "overrides are resolved " + error);
    spirv::GenerateOptions options;
    options.overrides = &values;
    const std::vector<uint32_t> words = spirv::generate(*m, options);
    check("overrides made constants", words);
    expect(count(words, spv::OpSpecConstant) == 0, "no specialization constants are left");

    good("two workgroup sizes", R"(
override n = 4u;
@compute @workgroup_size(n) fn a() { }
@compute @workgroup_size(2, n * 2) fn b() { }
)", false);
}

void subgroups() {
    good("subgroups", R"(
enable subgroups;
@group(0) @binding(0) var<storage, read_write> out: array<vec4f>;
@compute @workgroup_size(64) fn main(@builtin(subgroup_size) size: u32, @builtin(subgroup_invocation_id) id: u32) {
  let x = f32(id); let i = i32(id);
  var r = vec4f(subgroupAdd(x), subgroupExclusiveAdd(x), subgroupInclusiveMul(x), f32(subgroupMul(i)));
  r += vec4f(subgroupBallot(id > 2)) + subgroupBroadcast(r, 1) + subgroupBroadcastFirst(r) + subgroupShuffle(r, id) + subgroupShuffleXor(r, 1u);
  r += subgroupShuffleUp(r, 1u) + subgroupShuffleDown(r, 1u) + quadBroadcast(r, 2) + quadSwapX(r) + quadSwapY(r) + quadSwapDiagonal(r);
  r += f32(subgroupAnd(id) + subgroupOr(id) + subgroupXor(id) + subgroupMax(id) + subgroupMin(size)) + f32(subgroupMax(i)) + subgroupMin(x);
  if subgroupElect() { out[0] = r; }
  let every = subgroupAll(x > 1);
  let some = subgroupAny(x > 2);
  if every || some { out[id] = r; }
}
)");
}

// --- uniformity -------------------------------------------------------------------

// The first message there is, "" for none.
void uniformity(const std::string& body, CompilationMessageType type, const std::string& says) {
    const std::string source = R"(
@group(0) @binding(0) var t: texture_2d<f32>;
@group(0) @binding(1) var s: sampler;
@group(0) @binding(2) var<uniform> u: vec4f;
@group(0) @binding(3) var<storage, read_write> w: array<u32>;
var<workgroup> g: array<u32, 4>;
)" + body;
    const CompiledShader c = spirv::compileShader(source, everything());
    const CompilationMessage* m = c.messages.empty() ? nullptr : &c.messages[0];
    const bool right = says.empty() ? !m && !c.spirv.empty() : m && m->type == type && m->message.find(says) != std::string::npos;
    expect(right, "uniformity: \"" + says + "\" of " + body + (m ? "\n  gives " + m->message : "\n  gives nothing"));
}

void uniformities() {
    constexpr CompilationMessageType kError = CompilationMessageType::Error, kWarning = CompilationMessageType::Warning;
    const std::string fs = "@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f { var c = vec4f();\n";
    const std::string sample = "c = textureSample(t, s, uv);";
    const std::string cs = "@compute @workgroup_size(4) fn cs(@builtin(local_invocation_index) i: u32, @builtin(workgroup_id) id: vec3u) {\n";
    uniformity(fs + "if u.x > 1 { " + sample + " }\nreturn c; }", kError, "");
    uniformity(fs + "if uv.x > 1 { " + sample + " }\nreturn c; }", kError, "'textureSample' has to be called from uniform control flow");
    uniformity(fs + "if uv.x > 1 { c = vec4f(1); }\n" + sample + " return c; }", kError, "");
    uniformity(fs + "if uv.x > 1 { return c; }\n" + sample + " return c; }", kError, "depends on 'uv'");
    uniformity(fs + "var n = 0.0; for (var k = 0; k < 4; k++) { if n > 2 { " + sample + " } n = uv.y; }\nreturn c; }", kError, "'textureSample'");
    uniformity(fs + "var n = uv.x; n = 1; if n > 2 { " + sample + " }\nreturn c; }", kError, "");
    uniformity(fs + "@diagnostic(warning, derivative_uniformity) if uv.x > 1 { " + sample + " }\nreturn c; }", kWarning, "'textureSample'");
    uniformity(fs + "@diagnostic(off, derivative_uniformity) if uv.x > 1 { " + sample + " }\nreturn c; }", kError, "");
    uniformity("@diagnostic(off, derivative_uniformity) " + fs + "if uv.x > 1 { " + sample + " }\nreturn c; }", kError, "");
    uniformity("fn f(uv: vec2f) -> vec4f { return textureSample(t, s, uv); }\n" + fs + "if uv.x > 1 { c = f(uv); }\nreturn c; }", kError, "'textureSample'");
    uniformity("fn f(p: ptr<function, f32>, x: f32) { *p = x; }\n" + fs + "var n = 0.0; f(&n, uv.x); if n > 1 { " + sample + " }\nreturn c; }", kError, "'textureSample'");
    uniformity("fn f(p: ptr<function, f32>, x: f32) { *p = x; }\n" + fs + "var n = uv.x; f(&n, u.x); if n > 1 { " + sample + " }\nreturn c; }", kError, "");
    uniformity(cs + "if i > 1 { workgroupBarrier(); } }", kError, "'workgroupBarrier'");
    uniformity(cs + "if id.x > 1 { workgroupBarrier(); } }", kError, "");
    uniformity(cs + "if w[0] > 1 { storageBarrier(); } }", kError, "'storageBarrier'");
    uniformity(cs + "w[0] = workgroupUniformLoad(&g[i]); }", kError, "what 'workgroupUniformLoad' is given");
    uniformity(cs + "if workgroupUniformLoad(&g[1]) > 1 { workgroupBarrier(); } }", kError, "");
}

} // namespace

int main() {
    memory();
    values();
    graphics();
    textures();
    overrides();
    subgroups();
    uniformities();
    good("nothing", "const a = 1;");
    std::cout << gCases - gWrong << " of " << gCases << " right\n";
    return gWrong ? 1 : 0;
}
