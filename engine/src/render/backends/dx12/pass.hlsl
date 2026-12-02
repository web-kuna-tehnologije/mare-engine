struct VertexOut {
    float4 position : SV_POSITION;
    float3 color : COLOR0;
};

VertexOut vs_main(uint vertex_id : SV_VertexID) {
    static const float2 positions[3] = {
        float2(-1.0, -1.0), float2(-1.0, 3.0), float2(3.0, -1.0)
    };
    VertexOut output;
    output.position = float4(positions[vertex_id], 0.0, 1.0);
    output.color = float3(vertex_id == 2 ? 1.0 : 0.0, vertex_id == 1 ? 1.0 : 0.0, 0.35);
    return output;
}

float4 ps_main(VertexOut input) : SV_TARGET {
    return float4(input.color, 1.0);
}
