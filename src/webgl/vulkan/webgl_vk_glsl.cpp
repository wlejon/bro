#include "webgl/vulkan/webgl_vk_glsl.h"
#include "webgl/vulkan/webgl_vk_glsl_internal.h"
#include "webgl/vulkan/webgl_vk_spirv.h"
#include "webgl/glsl_compiler.h"

#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <SPIRV/GlslangToSpv.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <span>

namespace bro::webgl::vk::glsl {

namespace {

using detail::Dialect;
using detail::kBlockShift;
using detail::kDefaultBlockBinding;
using detail::kDefaultBlockName;
using detail::kKeywordPrefix;

const auto kMessages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);

bool startsWith(const std::string& s, size_t at, const char* prefix) {
    return s.compare(at, std::strlen(prefix), prefix) == 0;
}

bool isIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Whether `word` appears in `src` as a whole identifier outside // and /* */ comments.
bool mentions(const std::string& src, const char* word) {
    const size_t n = std::strlen(word);
    size_t i = 0;
    while (i < src.size()) {
        if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
            const size_t nl = src.find('\n', i + 2);
            if (nl == std::string::npos) return false;
            i = nl + 1;
            continue;
        }
        if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '*') {
            const size_t end = src.find("*/", i + 2);
            if (end == std::string::npos) return false;
            i = end + 2;
            continue;
        }
        if (isIdentChar(src[i])) {
            size_t j = i + 1;
            while (j < src.size() && isIdentChar(src[j])) ++j;
            if (j - i == n && src.compare(i, n, word) == 0) return true;
            i = j;
            continue;
        }
        ++i;
    }
    return false;
}

// The language a shader is written in: `#version 300 es` on its first
// directive line, else GLSL ES 1.00.
Dialect dialectOf(const std::string& src) {
    size_t at = 0;
    while (at < src.size()) {
        size_t end = src.find('\n', at);
        if (end == std::string::npos) end = src.size();
        size_t p = src.find_first_not_of(" \t\r", at);
        if (p != std::string::npos && p < end) {
            if (startsWith(src, p, "//")) {
                at = end + 1;
                continue;
            }
            if (src[p] != '#') return Dialect::Es100;
            p = src.find_first_not_of(" \t", p + 1);
            if (p == std::string::npos || !startsWith(src, p, "version")) return Dialect::Es100;
            p = src.find_first_not_of(" \t", p + 7);
            return (p != std::string::npos && startsWith(src, p, "300")) ? Dialect::Es300 : Dialect::Es100;
        }
        at = end + 1;
    }
    return Dialect::Es100;
}

// Words that are identifiers in GLSL ES but keywords of the Vulkan GLSL 450
// the source is compiled as: three.js's transmission shader has a function
// parameter named `sampler`. Each is renamed, as a whole identifier outside
// comments (in #define lines too, so a shader's own `#define texture2D
// texture` stays consistent), to kKeywordPrefix + itself; names the program
// reports (attributes, uniforms, blocks, outputs) have the prefix taken off.
// texture2D and the other texture types are ES 1.00 built-in functions
// (the preamble maps them), so they are renamed in ES 3.00 source only; the
// GLSL 450 functions ES 1.00 lacks (texture, round, inverse, ...) in ES 1.00
// source only.
bool vulkanOnlyKeyword(std::string_view id, Dialect dialect) {
    static const char* const kAlways[] = {
        "sampler", "samplerShadow", "buffer", "shared", "precise",
        "subpassInput", "subpassInputMS", "isubpassInput", "isubpassInputMS",
        "usubpassInput", "usubpassInputMS",
    };
    static const char* const kEs300[] = {
        "texture1D", "texture1DArray", "texture2D", "texture2DArray", "texture3D", "textureCube",
        "textureCubeArray", "texture2DRect", "textureBuffer", "texture2DMS", "texture2DMSArray",
        "itexture1D", "itexture1DArray", "itexture2D", "itexture2DArray", "itexture3D", "itextureCube",
        "itextureCubeArray", "itexture2DRect", "itextureBuffer", "itexture2DMS", "itexture2DMSArray",
        "utexture1D", "utexture1DArray", "utexture2D", "utexture2DArray", "utexture3D", "utextureCube",
        "utextureCubeArray", "utexture2DRect", "utextureBuffer", "utexture2DMS", "utexture2DMSArray",
    };
    // GLSL 450 built-in functions and qualifiers that GLSL ES 1.00 does not
    // have, so in ES 1.00 source they are the program's own names: Phaser's
    // sprite shader has `vec4 texture = texture2D(...)`, which the preamble's
    // texture2D -> texture mapping would otherwise collide with.
    static const char* const kEs100[] = {
        "texture", "textureProj", "textureLod", "textureProjLod", "textureGrad", "textureProjGrad",
        "textureOffset", "textureProjOffset", "textureLodOffset", "textureProjLodOffset", "textureGradOffset",
        "textureProjGradOffset", "textureSize", "textureQueryLod", "textureQueryLevels", "textureGather",
        "textureGatherOffset", "textureGatherOffsets", "textureSamples", "texelFetch", "texelFetchOffset",
        "sample", "patch", "subroutine", "smooth", "flat", "noperspective", "centroid", "layout",
        "round", "roundEven", "trunc", "modf", "isnan", "isinf", "sinh", "cosh", "tanh", "asinh", "acosh",
        "atanh", "inverse", "transpose", "determinant", "outerProduct", "fma", "frexp", "ldexp",
        "floatBitsToInt", "floatBitsToUint", "intBitsToFloat", "uintBitsToFloat", "bitCount", "findLSB",
        "findMSB", "bitfieldExtract", "bitfieldInsert", "bitfieldReverse",
    };
    for (const char* k : kAlways)
        if (id == k) return true;
    for (const char* k : dialect == Dialect::Es300 ? std::span<const char* const>(kEs300) : std::span<const char* const>(kEs100))
        if (id == k) return true;
    return false;
}

