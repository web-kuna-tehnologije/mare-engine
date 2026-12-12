#ifndef MARE_NATIVE_SHADER_PACKAGE_HH
#define MARE_NATIVE_SHADER_PACKAGE_HH

#include "render/rhi.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace mare::engine::rhi {

static inline bool native_game_tessellation_test_enabled() {
#if defined(MARE_EXPERIMENTAL_NATIVE_GAME_PASSES) && defined(MARE_TEST_NATIVE_GAME_INTEGRATION)
    // On by default so native frames match GL's tessellated sea and terrain; "0" selects the
    // untessellated fallbacks (MARE_TEST_NATIVE_TESSELLATION=0).
    const char *option = std::getenv("MARE_TEST_NATIVE_TESSELLATION");
    return !option || std::strcmp(option, "0") != 0;
#else
    return false;
#endif
}

struct NativeShaderAttribute {
    const char *name;
    int components;
};

enum class NativeUniformKind { f1, f2, f3, f4, i1, mat4 };

struct NativeShaderUniform {
    const char *name;
    NativeUniformKind kind;
    unsigned offset, count, array_stride;
};

struct NativeShaderSampler {
    const char *name;
    unsigned binding, stages;
    bool shadow = false;
};

enum : unsigned {
    NATIVE_STAGE_VERTEX = 1, NATIVE_STAGE_FRAGMENT = 2, NATIVE_STAGE_GEOMETRY = 4,
    NATIVE_STAGE_CONTROL = 8, NATIVE_STAGE_EVALUATION = 16
};

struct NativeDepthShader {
    const uint32_t *spirv = nullptr;
    size_t spirv_bytes = 0;
    const uint32_t *flipped_spirv = nullptr;
    size_t flipped_spirv_bytes = 0;
    const unsigned char *dxil = nullptr;
    size_t dxil_bytes = 0;
    const unsigned char *flipped_dxil = nullptr;
    size_t flipped_dxil_bytes = 0;
};

struct NativeGeometryShader {
    const char *source = nullptr;
    const uint32_t *spirv = nullptr;
    size_t spirv_bytes = 0;
    const unsigned char *dxil = nullptr;
    size_t dxil_bytes = 0;
};

struct NativeShaderPackage {
    const char *vertex_source, *fragment_source;
    const NativeShaderAttribute *attributes;
    size_t attribute_count;
    const uint32_t *vertex_spirv;
    size_t vertex_spirv_bytes;
    const uint32_t *fragment_spirv;
    size_t fragment_spirv_bytes;
    const uint32_t *fragment_flipped_spirv;
    size_t fragment_flipped_spirv_bytes;
    const unsigned char *vertex_dxil;
    size_t vertex_dxil_bytes;
    const unsigned char *fragment_dxil;
    size_t fragment_dxil_bytes;
    const unsigned char *fragment_flipped_dxil;
    size_t fragment_flipped_dxil_bytes;
    unsigned uniform_binding, uniform_bytes, uniform_stages;
    const NativeShaderUniform *uniforms;
    size_t uniform_count;
    const NativeShaderSampler *samplers;
    size_t sampler_count;
    rhi_blend_t blend;
    const char *positive_vec2;
    const char *origin_mask = nullptr;
    NativeDepthShader depth_shader = {};
    const char *framebuffer_height = nullptr;
    unsigned vertex_origin_mask = 0;
    bool lines = false;
    NativeGeometryShader geometry_shader = {};
    NativeGeometryShader control_shader = {}, evaluation_shader = {};
    int patch_vertices = 0;
    unsigned evaluation_origin_mask = 0;
};

