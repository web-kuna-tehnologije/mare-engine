#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

namespace mare { namespace engine { namespace rhi {

inline void depth_upload_row(unsigned char *dst, const unsigned char *src, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i) {
        uint32_t value;
        std::memcpy(&value, src + i * 4, 4);
        float depth = (float)((double)value / 4294967295.0);
        std::memcpy(dst + i * 4, &depth, 4);
    }
}

inline void depth_readback_row(unsigned char *dst, const unsigned char *src, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i) {
        float depth;
        std::memcpy(&depth, src + i * 4, 4);
        if (!(depth >= 0.0f)) depth = 0.0f;
        if (depth > 1.0f) depth = 1.0f;
        uint32_t value = (uint32_t)((double)depth * 4294967295.0 + 0.5);
        std::memcpy(dst + i * 4, &value, 4);
    }
}

inline void depth_to_float(float *dst, const uint32_t *src, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i)
        dst[i] = (float)((double)src[i] / 4294967295.0);
}

inline void target_depth_to_float(float *dst, const uint32_t *src, int width, int height) {
    for (int row = 0; row < height; ++row)
        depth_to_float(dst + (size_t)row * width, src + (size_t)(height - row - 1) * width, (size_t)width);
}

inline bool texture_buffer_bytes(int width, int height, size_t pixel_bytes, size_t &bytes) {
    if (width <= 0 || height <= 0 || pixel_bytes == 0 ||
        (size_t)width > std::numeric_limits<size_t>::max() / pixel_bytes) return false;
    const size_t row_bytes = (size_t)width * pixel_bytes;
    if ((size_t)height > std::numeric_limits<size_t>::max() / row_bytes) return false;
    bytes = row_bytes * (size_t)height;
    return true;
}

template <typename T, typename Allocator>
inline bool texture_reserve_additional(std::vector<T, Allocator> &buffer, size_t count, bool inject_failure = false) {
    if (count > buffer.max_size() - buffer.size()) return false;
    try {
        if (inject_failure) throw std::bad_alloc();
        buffer.reserve(buffer.size() + count);
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

template <typename Allocator>
inline bool texture_resize_buffer(std::vector<unsigned char, Allocator> &buffer, size_t bytes) {
    if (bytes > buffer.max_size()) return false;
    try {
        buffer.resize(bytes);
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

template <typename Allocator>
inline bool texture_upload_origin(bool framebuffer_origin, int texture_height, int &y,
                                  int width, int height, size_t pixel_bytes, const void *&data,
                                  std::vector<unsigned char, Allocator> &reversed) {
    if (!framebuffer_origin) return true;
    size_t bytes = 0;
    if (!texture_buffer_bytes(width, height, pixel_bytes, bytes) ||
        !texture_resize_buffer(reversed, bytes)) return false;
    const size_t row_bytes = (size_t)width * pixel_bytes;
    for (int row = 0; row < height; ++row)
        std::memcpy(reversed.data() + (size_t)row * row_bytes,
                    (const unsigned char *)data + (size_t)(height - row - 1) * row_bytes, row_bytes);
    y = texture_height - y - height;
    data = reversed.data();
    return true;
}

inline void texture_upload_row(unsigned char *dst, const unsigned char *src,
                               size_t pixels, size_t gpu_pixel_bytes, bool rgb) {
    if (!rgb) {
        std::memcpy(dst, src, pixels * gpu_pixel_bytes);
        return;
    }
    for (size_t i = 0; i < pixels; ++i) {
        dst[i * 4] = src[i * 3];
        dst[i * 4 + 1] = src[i * 3 + 1];
        dst[i * 4 + 2] = src[i * 3 + 2];
        dst[i * 4 + 3] = 255;
    }
}

inline void texture_readback_row(unsigned char *dst, const unsigned char *src,
                                 size_t pixels, size_t gpu_pixel_bytes, bool rgb) {
    if (!rgb) {
        std::memcpy(dst, src, pixels * gpu_pixel_bytes);
        return;
    }
    for (size_t i = 0; i < pixels; ++i) {
        dst[i * 3] = src[i * 4];
        dst[i * 3 + 1] = src[i * 4 + 1];
        dst[i * 3 + 2] = src[i * 4 + 2];
    }
}

}}}