std::string renameKeywords(const std::string& src, Dialect dialect) {
    std::string out;
    out.reserve(src.size());
    size_t i = 0;
    while (i < src.size()) {
        const char c = src[i];
        if (c == '/' && i + 1 < src.size() && (src[i + 1] == '/' || src[i + 1] == '*')) {
            const bool line = src[i + 1] == '/';
            size_t end = line ? src.find('\n', i) : src.find("*/", i + 2);
            end = end == std::string::npos ? src.size() : (line ? end : end + 2);
            out.append(src, i, end - i);
            i = end;
        } else if (isIdentChar(c)) {
            size_t end = i;
            while (end < src.size() && (isIdentChar(src[end]) || (c >= '0' && c <= '9' && src[end] == '.'))) ++end;
            const std::string_view word(src.data() + i, end - i);
            if (!(c >= '0' && c <= '9') && vulkanOnlyKeyword(word, dialect)) out += kKeywordPrefix;
            out.append(word);
            i = end;
        } else {
            out.push_back(c);
            ++i;
        }
    }
    return out;
}

// Sanitize user `#extension` directives: blank WebGL 1 extensions that are core
// here (keeping line numbers) and reject desktop / SPIR-V extensions that would
// escape the WebGL shader sandbox (e.g. GL_EXT_spirv_intrinsics,
// GL_EXT_buffer_reference, GL_EXT_ray_query).
std::string sanitizeExtensions(const std::string& src, std::string& rejected) {
    static const char* const kCoreExtensions[] = {
        "GL_OES_standard_derivatives", "GL_EXT_shader_texture_lod",
        "GL_EXT_frag_depth", "GL_EXT_draw_buffers",
        "GL_EXT_clip_cull_distance", "GL_ANGLE_clip_cull_distance",
    };
    std::string out = src;
    size_t at = 0;
    while (at < out.size()) {
        size_t end = out.find('\n', at);
        if (end == std::string::npos) end = out.size();
        size_t p = out.find_first_not_of(" \t\r", at);
        if (p != std::string::npos && p < end && out[p] == '#') {
            p = out.find_first_not_of(" \t", p + 1);
            if (p != std::string::npos && p < end && startsWith(out, p, "extension")) {
                size_t nameStart = out.find_first_not_of(" \t", p + 9);
                size_t nameEnd = nameStart;
                while (nameEnd < end && isIdentChar(out[nameEnd])) ++nameEnd;
                const std::string extName =
                    (nameStart < nameEnd) ? out.substr(nameStart, nameEnd - nameStart) : std::string{};
                bool core = false;
                for (const char* ext : kCoreExtensions) {
                    if (extName == ext) { core = true; break; }
                }
                if (core) {
                    std::fill(out.begin() + static_cast<std::ptrdiff_t>(at),
                              out.begin() + static_cast<std::ptrdiff_t>(end), ' ');
                } else if (extName != "all") {
                    // Reject any non-WebGL desktop/SPIR-V extension (behavior other than disable).
                    size_t colon = out.find(':', nameEnd);
                    std::string behavior;
                    if (colon != std::string::npos && colon < end) {
                        size_t b0 = out.find_first_not_of(" \t", colon + 1);
                        size_t b1 = b0;
                        while (b1 < end && isIdentChar(out[b1])) ++b1;
                        if (b0 < b1) behavior = out.substr(b0, b1 - b0);
                    }
                    if (behavior == "require") {
                        rejected = "ERROR: extension '" + extName + "' is not supported\n";
                    } else {
                        // warn/enable/disable on unsupported extensions: blank so desktop GLSL 450
                        // cannot silently enable GL_EXT_spirv_intrinsics / GL_EXT_buffer_reference.
                        std::fill(out.begin() + static_cast<std::ptrdiff_t>(at),
                                  out.begin() + static_cast<std::ptrdiff_t>(end), ' ');
                    }
                }
            }
        }
        at = end + 1;
    }
    return out;
}