inline const NativeShaderPackage *find_native_shader_package(
    const NativeShaderPackage *packages, size_t count, const rhi_pipeline_desc_t *desc) {
    if ((!packages && count) || !desc || !desc->vs || !desc->fs || !desc->layout || desc->layout->nattrs < 0 ||
        (desc->layout->nattrs && !desc->layout->attrs))
        return nullptr;
    for (size_t i = 0; i < count; ++i) {
        const NativeShaderPackage &package = packages[i];
        if (!package.vertex_source || !package.fragment_source ||
            (package.attribute_count && !package.attributes)) continue;
        if (std::strcmp(package.vertex_source, desc->vs) ||
            std::strcmp(package.fragment_source, desc->fs) ||
            (!!package.geometry_shader.source != !!desc->gs) ||
            (desc->gs && std::strcmp(package.geometry_shader.source, desc->gs)) ||
            (!!package.control_shader.source != !!desc->tcs) ||
            (!!package.evaluation_shader.source != !!desc->tes) ||
            (!!desc->tcs != !!desc->tes) ||
            (desc->tcs && (std::strcmp(package.control_shader.source, desc->tcs) ||
                          std::strcmp(package.evaluation_shader.source, desc->tes))) ||
            package.patch_vertices != desc->patch_verts ||
            (desc->tcs && (desc->gs || desc->lines ||
                          (desc->patch_verts != 3 && desc->patch_verts != 4))) ||
            package.attribute_count != (size_t)desc->layout->nattrs)
            continue;
        size_t attribute = 0;
        for (; attribute < package.attribute_count; ++attribute) {
            const rhi_attr_t &candidate = desc->layout->attrs[attribute];
            if (!package.attributes[attribute].name || !candidate.name ||
                std::strcmp(package.attributes[attribute].name, candidate.name) ||
                package.attributes[attribute].components != candidate.components)
                break;
        }
        if (attribute == package.attribute_count) return &package;
    }
    return nullptr;
}

class NativeUniformState {
public:
    bool init(const NativeShaderPackage &package) {
        if (!package.uniform_bytes || !package.uniform_stages ||
            (package.uniform_stages & ~(NATIVE_STAGE_VERTEX | NATIVE_STAGE_GEOMETRY | NATIVE_STAGE_FRAGMENT |
                                       NATIVE_STAGE_CONTROL | NATIVE_STAGE_EVALUATION)) ||
            ((package.uniform_stages & NATIVE_STAGE_GEOMETRY) && !package.geometry_shader.source) ||
            ((package.uniform_stages & NATIVE_STAGE_CONTROL) && !package.control_shader.source) ||
            ((package.uniform_stages & NATIVE_STAGE_EVALUATION) && !package.evaluation_shader.source) ||
            (!!package.control_shader.source != !!package.evaluation_shader.source) ||
            (package.control_shader.source ?
                (package.geometry_shader.source || package.lines ||
                 (package.patch_vertices != 3 && package.patch_vertices != 4)) : package.patch_vertices != 0) ||
            (package.uniform_count && !package.uniforms) ||
            (package.sampler_count && !package.samplers))
            return false;
        size_t locations = 0;
        bool positive_vec2_found = !package.positive_vec2;
        for (size_t i = 0; i < package.uniform_count; ++i) {
            const NativeShaderUniform &uniform = package.uniforms[i];
            const size_t bytes = uniform_size(uniform.kind);
            const size_t alignment = uniform.array_stride ? 16 : uniform_alignment(uniform.kind);
            if (!uniform.name || !*uniform.name || !bytes || !uniform.count ||
                !alignment || uniform.offset % alignment || uniform.offset > package.uniform_bytes ||
                bytes > package.uniform_bytes - uniform.offset ||
                (uniform.count > 1 && !uniform.array_stride) ||
                (uniform.array_stride && (uniform.array_stride < bytes || uniform.array_stride % 16 ||
                 (size_t)(uniform.count - 1) >
                    (package.uniform_bytes - uniform.offset - bytes) / uniform.array_stride)) ||
                uniform.count > (size_t)std::numeric_limits<int>::max() - locations)
                return false;
            for (size_t j = 0; j < i; ++j)
                if (!std::strcmp(package.uniforms[j].name, uniform.name)) return false;
            locations += uniform.count;
            if (package.positive_vec2 && uniform.kind == NativeUniformKind::f2 &&
                !std::strcmp(package.positive_vec2, uniform.name))
                positive_vec2_found = true;
        }
        if (package.sampler_count > (size_t)std::numeric_limits<int>::max() - locations) return false;
        for (size_t i = 0; i < package.sampler_count; ++i) {
            const NativeShaderSampler &sampler = package.samplers[i];
            if (!sampler.name || !*sampler.name || !sampler.stages ||
                (sampler.stages & ~(NATIVE_STAGE_VERTEX | NATIVE_STAGE_GEOMETRY | NATIVE_STAGE_FRAGMENT |
                                    NATIVE_STAGE_CONTROL | NATIVE_STAGE_EVALUATION)) ||
                ((sampler.stages & NATIVE_STAGE_GEOMETRY) && !package.geometry_shader.source) ||
                ((sampler.stages & NATIVE_STAGE_CONTROL) && !package.control_shader.source) ||
                ((sampler.stages & NATIVE_STAGE_EVALUATION) && !package.evaluation_shader.source) ||
                sampler.binding == package.uniform_binding)
                return false;
            for (size_t j = 0; j < package.uniform_count; ++j)
                if (!std::strcmp(package.uniforms[j].name, sampler.name)) return false;
            for (size_t j = 0; j < i; ++j)
                if (!std::strcmp(package.samplers[j].name, sampler.name) ||
                    package.samplers[j].binding == sampler.binding) return false;
        }
        if (!positive_vec2_found) return false;
        package_ = &package;
        bytes_.assign(package.uniform_bytes, 0);
        sampler_slots_.assign(package.sampler_count, 0);
        uniform_locations_ = locations;
        return true;
    }

