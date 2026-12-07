#version 450
// The sky pass in Vulkan dialect (docs/archive/ROADMAP.md "port a real pass to Vulkan"): the SAME
// algorithm as sky/sky.frag + common/color.glsl + common/clouds.glsl, with the loose GL
// uniforms gathered into one std140 uniform block, compiled to SPIR-V by glslangValidator as
// a build step (game/CMakeLists.txt, --vn into a header). The GL shader stays the production
// copy; sky_vk_selfcheck (gfx/sky.cc) renders both offscreen with the same values at start-up
// and reports the per-pixel delta, so a drift between the two copies fails loudly rather than
// silently. Keep the bodies in step when either changes.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;
layout(set = 0, binding = 0, std140) uniform SkyU {
    mat4 inv_vp;
    vec4 campos;    // xyz camera position
    vec4 sun;       // xyz unit direction towards the sun
    vec4 sky;       // rgb sky/fog colour, sRGB
    vec4 suncol;    // rgb sun colour
    vec4 params;    // x daylight, y haze, z overcast
    vec4 cloud;     // xy drift, z cover, w plane height (common/clouds.glsl u_cloud)
} u;

// common/color.glsl
vec3 srgb_to_linear(vec3 c) {
  return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

// common/clouds.glsl, with u_cloud = u.cloud
// Match terrain_material_hash.hh for CPU/GPU parcel alignment.
float mare_hash(vec2 p) {
  uvec2 q = uvec2(ivec2(floor(p * 16.0)));
  uint h = q.x * 374761393u + q.y * 668265263u;
  h = (h ^ (h >> 13u)) * 1274126177u;
  return float((h ^ (h >> 16u)) & 0xFFFFFFu) / 16777216.0;
}
float cl_hash(vec2 p) { return mare_hash(p); }
vec2 cl_grad(vec2 i) { float a = cl_hash(i) * 6.2831853; return vec2(cos(a), sin(a)); }
float cl_noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  vec2 uu = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  float a = dot(cl_grad(i), f);
  float b = dot(cl_grad(i + vec2(1.0, 0.0)), f - vec2(1.0, 0.0));
  float c = dot(cl_grad(i + vec2(0.0, 1.0)), f - vec2(0.0, 1.0));
  float d = dot(cl_grad(i + vec2(1.0, 1.0)), f - vec2(1.0, 1.0));
  return mix(mix(a, b, uu.x), mix(c, d, uu.x), uu.y) * 0.78 + 0.5;
}
float cl_fbm(vec2 p, int octaves) {
  float f = 0.0, a = 0.55, norm = 0.0;
  for (int i = 0; i < octaves; ++i) {
    f += a * cl_noise(p); norm += a;
    p = mat2(0.80, 0.60, -0.60, 0.80) * (p * 2.07) + vec2(13.1, 7.3); a *= 0.62;
  }
  return f / max(norm, 1e-4);
}
float cloud_density(vec2 xz, int octaves) {
  vec2 q = mat2(0.86, 0.51, -0.51, 0.86) * (xz * 0.017) + u.cloud.xy;
  float f = cl_fbm(q, octaves);
  f += (cl_fbm(q * 3.1 + vec2(5.2, 1.7), 2) - 0.5) * 0.22;
  float thr = 0.74 - u.cloud.z * 0.52;
  return smoothstep(thr, thr + 0.30, f);
}

// sky/sky.frag
void main() {
  vec4 w = u.inv_vp * vec4(v_uv * 2.0 - 1.0, 1.0, 1.0);
  vec3 dir = normalize(w.xyz / w.w - u.campos.xyz);
  float h = clamp(dir.y, -1.0, 1.0);
  vec3 sky = srgb_to_linear(u.sky.rgb);
  vec3 zenith = sky * (0.72 - 0.1 * u.params.z);
  vec3 horizon = mix(sky, vec3(0.86, 0.88, 0.92) * max(u.params.x, 0.3), 0.5 + 0.4 * u.params.y);
  vec3 col = mix(horizon, zenith, pow(clamp(h, 0.0, 1.0), 0.42));
  if (h < 0.0) col = horizon * (1.0 + h * 0.6);
  float d = dot(dir, u.sun.xyz);
  float disc = smoothstep(0.99935, 0.99985, d), glow = pow(max(d, 0.0), 72.0) * 0.14 + pow(max(d, 0.0), 9.0) * 0.045;
  col += u.suncol.rgb * (disc * 1.2 + glow) * (1.0 - 0.7 * u.cloud.z * u.params.z);
  if (u.cloud.z > 0.001 && dir.y > 0.004 && u.campos.y < u.cloud.w) {
    float t = (u.cloud.w - u.campos.y) / dir.y; vec2 cxz = u.campos.xz + dir.xz * t;
    float dens = cloud_density(cxz, 5);
    float horiz = smoothstep(0.0, 0.10, dir.y);
    float sunup = clamp(u.sun.y * 1.6, 0.0, 1.0);
    vec3 lit = mix(vec3(0.50, 0.53, 0.60), vec3(1.0, 0.99, 0.97), sunup) * max(u.params.x, 0.25);
    lit = mix(lit * 0.55, lit, 1.0 - dens * 0.75);
    lit = mix(lit, lit * vec3(0.78, 0.80, 0.86), u.params.z * 0.6);
    col = mix(col, lit, dens * horiz);
  }
  fragColor = vec4(col, 1.0);
}