// What both stages of both dialects get. GL_EXT_spirv_intrinsics is enabled
// because with it glslang accepts a macro whose name starts with GL_.
constexpr const char* kCommonPreamble =
    "#extension GL_EXT_spirv_intrinsics : enable\n"
    "#define GL_ES 1\n";

// GLSL ES 1.00 in GLSL 450 terms.
constexpr const char* kEs100Functions =
    "#define texture2D texture\n"
    "#define texture2DProj textureProj\n"
    "#define texture2DLod textureLod\n"
    "#define texture2DProjLod textureProjLod\n"
    "#define textureCube texture\n"
    "#define textureCubeLod textureLod\n"
    "#define texture2DLodEXT textureLod\n"
    "#define texture2DProjLodEXT textureProjLod\n"
    "#define textureCubeLodEXT textureLod\n"
    "#define texture2DGradEXT textureGrad\n"
    "#define texture2DProjGradEXT textureProjGrad\n"
    "#define textureCubeGradEXT textureGrad\n";

std::string preamble(EShLanguage stage, Dialect dialect, const std::string& src, const Limits& limits) {
    std::string out = kCommonPreamble;
    if (dialect == Dialect::Es100) out += kEs100Functions;
    if (stage == EShLangVertex) {
        if (dialect == Dialect::Es100) out += "#define attribute in\n#define varying out\n";
        out += "#extension GL_EXT_spirv_intrinsics : disable\n";
        out += "#define main bro_user_main\n";
        return out;
    }

    // Every precision is highp here; stating the defaults is what keeps
    // glslang from saying so in every fragment shader's info log.
    out += "precision highp float;\nprecision highp int;\n#define GL_FRAGMENT_PRECISION_HIGH 1\n";
    out += "#extension GL_EXT_spirv_intrinsics : disable\n";
    if (dialect == Dialect::Es100) {
        out += "#define varying in\n#define gl_FragDepthEXT gl_FragDepth\n";
        if (mentions(src, "gl_FragData")) {
            out += "layout(location = 0) out vec4 bro_FragData[" + std::to_string(limits.maxDrawBuffers) + "];\n"
                   "#define gl_FragData bro_FragData\n";
        } else if (mentions(src, "gl_FragColor")) {
            out += "layout(location = 0) out vec4 bro_FragColor;\n#define gl_FragColor bro_FragColor\n";
        }
    }
    // GL's window space, through the FragmentPush mapping (webgl_vk_types.h).
    // A macro is not re-expanded inside its own replacement, so each one reads
    // the built-in it shadows.
    out += "layout(push_constant) uniform BroFragmentPush { float yOffset; float yScale; } bro_push;\n";
    if (mentions(src, "gl_FragCoord")) {
        out += "vec4 bro_fragCoord() {\n"
               "    return vec4(gl_FragCoord.x, bro_push.yOffset + bro_push.yScale * gl_FragCoord.y, gl_FragCoord.zw);\n"
               "}\n"
               "#define gl_FragCoord bro_fragCoord()\n";
    }
    if (mentions(src, "gl_PointCoord")) {
        out += "vec2 bro_pointCoord() {\n"
               "    return vec2(gl_PointCoord.x, 0.5 - bro_push.yScale * (gl_PointCoord.y - 0.5));\n"
               "}\n"
               "#define gl_PointCoord bro_pointCoord()\n";
    }
    out += "#define dFdy(p) (bro_push.yScale * dFdy(p))\n";
    return out;
}