    int location(const char *name) const {
        if (!package_ || !name) return -1;
        size_t location = 0;
        for (size_t i = 0; i < package_->uniform_count; ++i) {
            const NativeShaderUniform &uniform = package_->uniforms[i];
            const size_t length = std::strlen(uniform.name);
            if (!std::strcmp(name, uniform.name)) return (int)location;
            if (uniform.array_stride && !std::strncmp(name, uniform.name, length) && name[length] == '[') {
                const char *p = name + length + 1;
                size_t index = 0;
                if (*p < '0' || *p > '9') return -1;
                while (*p >= '0' && *p <= '9') {
                    const size_t digit = (size_t)(*p++ - '0');
                    if (index > (uniform.count - 1) / 10 ||
                        (index == (uniform.count - 1) / 10 && digit > (uniform.count - 1) % 10))
                        return -1;
                    index = index * 10 + digit;
                }
                if (*p == ']' && !p[1] && index < uniform.count) return (int)(location + index);
            }
            location += uniform.count;
        }
        for (size_t i = 0; i < package_->sampler_count; ++i)
            if (!std::strcmp(name, package_->samplers[i].name)) return (int)(location + i);
        return -1;
    }

    bool set_values(int location, NativeUniformKind kind, const float *values, int count) {
        if (location == -1 || count == 0) return true;
        if (!package_ || location < 0 || count < 0 || !values || kind == NativeUniformKind::i1)
            return false;
        unsigned element = 0;
        const NativeShaderUniform *uniform = uniform_at((size_t)location, element);
        if (!uniform || uniform->kind != kind || (unsigned)count > uniform->count - element) return false;
        const size_t size = uniform_size(kind);
        const size_t stride = uniform->count > 1 ? uniform->array_stride : size;
        for (int i = 0; i < count; ++i)
            std::memcpy(bytes_.data() + uniform->offset + (element + (size_t)i) * stride,
                        reinterpret_cast<const unsigned char *>(values) + (size_t)i * size, size);
        return true;
    }

    const NativeShaderUniform *uniform_info(int location) const {
        unsigned element = 0;
        return package_ && location >= 0 ? uniform_at((size_t)location, element) : nullptr;
    }

    bool set_integer(int location, int value, unsigned texture_slots) {
        if (location == -1) return true;
        if (!package_ || location < 0) return false;
        if ((size_t)location >= uniform_locations_) {
            const size_t sampler = (size_t)location - uniform_locations_;
            if (sampler >= sampler_slots_.size() || value < 0 || (unsigned)value >= texture_slots) return false;
            sampler_slots_[sampler] = value;
            return true;
        }
        unsigned element = 0;
        const NativeShaderUniform *uniform = uniform_at((size_t)location, element);
        if (!uniform || uniform->kind != NativeUniformKind::i1) return false;
        const size_t stride = uniform->count > 1 ? uniform->array_stride : sizeof value;
        std::memcpy(bytes_.data() + uniform->offset + element * stride, &value, sizeof value);
        return true;
    }

    bool valid_required_vec2() const {
        if (!package_ || !package_->positive_vec2) return package_ != nullptr;
        const NativeShaderUniform *uniform = find_uniform(package_->positive_vec2, NativeUniformKind::f2);
        if (!uniform) return false;
        float values[2];
        std::memcpy(values, bytes_.data() + uniform->offset, sizeof values);
        return std::isfinite(values[0]) && std::isfinite(values[1]) && values[0] > 0 && values[1] > 0;
    }

