#include "scene2d.hh"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace mare::two_d {
namespace {
bool positive(float value) { return std::isfinite(value) && value > 0; }

const char *vertex_shader =
    "in vec2 a_pos; in vec2 a_uv; in vec4 a_color;\n"
    "uniform vec4 u_camera; out vec2 v_uv; out vec4 v_color;\n"
    "void main() { vec2 p = (a_pos - u_camera.xy) / u_camera.zw;\n"
    "gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);\n"
    "v_uv = a_uv; v_color = a_color; }\n";
const char *fragment_shader =
    "in vec2 v_uv; in vec4 v_color; uniform sampler2D u_texture; out vec4 fragColor;\n"
    "void main() { fragColor = texture(u_texture, v_uv) * v_color; }\n";
const rhi_attr_t attrs[] = {
    { "a_pos", 0, 2, 0, 0 }, { "a_uv", 0, 2, 2 * sizeof(float), 0 },
    { "a_color", 0, 4, 4 * sizeof(float), 0 }
};
const rhi_layout_t layout = { attrs, 3, { sizeof(Vertex), 0 } };
const char *uniforms[] = { "u_camera", "u_texture", nullptr };
}

std::array<Vertex, 6> vertices(const Sprite &s) {
    const float cx = s.bounds.x + s.bounds.w * .5f, cy = s.bounds.y + s.bounds.h * .5f;
    const float c = std::cos(s.rotation), sn = std::sin(s.rotation);
    const float x[] = { -.5f, .5f, -.5f, .5f, .5f, -.5f };
    const float y[] = { -.5f, -.5f, .5f, -.5f, .5f, .5f };
    std::array<Vertex, 6> result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        float px = x[i] * s.bounds.w, py = y[i] * s.bounds.h;
        result[i] = { cx + px * c - py * sn, cy + px * sn + py * c,
                      s.uv.x + (x[i] + .5f) * s.uv.w, s.uv.y + (y[i] + .5f) * s.uv.h,
                      s.color.r, s.color.g, s.color.b, s.color.a };
    }
    return result;
}

Animation::Animation(std::vector<Frame> frames, bool loop) : frames_(std::move(frames)), loop_(loop) {
    if (frames_.empty()) throw std::invalid_argument("animation requires at least one frame");
    for (const auto &f : frames_) {
        if (!std::isfinite(f.duration) || f.duration <= 0)
            throw std::invalid_argument("animation frame duration must be finite and positive");
        duration_ += f.duration;
    }
    if (!std::isfinite(duration_)) throw std::invalid_argument("animation duration is too large");
}

const Frame &Animation::frame(double elapsed) const {
    if (!std::isfinite(elapsed) || elapsed < 0)
        throw std::invalid_argument("animation elapsed time must be finite and nonnegative");
    if (loop_) elapsed = std::fmod(elapsed, duration_);
    else if (elapsed >= duration_) return frames_.back();
    for (const auto &f : frames_) {
        if (elapsed < f.duration) return f;
        elapsed -= f.duration;
    }
    return frames_.back();
}

Tilemap::Tilemap(int width, int height, float tile_width, float tile_height)
    : width_(width), height_(height), tile_width_(tile_width), tile_height_(tile_height) {
    if (width <= 0 || height <= 0 || !positive(tile_width) || !positive(tile_height) ||
        static_cast<std::size_t>(width) > std::numeric_limits<std::size_t>::max() / static_cast<std::size_t>(height))
        throw std::invalid_argument("invalid tilemap dimensions");
    tiles_.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), -1);
}
std::size_t Tilemap::index(int x, int y) const {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) throw std::out_of_range("tile coordinates");
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x);
}
void Tilemap::set(int x, int y, int tile) {
    if (tile < -1) throw std::invalid_argument("tile index must be -1 or nonnegative");
    tiles_[index(x, y)] = tile;
}
int Tilemap::get(int x, int y) const { return tiles_[index(x, y)]; }
std::vector<Sprite> Tilemap::sprites(const std::vector<Rect> &atlas, float x, float y) const {
    std::vector<Sprite> result;
    for (int row = 0; row < height_; ++row) for (int col = 0; col < width_; ++col) {
        int tile = get(col, row);
        if (tile < 0) continue;
        if (static_cast<std::size_t>(tile) >= atlas.size()) throw std::out_of_range("tile atlas index");
        Sprite s;
        s.bounds = { x + col * tile_width_, y + row * tile_height_, tile_width_, tile_height_ };
        s.uv = atlas[static_cast<std::size_t>(tile)];
        result.push_back(s);
    }
    return result;
}

physics::BodyRef Body::ref() { return { &x, &y, &vx, &vy, &angular_velocity, inverse_mass, inverse_inertia }; }
void integrate(Body &b, float seconds) {
    if (!std::isfinite(seconds) || seconds < 0) throw std::invalid_argument("invalid physics timestep");
    if (b.inverse_mass > 0) { b.x += b.vx * seconds; b.y += b.vy * seconds; }
}
physics::ContactResult collide(Body &a, float ra, Body &b, float rb, const physics::ContactParams &p) {
    if (!positive(ra) || !positive(rb)) throw std::invalid_argument("disc radius must be positive");
    physics::ContactResult result;
    physics::resolve_disc_contact(a.ref(), a.x, a.y, ra, b.ref(), b.x, b.y, rb, p, &result);
    return result;
}

Renderer::Renderer() {
    rhi_pipeline_desc_t desc{};
    desc.vs = vertex_shader; desc.fs = fragment_shader; desc.layout = &layout;
    desc.uniforms = uniforms; desc.blend = RHI_BLEND_ALPHA;
    pipeline_ = rhi_pipeline_make(&desc);
    if (!pipeline_.id) throw std::runtime_error("2D renderer requires an active graphics device");
    const auto initial = vertices(Sprite{});
    geometry_ = rhi_geometry_make(&layout, initial.data(), static_cast<int>(initial.size()), nullptr, 0);
    if (!geometry_.vao) {
        rhi_pipeline_destroy(&pipeline_);
        throw std::runtime_error("could not create 2D geometry");
    }
}
Renderer::~Renderer() {
    rhi_geometry_free(&geometry_);
    rhi_pipeline_destroy(&pipeline_);
}
void Renderer::draw(const Sprite &sprite, const rhi_texture_t &texture, const Rect &camera) {
    if (!positive(camera.w) || !positive(camera.h) || !texture.id)
        throw std::invalid_argument("2D drawing requires a valid camera and texture");
    const auto data = vertices(sprite);
    rhi_geometry_update(&geometry_, data.data(), static_cast<int>(data.size()));
    rhi_pipeline_bind(&pipeline_);
    rhi_set_f4(rhi_uniform(&pipeline_, "u_camera"), camera.x, camera.y, camera.w, camera.h);
    rhi_set_i1(rhi_uniform(&pipeline_, "u_texture"), 0);
    rhi_texture_bind(0, &texture);
    rhi_draw(&geometry_, 0);
}

} // namespace mare::two_d
