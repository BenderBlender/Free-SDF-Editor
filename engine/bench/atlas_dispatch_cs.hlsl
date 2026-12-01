ByteAddressBuffer atlasInput : register(t0);
Texture3D<float> atlas : register(t1);
RWStructuredBuffer<float> output : register(u1);

cbuffer Dispatch : register(b0) {
    uint editCount, jobOffset, jobCount, sampleOffset;
    uint sampleCount;
    float spacing, band, evaluationBand;
    uint lanes;
    uint firstRay;
};

[numthreads(64, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint ray = firstRay + thread.x;
    if (ray >= lanes) return;
    [unroll]
    for (uint plane = 0; plane < 4; ++plane) {
        output[plane * lanes + ray] = float(plane * lanes + ray);
    }
}
