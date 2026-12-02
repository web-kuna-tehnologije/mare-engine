#version 450
// The sky pass in Vulkan dialect (docs/archive/ROADMAP.md "port a real pass to Vulkan"), vertex half:
// a fullscreen triangle from gl_VertexIndex - no vertex buffer at all, where the GL side draws
// its -1..3 triangle (common/fullscreen.vert). The uv mapping is identical, and because
// Vulkan's NDC y points down while GL's points up, a fragment at a given v_uv lands at the
// same linear index in a top-down Vulkan readback as in a bottom-up GL one - the start-up
// comparison in gfx/sky.cc relies on that and compares the two buffers index for index.
layout(location = 0) out vec2 v_uv;
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
