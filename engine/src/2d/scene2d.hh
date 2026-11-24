#ifndef MARE_2D_SCENE2D_HH
#define MARE_2D_SCENE2D_HH

#include <array>
#include <cstddef>
#include <vector>
#include "physics/rigid2d.hh"
#include "render/rhi.h"

namespace mare::two_d {

struct Rect { float x = 0, y = 0, w = 1, h = 1; };
struct Color { float r = 1, g = 1, b = 1, a = 1; };
struct Sprite {
    Rect bounds;
    Rect uv;
    Color color;
    float rotation = 0;
};
struct Vertex { float x, y, u, v, r, g, b, a; };

// Coordinates are top-left origin, with rotation about the sprite's center.
std::array<Vertex, 6> vertices(const Sprite &sprite);

struct Frame { Rect uv; double duration; };
class Animation {
public:
    Animation(std::vector<Frame> frames, bool loop = true);
    const Frame &frame(double elapsed) const;
    double duration() const { return duration_; }
private:
    std::vector<Frame> frames_;
    double duration_ = 0;
    bool loop_;
};

class Tilemap {
public:
    Tilemap(int width, int height, float tile_width, float tile_height);
    void set(int x, int y, int tile);
    int get(int x, int y) const;
    // Tiles refer to entries in the supplied atlas; -1 denotes an empty cell.
    std::vector<Sprite> sprites(const std::vector<Rect> &atlas, float x = 0, float y = 0) const;
private:
    std::size_t index(int x, int y) const;
    int width_, height_;
    float tile_width_, tile_height_;
    std::vector<int> tiles_;
};

struct Body {
    float x = 0, y = 0, vx = 0, vy = 0, angular_velocity = 0;
    float inverse_mass = 1, inverse_inertia = 0;
    physics::BodyRef ref();
};
void integrate(Body &body, float seconds);
physics::ContactResult collide(Body &a, float radius_a, Body &b, float radius_b,
                               const physics::ContactParams &params = {});

// The renderer borrows textures. Construct and destroy it with its RHI context current.
class Renderer {
public:
    Renderer();
    ~Renderer();
    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;
    void draw(const Sprite &sprite, const rhi_texture_t &texture, const Rect &camera);
private:
    rhi_pipeline_t pipeline_{};
    rhi_geometry_t geometry_{};
};

} // namespace mare::two_d
#endif
