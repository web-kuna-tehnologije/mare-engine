struct VertexOut {
    float4 position : SV_POSITION;
    float3 color : COLOR0;
};

VertexOut vs_main(float2 position : TEXCOORD0, float2 offset : TEXCOORD1) {
    VertexOut output;
    float2 p = position + offset;
    output.position = float4(p, 0.0, 1.0);
    output.color = float3((p + 1.0) * 0.5, 1.0);
    return output;
}

float4 ps_main(VertexOut input) : SV_TARGET {
    return float4(input.color, 1.0);
}
