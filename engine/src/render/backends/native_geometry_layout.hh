#ifndef MARE_NATIVE_GEOMETRY_LAYOUT_HH
#define MARE_NATIVE_GEOMETRY_LAYOUT_HH

#include "render/rhi.h"
#include "core/diag.h"
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace mare::engine::rhi {

struct NativeAttribute {
    std::string name;
    int buffer, components, offset, divisor;
};

struct NativeGeometryLayout {
    int stride[2] = {};
    std::vector<NativeAttribute> attributes;
};

inline bool native_geometry_uses_instances(const NativeGeometryLayout &layout) {
    for (const NativeAttribute &attribute : layout.attributes)
        if (attribute.buffer == 1) return true;
    return false;
}

inline bool copy_native_geometry_layout(const rhi_layout_t *source, NativeGeometryLayout &out,
                                        int *failure_countdown = nullptr) {
    if (!source || source->stride[0] <= 0 || source->stride[1] < 0 ||
        source->nattrs < 0 || (source->nattrs && !source->attrs))
        return false;
    NativeGeometryLayout result;
    result.stride[0] = source->stride[0];
    result.stride[1] = source->stride[1];
    try {
        for (int i = 0; i < source->nattrs; ++i) {
            const rhi_attr_t &attr = source->attrs[i];
            if (!attr.name || !*attr.name || attr.buffer < 0 || attr.buffer > 1 ||
                attr.components < 1 || attr.components > 4 || attr.offset < 0 ||
                attr.divisor != attr.buffer || attr.offset % (int)sizeof(float) ||
                result.stride[attr.buffer] < attr.components * (int)sizeof(float) ||
                attr.offset > result.stride[attr.buffer] - attr.components * (int)sizeof(float))
                return false;
            for (const NativeAttribute &existing : result.attributes)
                if (existing.name == attr.name) return false;
            if (failure_countdown && *failure_countdown > 0 && --*failure_countdown == 0)
                throw std::bad_alloc();
            result.attributes.push_back({attr.name, attr.buffer, attr.components, attr.offset, attr.divisor});
        }
    } catch (const std::bad_alloc &) {
        LOG_ERROR("rhi", "cannot allocate native geometry layout");
        return false;
    }
    out = std::move(result);
    return true;
}

inline bool same_native_geometry_layout(const NativeGeometryLayout &a, const NativeGeometryLayout &b) {
    if (a.stride[0] != b.stride[0] || a.stride[1] != b.stride[1] ||
        a.attributes.size() != b.attributes.size())
        return false;
    for (size_t i = 0; i < a.attributes.size(); ++i) {
        const NativeAttribute &left = a.attributes[i], &right = b.attributes[i];
        if (left.name != right.name || left.buffer != right.buffer ||
            left.components != right.components || left.offset != right.offset ||
            left.divisor != right.divisor)
            return false;
    }
    return true;
}

} // namespace mare::engine::rhi

#endif