// The vertex stage's real main, a second source string after the user's: a
// point is one pixel unless the shader says otherwise (Vulkan requires the
// size to be written), and GL's clip-space depth [-w, w] maps onto [0, w].
constexpr const char* kVertexEpilogue =
    "\n#undef main\n"
    "void main() {\n"
    "    gl_PointSize = 1.0;\n"
    "    bro_user_main();\n"
    "    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n"
    "}\n";

// glslang's info log without the line every shader gets for compiling ES
// source as GLSL 450.
std::string cleanLog(const char* log) {
    std::string out;
    std::string text = log ? log : "";
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        if (line.find("forced to be (450") == std::string::npos && !line.empty()) out += line + "\n";
        at = end + 1;
    }
    return out;
}

// One stage's source strings and preamble, kept alive for its TShader.
struct StageSource {
    Dialect dialect = Dialect::Es100;
    std::string preamble;
    std::string source;
    std::string rejected;
    const char* strings[2]{};
    int count = 0;
};

StageSource stageSource(EShLanguage stage, const std::string& src, const Limits& limits) {
    StageSource s;
    s.dialect = dialectOf(src);
    s.source = renameKeywords(sanitizeExtensions(src, s.rejected), s.dialect);
    s.preamble = preamble(stage, s.dialect, s.source, limits);
    s.strings[s.count++] = s.source.c_str();
    if (stage == EShLangVertex) s.strings[s.count++] = kVertexEpilogue;
    return s;
}

bool parse(glslang::TShader& shader, const StageSource& s, std::string& log) {
    if (!s.rejected.empty()) {
        log += s.rejected;
        return false;
    }
    shader.setStrings(s.strings, s.count);
    shader.setPreamble(s.preamble.c_str());
    shader.setEnvInput(glslang::EShSourceGlsl, shader.getStage(), glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    shader.setEnvInputVulkanRulesRelaxed();
    shader.setAutoMapBindings(true);
    shader.setAutoMapLocations(true);
    shader.setGlobalUniformBlockName(kDefaultBlockName);
    shader.setGlobalUniformSet(0);
    shader.setGlobalUniformBinding(kDefaultBlockBinding);
    shader.setShiftBinding(glslang::EResUbo, kBlockShift);
    // Version 450 forced over the source's own #version: ES 1.00 / 3.00 are
    // not languages glslang targets Vulkan from.
    const bool ok = shader.parse(GetDefaultResources(), 450, ENoProfile, true, false, kMessages);
    log += cleanLog(shader.getInfoLog());
    return ok;
}

} // namespace

namespace detail {

std::string userName(std::string name) {
    const size_t n = std::strlen(kKeywordPrefix);
    size_t pos = 0;
    while ((pos = name.find(kKeywordPrefix, pos)) != std::string::npos) {
        if (pos == 0 || !isIdentChar(name[pos - 1])) {
            name.erase(pos, n);
        } else {
            pos += n;
        }
    }
    return name;
}

std::string internalName(const std::string& name, Dialect dialect) {
    return renameKeywords(name, dialect);
}

} // namespace detail

