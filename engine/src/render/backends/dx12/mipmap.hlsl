Texture2D<float4> source_texture : register(t0);
SamplerState source_sampler : register(s0);

struct VertexOut {
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

VertexOut vs_main(uint id : SV_VertexID) {
    static const float2 positions[3] = {
        float2(-1.0, -1.0), float2(-1.0, 3.0), float2(3.0, -1.0)
    };
    VertexOut output;
    output.position = float4(positions[id], 0.0, 1.0);
    output.uv = float2(positions[id].x * 0.5 + 0.5, 0.5 - positions[id].y * 0.5);
    return output;
}

float4 ps_main(VertexOut input) : SV_TARGET {
    return source_texture.SampleLevel(source_sampler, input.uv, 0);
}
