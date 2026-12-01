// Vertex shader for fullscreen triangle (no vertex buffer needed)
// Outputs vertices at (-1,-1), (3,-1), (-1,3) to cover entire screen

struct VSOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOutput VSMain(uint vertex_id : SV_VertexID) {
    VSOutput output;

    // Fullscreen triangle trick: vertex 0 at (-1,-1), vertex 1 at (3,-1), vertex 2 at (-1,3)
    float2 uv = float2((vertex_id << 1) & 2, vertex_id & 2);
    output.position = float4(uv * 2.0f - 1.0f, 0.0f, 1.0f);
    output.uv = uv;

    return output;
}