    const unsigned char *data() const { return bytes_.data(); }
    int sampler_slot(size_t index) const { return sampler_slots_[index]; }

private:
    static size_t uniform_size(NativeUniformKind kind) {
        switch (kind) {
        case NativeUniformKind::f1: case NativeUniformKind::i1: return 4;
        case NativeUniformKind::f2: return 8;
        case NativeUniformKind::f3: return 12;
        case NativeUniformKind::f4: return 16;
        case NativeUniformKind::mat4: return 64;
        }
        return 0;
    }

    static size_t uniform_alignment(NativeUniformKind kind) {
        switch (kind) {
        case NativeUniformKind::f1: case NativeUniformKind::i1: return 4;
        case NativeUniformKind::f2: return 8;
        case NativeUniformKind::f3: case NativeUniformKind::f4:
        case NativeUniformKind::mat4: return 16;
        }
        return 0;
    }

    const NativeShaderUniform *find_uniform(const char *name, NativeUniformKind kind) const {
        if (!package_) return nullptr;
        for (size_t i = 0; i < package_->uniform_count; ++i)
            if (package_->uniforms[i].kind == kind && !std::strcmp(package_->uniforms[i].name, name))
                return &package_->uniforms[i];
        return nullptr;
    }

    const NativeShaderUniform *uniform_at(size_t location, unsigned &element) const {
        for (size_t i = 0; i < package_->uniform_count; ++i) {
            const NativeShaderUniform &uniform = package_->uniforms[i];
            if (location < uniform.count) {
                element = (unsigned)location;
                return &uniform;
            }
            location -= uniform.count;
        }
        return nullptr;
    }

    const NativeShaderPackage *package_ = nullptr;
    std::vector<unsigned char> bytes_;
    std::vector<int> sampler_slots_;
    size_t uniform_locations_ = 0;
};

inline bool init_native_sampler_state(const NativeShaderPackage &package, NativeUniformState &uniforms,
                                      int &origin_mask_location) {
    origin_mask_location = -1;
    if ((package.sampler_count && !package.samplers) || (package.uniform_count && !package.uniforms) ||
        package.sampler_count > 31 || (package.sampler_count > 1 && !package.origin_mask) ||
        (!package.sampler_count && package.origin_mask) ||
        (package.vertex_origin_mask && (!package.origin_mask ||
         !(package.uniform_stages & NATIVE_STAGE_VERTEX) ||
         package.vertex_origin_mask >> package.sampler_count)))
        return false;
    for (size_t i = 0; i < package.sampler_count; ++i)
        if ((package.vertex_origin_mask & (1u << i)) &&
            !(package.samplers[i].stages & NATIVE_STAGE_VERTEX))
            return false;
    if (package.origin_mask) {
        bool valid_mask = false;
        for (size_t i = 0; i < package.uniform_count; ++i) {
            const NativeShaderUniform &uniform = package.uniforms[i];
            if (uniform.name && !std::strcmp(uniform.name, package.origin_mask))
                valid_mask = uniform.kind == NativeUniformKind::i1 && uniform.count == 1;
        }
        origin_mask_location = uniforms.location(package.origin_mask);
        if (!valid_mask || origin_mask_location < 0 ||
            !uniforms.set_integer(origin_mask_location, 0, 0)) return false;
    }
    return true;
}

inline bool init_native_framebuffer_height(const NativeShaderPackage &package, NativeUniformState &uniforms,
                                           int &height_location) {
    height_location = -1;
    if (!package.framebuffer_height) return true;
    if (!(package.uniform_stages & NATIVE_STAGE_FRAGMENT)) return false;
    for (size_t i = 0; i < package.uniform_count; ++i) {
        const NativeShaderUniform &uniform = package.uniforms[i];
        if (uniform.name && !std::strcmp(uniform.name, package.framebuffer_height)) {
            if (uniform.kind != NativeUniformKind::f1 || uniform.count != 1) return false;
            height_location = uniforms.location(package.framebuffer_height);
            return height_location >= 0;
        }
    }
    return false;
}

} // namespace mare::engine::rhi

#endif
