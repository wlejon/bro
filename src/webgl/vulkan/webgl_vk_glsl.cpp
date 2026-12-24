#include "webgl/vulkan/webgl_vk_glsl.h"

namespace bro::webgl::vk::glsl {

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

std::shared_ptr<const essl::Shader> compile(const std::string& source, GLenum type, const Limits& limits,
                                            std::string& log, bool webgl1) {
    log.clear();
    constexpr size_t kMaxSourceBytes = 1024 * 1024;
    if (source.size() > kMaxSourceBytes) {
        log = "ERROR: 0:1: '' : the shader's source is larger than 1 MiB\n";
        return nullptr;
    }
    std::shared_ptr<const essl::Shader> shader =
        essl::parse(source, type == GL_VERTEX_SHADER ? essl::Stage::Vertex : essl::Stage::Fragment, limits, log);
    if (shader && webgl1 && shader->dialect == essl::Dialect::Es300) {
        log = "ERROR: 0:1: '300' : version number not supported\n";
        return nullptr;
    }
    return shader;
}

} // namespace bro::webgl::vk::glsl