TypeInfo typeInfo(GLenum type) {
    using K = TypeInfo::Kind;
    auto v = [](K k, uint8_t rows) { return TypeInfo{k, 1, rows}; };
    auto m = [](uint8_t cols, uint8_t rows) { return TypeInfo{K::Float, cols, rows}; };
    switch (type) {
        case GL_FLOAT: return v(K::Float, 1);
        case GL_FLOAT_VEC2: return v(K::Float, 2);
        case GL_FLOAT_VEC3: return v(K::Float, 3);
        case GL_FLOAT_VEC4: return v(K::Float, 4);
        case GL_INT: return v(K::Int, 1);
        case GL_INT_VEC2: return v(K::Int, 2);
        case GL_INT_VEC3: return v(K::Int, 3);
        case GL_INT_VEC4: return v(K::Int, 4);
        case GL_UNSIGNED_INT: return v(K::Uint, 1);
        case GL_UNSIGNED_INT_VEC2: return v(K::Uint, 2);
        case GL_UNSIGNED_INT_VEC3: return v(K::Uint, 3);
        case GL_UNSIGNED_INT_VEC4: return v(K::Uint, 4);
        case GL_BOOL: return v(K::Bool, 1);
        case GL_BOOL_VEC2: return v(K::Bool, 2);
        case GL_BOOL_VEC3: return v(K::Bool, 3);
        case GL_BOOL_VEC4: return v(K::Bool, 4);
        case GL_FLOAT_MAT2: return m(2, 2);
        case GL_FLOAT_MAT3: return m(3, 3);
        case GL_FLOAT_MAT4: return m(4, 4);
        case GL_FLOAT_MAT2x3: return m(2, 3);
        case GL_FLOAT_MAT2x4: return m(2, 4);
        case GL_FLOAT_MAT3x2: return m(3, 2);
        case GL_FLOAT_MAT3x4: return m(3, 4);
        case GL_FLOAT_MAT4x2: return m(4, 2);
        case GL_FLOAT_MAT4x3: return m(4, 3);
        case GL_SAMPLER_2D: case GL_SAMPLER_3D: case GL_SAMPLER_CUBE: case GL_SAMPLER_2D_SHADOW:
        case GL_SAMPLER_2D_ARRAY: case GL_SAMPLER_2D_ARRAY_SHADOW: case GL_SAMPLER_CUBE_SHADOW:
        case GL_INT_SAMPLER_2D: case GL_INT_SAMPLER_3D: case GL_INT_SAMPLER_CUBE: case GL_INT_SAMPLER_2D_ARRAY:
        case GL_UNSIGNED_INT_SAMPLER_2D: case GL_UNSIGNED_INT_SAMPLER_3D: case GL_UNSIGNED_INT_SAMPLER_CUBE:
        case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
            return v(K::Sampler, 1);
        default: return TypeInfo{};
    }
}

bool validateShaderComplexity(const std::string& src, std::string& log) {
    constexpr size_t kMaxShaderSourceBytes = 1024 * 1024;
    constexpr int kMaxBracketDepth = 128;
    constexpr int kMaxPreprocessorDefines = 4096;
    if (src.size() > kMaxShaderSourceBytes) {
        log = "ERROR: 0:1: shader source exceeds maximum allowed size\n";
        return false;
    }
    int depth = 0;
    int defines = 0;
    bool lineStart = true;
    for (size_t i = 0; i < src.size(); ++i) {
        const char c = src[i];
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            const size_t nl = src.find('\n', i + 2);
            if (nl == std::string::npos) break;
            i = nl;
            lineStart = true;
            continue;
        }
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            const size_t end = src.find("*/", i + 2);
            if (end == std::string::npos) break;
            i = end + 1;
            continue;
        }
        if (c == '\n') {
            lineStart = true;
            continue;
        }
        if (lineStart) {
            if (c == ' ' || c == '\t' || c == '\r') continue;
            lineStart = false;
            if (c == '#') {
                size_t p = src.find_first_not_of(" \t", i + 1);
                if (p != std::string::npos && startsWith(src, p, "define") &&
                    (p + 6 == src.size() || !isIdentChar(src[p + 6]))) {
                    if (++defines > kMaxPreprocessorDefines) {
                        log = "ERROR: 0:1: shader exceeds maximum preprocessor #define limit\n";
                        return false;
                    }
                }
            }
        }
        if (c == '(' || c == '{' || c == '[') {
            if (++depth > kMaxBracketDepth) {
                log = "ERROR: 0:1: shader exceeds maximum expression/block nesting depth\n";
                return false;
            }
        } else if (c == ')' || c == '}' || c == ']') {
            if (depth > 0) --depth;
        }
    }
    return true;
}

