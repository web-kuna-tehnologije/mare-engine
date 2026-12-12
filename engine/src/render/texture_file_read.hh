#ifndef MARE_RENDER_TEXTURE_FILE_READ_HH
#define MARE_RENDER_TEXTURE_FILE_READ_HH

#include <climits>
#include <cstdio>
#include <cstdlib>

namespace mare::engine::render {

enum class texture_read_result { ok, invalid_size, allocation_failed, read_failed };

inline texture_read_result texture_read_file(
    FILE *file, unsigned char **bytes, size_t *size,
    void *(*allocate)(size_t) = std::malloc,
    size_t (*read)(void *, size_t, size_t, FILE *) = std::fread) {
    *bytes = nullptr;
    *size = 0;
    if (std::fseek(file, 0, SEEK_END) != 0) return texture_read_result::invalid_size;
    const long length = std::ftell(file);
    if (length <= 0 || length > INT_MAX || std::fseek(file, 0, SEEK_SET) != 0)
        return texture_read_result::invalid_size;
    unsigned char *data = static_cast<unsigned char *>(allocate(static_cast<size_t>(length)));
    if (!data) return texture_read_result::allocation_failed;
    if (read(data, 1, static_cast<size_t>(length), file) != static_cast<size_t>(length)) {
        std::free(data);
        return texture_read_result::read_failed;
    }
    *bytes = data;
    *size = static_cast<size_t>(length);
    return texture_read_result::ok;
}

}
#endif
