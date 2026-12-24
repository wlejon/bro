// bro_wgsl_test: the WGSL front end by modules that are right, whose
// const_asserts check the constant arithmetic, and by ones that are not, each
// with the place its error is at.

#include "webgpu/wgsl/wgsl_ast.h"

#include <iostream>

using namespace bro::webgpu::wgsl;

namespace {

int gCases = 0, gWrong = 0;

void expect(bool ok, const std::string& what) {
    ++gCases;
    if (ok) return;
    ++gWrong;
    std::cout << "FAIL " << what << "\n";
}

Options everything() {
    Options o;
    o.f16 = o.clipDistances = o.dualSourceBlending = o.subgroups = o.primitiveIndex = true;
    return o;
}

std::unique_ptr<Module> good(const std::string& name, const std::string& source) {
    std::vector<Message> messages;
    std::unique_ptr<Module> m = compile(source, everything(), messages);
    expect(m != nullptr, name);
    if (!m)
        for (const Message& x : messages) std::cout << "  " << x.line << ":" << x.column << " " << x.text << "\n";
    return m;
}

void bad(const std::string& source, uint32_t line, uint32_t column, const std::string& says) {
    std::vector<Message> messages;
    const bool compiled = compile(source, everything(), messages) != nullptr;
    const Message* first = nullptr;
    for (const Message& m : messages)
        if (m.severity == Severity::Error && !first) first = &m;
    const bool right = !compiled && first && first->line == line && first->column == column && first->text.find(says) != std::string::npos;
    expect(right, "an error at " + std::to_string(line) + ":" + std::to_string(column) + " (" + says + ") in: " + source +
                      (first ? "\n  gives " + std::to_string(first->line) + ":" + std::to_string(first->column) + " " + first->text : "\n  gives none"));
}

// A statement or some, in a fragment shader's function.
void badBody(const std::string& body, uint32_t column, const std::string& says) { bad("fn f(i: i32, u: u32, x: f32, v: vec3f) {\n" + body + "\n}", 2, column, says); }

void constants() {
    good("constants", R"(
enable f16;
const_assert 7 / 2 == 3 && -7 / 2 == -3 && -7 % 3 == -1 && 7.5 % 2 == 1.5;
const_assert (1 << 4) == 16;
const_assert (0xffu & 0x3cu) == 60 && (5 ^ 1) == 4 && ~0u == 4294967295u;
const_assert 4294967295u + 1u == 0u && 2147483647i + 1i == -2147483647 - 1;
const_assert u32(-1i) == 4294967295u && i32(3.99) == 3 && u32(-5.0) == 0u;
const_assert i32(1e20f) == 2147483520 && bool(0.5) && f32(true) == 1.0;
const_assert 0x1.8p1 == 3.0 && 1e3 == 1000.0;
const_assert !(false && 1 / 0 == 0);
const_assert min(3, 2.5) == 2.5 && clamp(9u, 1, 4) == 4 && abs(-3) == 3 && sign(-2.0) == -1;
const_assert dot(vec3(1, 2, 3), vec3(4, 5, 6)) == 32 && length(vec2(3.0, 4.0)) == 5;
const_assert all(cross(vec3(1.0, 0, 0), vec3(0, 1, 0)) == vec3(0.0, 0, 1));
const_assert determinant(mat2x2(1.0, 2, 3, 4)) == -2 && transpose(mat2x3f(1, 2, 3, 4, 5, 6))[2].y == 6;
const_assert all((mat2x2f(1, 2, 3, 4) * vec2f(1, 1)) == vec2f(4, 6)) && all((vec2f(1, 1) * mat2x2f(1, 2, 3, 4)) == vec2f(3, 7));
const_assert countOneBits(255u) == 8 && firstLeadingBit(-1) == -1 && firstTrailingBit(8u) == 3 && reverseBits(1u) == 0x80000000u;
const_assert extractBits(-1, 4, 8) == -1 && extractBits(0xabcdu, 4u, 8u) == 0xbcu && insertBits(0u, 3u, 4, 2) == 48u;
const_assert frexp(8.0).fract == 0.5 && frexp(8.0).exp == 4 && modf(-1.5).whole == -1.0 && ldexp(1.5, 3) == 12.0;
const_assert pack4x8unorm(vec4f(1, 0, 0, 1)) == 0xff0000ffu && unpack2x16float(0x3c00u).x == 1.0 && pack2x16snorm(vec2f(-1, 1)) == 0x7fff8001u;
const_assert bitcast<u32>(1.0f) == 0x3f800000u && all(bitcast<vec2<f16>>(0x40003c00u) == vec2h(1, 2));
const_assert round(2.5) == 2.0 && round(3.5) == 4.0 && smoothstep(0.0, 2.0, 1.0) == 0.5 && mix(1.0, 3.0, 0.5) == 2;
const_assert select(1, 2, true) == 2 && all(select(vec2(1, 2), vec2(3, 4), vec2(true, false)) == vec2(3, 2));
const_assert 65504.0h + 0.0h == 65504.0h && 2049.0h == 2048.0h;
const table = array(1, 2.5, 3);
const_assert table[1] == 2.5;
struct S { a: i32, b: array<vec2f, 2> }
const s = S(4, array(vec2f(1, 2), vec2f(3, 4)));
const_assert s.b[1].y == 4 && s.a == 4 && S().a == 0 && vec4(vec2(1, 2), 3, 4).wzyx.x == 4;
)");
}

void layouts() {
    const auto m = good("layouts", R"(
struct Inner { a: vec3f, b: f32, c: vec2f }
struct Outer { @size(32) x: f32, inner: Inner, @align(64) m: mat3x3f, tail: array<vec3f> }
@group(1) @binding(2) var<storage, read_write> data: Outer;
struct Late { later: Alias }
alias Alias = array<atomic<u32>, SIZE>;
const SIZE = 3 * TWO;
const TWO = 2;
var<workgroup> w: Late;
)");
    if (!m) return;
    const StructDef& inner = *m->structs[0];
    const StructDef& outer = *m->structs[1];
    expect(inner.members[1].offset == 12 && inner.members[2].offset == 16 && inner.size == 32 && inner.align == 16, "Inner's layout");
    expect(outer.members[1].offset == 32 && outer.members[2].offset == 64 && outer.members[3].offset == 112 && outer.align == 64 && outer.size == 128, "Outer's layout");
    expect(outer.members[2].type->stride == 16 && outer.members[3].type->stride == 16 && outer.members[3].type->isRuntimeArray(), "strides");
    expect(m->structs[2]->size == 24, "an array counted by a later constant");
}

void trees() {
    const auto m = good("trees", R"(
@group(0) @binding(0) var<storage, read_write> items: array<vec4f>;
fn use_it(p: ptr<function, i32>) -> i32 { return *p + 1; }
fn f(i: u32) -> f32 {
  const k = 2;
  var v = items[i];
  var n = 3;
  n += use_it(&n);
  v.y = k;
  let half = v.xy * 0.5;
  for (var j = 0; j < 4; j++) { if j == 2 { continue; } n = n << 1; }
  loop { n--; continuing { break if n < 0; } }
  switch n { case 1, 2: { return 1; } case 3, default: { } }
  return half.x + f32(n);
  n = 0;
}
)");
    if (!m) return;
    expect(m->functions.size() == 2 && m->functions[0]->name == "use_it", "a callee comes first");
    const Block& b = m->functions[1]->body;
    expect(b.size() == 9, "constants are gone and what is unreachable is dropped");
    if (b.size() != 9) return;
    const Expr& load = *b[0]->var->init;
    expect(load.kind == Expr::Kind::Load && load.args[0]->kind == Expr::Kind::Index && load.args[0]->type->isReference() && load.type == m->types.vec(m->types.f32(), 4), "a load of an element");
    expect(b[2]->op == Op::Add && b[2]->expr->kind == Expr::Kind::Call && b[2]->expr->args[0]->kind == Expr::Kind::AddressOf, "a compound assignment");
    expect(b[3]->target->kind == Expr::Kind::Index && b[3]->expr->isConst() && b[3]->expr->type == m->types.f32() && b[3]->expr->value[0].f == 2.0, "a constant is given the type of where it goes");
    expect(b[4]->var->kind == Var::Kind::Let && b[4]->var->init->args[0]->kind == Expr::Kind::Swizzle && b[4]->var->init->args[1]->type == m->types.f32(), "a vector by a scalar");
    expect(b[5]->kind == Stmt::Kind::Block && b[5]->body[1]->kind == Stmt::Kind::Loop && b[5]->body[1]->expr && b[5]->body[1]->continuing.size() == 1, "a for");
    expect(b[6]->breakIf != nullptr, "break if");
    expect(b[7]->cases.size() == 2 && b[7]->cases[1].isDefault && b[7]->cases[0].selectors.size() == 2, "a switch");
}

void reflection() {
    const auto m = good("reflection", R"(
enable subgroups;
struct Camera { matrix: mat4x4f, eye: vec3f }
@group(0) @binding(0) var<uniform> camera: Camera;
@group(0) @binding(2) var tex: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;
@group(1) @binding(0) var shadow: texture_depth_2d_array;
@group(1) @binding(1) var cmp: sampler_comparison;
@group(2) @binding(0) var out: texture_storage_2d<rgba8unorm, write>;
struct Out { @builtin(position) at: vec4f, @location(0) uv: vec2f, @location(1) @interpolate(flat) id: u32 }
@vertex fn vs(@location(0) p: vec3f, @builtin(instance_index) id: u32) -> Out {
  return Out(camera.matrix * vec4(p, 1), p.xy, id);
}
fn read(t: texture_2d<f32>, uv: vec2f) -> vec4f { let s = samp; return textureSample(t, s, uv, vec2(1, -1)); }
@fragment fn fs(in: Out, @builtin(front_facing) front: bool) -> @location(0) vec4f {
  if !front { discard; }
  return read(tex, in.uv) * textureSampleCompareLevel(shadow, cmp, in.uv, in.id, 0.5);
}
override wide = 4u;
@id(7) override scale: f32;
override twice = scale * 2;
var<workgroup> cells: array<f32, wide * 2>;
@compute @workgroup_size(wide, 2) fn cs(@builtin(global_invocation_id) id: vec3u) {
  cells[id.x % (wide * 2)] = f32(id.y);
  workgroupBarrier();
  textureStore(out, id.xy, vec4f(cells[0] * twice) + f32(textureDimensions(tex).x));
}
)");
    if (!m) return;
    const EntryPoint* vs = m->entryPoint("vs");
    const EntryPoint* fs = m->entryPoint("fs");
    const EntryPoint* cs = m->entryPoint("cs");
    expect(vs && fs && cs, "three entry points");
    if (!vs || !fs || !cs) return;
    expect(vs->inputs.size() == 2 && vs->outputs.size() == 3 && vs->outputs[2].io.interpolation == Interpolation::Flat && vs->resources.size() == 1, "the vertex shader's interface");
    expect(fs->resources.size() == 4 && fs->resources[0]->name == "samp" && fs->usesDiscard && fs->input(BuiltinValue::FrontFacing), "the fragment shader's");
    expect(fs->sampled.size() == 2 && fs->sampled[1].texture->name == "tex" && fs->sampled[1].sampler->name == "samp", "a texture sampled by way of a parameter");
    expect(cs->overrides.size() == 3 && cs->workgroupVars.size() == 1, "an override that makes another is used too");

    OverrideValues values;
    std::string error;
    expect(!resolveOverrides(*m, *cs, {}, values, error), "an override with no value");
    expect(!resolveOverrides(*m, *cs, {{"scale", 1.0}}, values, error), "an override with an id is not known by name");
    expect(!resolveOverrides(*m, *cs, {{"7", 1.0}, {"wide", 0.0}}, values, error), "a workgroup of no size");
    expect(resolveOverrides(*m, *cs, {{"7", 1.5}, {"wide", 8.0}}, values, error), "overrides: " + error);
    expect(workgroupSize(*cs, values) == std::array<uint32_t, 3>{8, 2, 1}, "the workgroup's size");
    expect(sizeOf(cs->workgroupVars[0]->type, values) == 64, "an array's size by an override");
    for (const Var* v : cs->overrides)
        if (v->name == "twice") expect(values[v][0].f == 3.0, "an override made of another");
}

void overloads() {
    good("overloads", R"(
enable subgroups;
enable f16;
@group(0) @binding(0) var a1: texture_2d_array<f32>;
@group(0) @binding(1) var ms: texture_multisampled_2d<i32>;
@group(0) @binding(2) var cube: texture_depth_cube;
@group(0) @binding(3) var s: sampler;
@group(0) @binding(4) var ex: texture_external;
@group(0) @binding(5) var<storage, read_write> counts: array<atomic<i32>>;
@group(0) @binding(6) var ints: texture_2d<u32>;
var<workgroup> flag: vec2u;
fn textures(uv: vec2f, i: i32, u: u32) -> vec4f {
  let a = textureLoad(a1, vec2i(uv), i, 0) + textureSampleLevel(a1, s, uv, u, 0.5, vec2(1, 2));
  let b: vec4i = textureLoad(ms, vec2(u, 1), 2);
  let c: f32 = textureSampleLevel(cube, s, vec3f(uv, 1), 0);
  let d: vec4u = textureGather(2, ints, s, uv);
  let e = textureSampleBaseClampToEdge(ex, s, uv) + textureLoad(ex, vec2(0, 0));
  return a * c + e + vec4f(b) + vec4f(d);
}
fn memory(i: u32) -> i32 {
  let old = atomicAdd(&counts[i], 1);
  let r = atomicCompareExchangeWeak(&counts[0], old, 5);
  atomicStore(&counts[arrayLength(&counts) - 1], r.old_value);
  let f = workgroupUniformLoad(&flag);
  return select(0, 1, r.exchanged) + i32(f.x) + subgroupAdd(1i);
}
fn shapes(x: f32, h: f16, i: i32) -> vec3f {
  var m = mat3x3f(vec3f(x), vec3(1, 2, 3), vec3f());
  m[1] *= 2;
  m[i].z = 1;
  let p = &m[2];
  p.x += x;
  (*p)[1] = f32(h);
  let q = array(1, 2, 3)[i];
  let t = 1 << u32(i);
  return m * vec3(x, 1, 2) + (vec3f(vec3i(q, t, 0)) - 1) / 2 + modf(vec3f(x)).fract;
}
)");
}

void errors() {
    bad("const a = 1;\nconst b = \xC3\xA9\xF0\x90\x90\x80 + c;", 2, 11, "is not declared");
    bad("/* \xF0\x9F\x98\x80 */ const a = c;", 1, 20, "'c' is not declared");
    bad("const a = b;\nconst b = a;", 2, 11, "defined by itself");
    bad("fn f() { let x = 1 }", 1, 20, "expected ';'");
    bad("const x = 1 / 0;", 1, 11, "division by zero");
    bad("const x: i32 = 1.5;", 1, 16, "is i32");
    bad("const x: u32 = -1;", 1, 16, "does not fit u32");
    bad("const x = 1 & 2 | 4;", 1, 17, "needs parentheses");
    bad("const x = 1 < 2 < 3;", 1, 17, "needs parentheses");
    bad("var x: i32;", 1, 5, "needs an address space");
    bad("@group(0) @binding(0) var<uniform> x: array<f32, 4>;", 1, 36, "16 bytes");
    bad("struct A { x: bool }\n@group(0) @binding(0) var<storage> a: A;", 2, 36, "cannot hold");
    bad("fn f() -> i32 { loop { } }", 1, 17, "never ends");
    bad("fn f(a: bool) -> i32 { if a { return 1; } }", 1, 43, "without returning");
    bad("fn f() { g(); }\nfn g() { f(); }", 2, 10, "calls itself");
    bad("@fragment fn f(@location(0) i: i32) { }", 1, 29, "flat");
    bad("@vertex fn f() { }", 1, 12, "position");
    bad("@compute fn f() { }", 1, 13, "@workgroup_size");
    bad("fn g(x: f32) -> f32 { return dpdx(x); }\n@compute @workgroup_size(1) fn f() { _ = g(1); }", 2, 42, "cannot be used in a compute");
    bad("fn g(a: ptr<function, i32>, b: ptr<function, i32>) { *a = *b; }\nfn f() { var x = 1; g(&x, &x); }", 2, 27, "one variable");
    bad("const_assert 1 > 2;", 1, 14, "failed");
    bad("enable nothing;", 1, 8, "no extension");
    badBody("i = 1;", 1, "cannot be assigned");
    badBody("let a = i + u;", 9, "does not take i32 and u32");
    badBody("let a = v.xr;", 9, "components");
    badBody("let a = v[3];", 11, "not within");
    badBody("let a = i / 0;", 13, "division by zero");
    badBody("let a = i << 32;", 14, "shift");
    badBody("sin(x);", 1, "has to be used");
    badBody("let a = sin(i);", 9, "does not take (i32)");
    badBody("switch i { case 1: { } }", 1, "default");
    badBody("break;", 1, "not in a loop");
    badBody("loop { if i > 0 { continue; } let k = i; continuing { _ = k; break if true; } }", 59, "skips the declaration");
    badBody("let __a = 1;", 5, "underscores");
    badBody("var p = 3; let q = &p; let r = q + 1;", 32, "does not take");
}

} // namespace

int main() {
    constants();
    layouts();
    trees();
    reflection();
    overloads();
    errors();
    std::cout << gCases - gWrong << " of " << gCases << " right\n";
    return gWrong ? 1 : 0;
}