bool compile(const std::string& source, GLenum type, std::string& log, bool webgl1) {
    log.clear();
    if (!validateShaderComplexity(source, log)) return false;
    if (webgl1 && dialectOf(source) == Dialect::Es300) {
        log = "ERROR: 0:1: '300' : version number not supported\n";
        return false;
    }
    auto lock = webgl::acquireGlslang();
    if (!lock.owns_lock()) {
        log = "ERROR: the shader compiler failed to initialise\n";
        return false;
    }
    const EShLanguage stage = type == GL_VERTEX_SHADER ? EShLangVertex : EShLangFragment;
    const StageSource src = stageSource(stage, source, Limits{});
    glslang::TShader shader(stage);
    return parse(shader, src, log);
}

LinkResult link(const std::string& vertexSource, const std::string& fragmentSource,
                const std::unordered_map<std::string, GLuint>& boundAttribs, const Limits& limits,
                const FeedbackRequest& feedback) {
    LinkResult result;
    if (!validateShaderComplexity(vertexSource, result.log) ||
        !validateShaderComplexity(fragmentSource, result.log)) {
        return result;
    }
    auto lock = webgl::acquireGlslang();
    if (!lock.owns_lock()) {
        result.log = "ERROR: the shader compiler failed to initialise\n";
        return result;
    }

    StageSource vsSrc = stageSource(EShLangVertex, vertexSource, limits);
    const StageSource fsSrc = stageSource(EShLangFragment, fragmentSource, limits);
    // Capturing: what the vertex stage outputs decides the layout, so it is
    // parsed once to read them, then again with the capturing main.
    std::string capture;
    if (!feedback.varyings.empty()) {
        glslang::TShader probe(EShLangVertex);
        if (!parse(probe, vsSrc, result.log) ||
            !detail::feedbackInterface(probe, feedback, result.iface, result.log))
            return result;
        capture = detail::captureEpilogue(result.iface);
        vsSrc.strings[1] = capture.c_str();
    }
    // The program refers to its shaders, so they outlive it.
    glslang::TShader vs(EShLangVertex);
    glslang::TShader fs(EShLangFragment);
    if (!parse(vs, vsSrc, result.log) || !parse(fs, fsSrc, result.log)) return result;
    const std::vector<detail::DeclaredInput> declared = detail::declaredInputs(vs);

    glslang::TProgram program;
    program.addShader(&vs);
    program.addShader(&fs);
    if (!program.link(kMessages)) {
        result.log += cleanLog(program.getInfoLog());
        return result;
    }
    std::unique_ptr<glslang::TIoMapResolver> resolver(program.getGlslIoResolver(EShLangVertex));
    std::unique_ptr<glslang::TIoMapper> mapper(glslang::GetGlslIoMapper());
    if (!program.mapIO(resolver.get(), mapper.get())) {
        result.log += cleanLog(program.getInfoLog());
        return result;
    }
    program.buildReflection(EShReflectionStrictArraySuffix | EShReflectionBasicArraySuffix |
                            EShReflectionAllBlockVariables | EShReflectionSeparateBuffers);

    if (!detail::placeAttributes(program, declared, boundAttribs, limits, result.iface, result.log)) return result;
    detail::reflectUniforms(program, result.iface);
    detail::reflectOutputs(program, result.iface);

    glslang::SpvOptions options;
    options.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(EShLangVertex), result.vertSpirv, &options);
    glslang::GlslangToSpv(*program.getIntermediate(EShLangFragment), result.fragSpirv, &options);
    if (result.vertSpirv.empty() || result.fragSpirv.empty()) {
        result.log += "ERROR: SPIR-V generation failed\n";
        return result;
    }

    std::unordered_map<std::string, uint32_t> locations;
    const Dialect vsDialect = dialectOf(vertexSource);
    for (const VkAttribInfo& a : result.iface.attribs)
        locations[detail::internalName(a.name, vsDialect)] = static_cast<uint32_t>(a.location);
    if (!spirv::setInputLocations(result.vertSpirv, locations)) {
        result.log += "ERROR: could not place the vertex attributes\n";
        return result;
    }
    spirv::sanitizeFragmentInputs(result.vertSpirv, result.fragSpirv);
    spirv::stripRelaxedPrecision(result.vertSpirv);
    spirv::stripRelaxedPrecision(result.fragSpirv);
    spirv::zeroInitializeVariables(result.vertSpirv);
    spirv::zeroInitializeVariables(result.fragSpirv);
    result.ok = true;
    return result;
}

} // namespace bro::webgl::vk::glsl
