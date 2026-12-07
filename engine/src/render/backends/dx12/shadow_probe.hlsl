Texture2D<float> shadow_map : register(t0);
SamplerComparisonState shadow_sampler : register(s0);
RWStructuredBuffer<float> results : register(u0);

[numthreads(1, 1, 1)]
void main() {
    results[0] = shadow_map.SampleCmpLevelZero(shadow_sampler, float2(0.5, 0.5), 0.10);
    results[1] = shadow_map.SampleCmpLevelZero(shadow_sampler, float2(0.5, 0.5), 0.50);
    results[2] = shadow_map.SampleCmpLevelZero(shadow_sampler, float2(0.5, 0.5), 0.90);
    results[3] = shadow_map.SampleCmpLevelZero(shadow_sampler, float2(0.25, 0.25), 0.25);
    results[4] = shadow_map.SampleCmpLevelZero(shadow_sampler, float2(0.25, 0.25), 0.2501);
}
