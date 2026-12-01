#ifndef SDF_BRICK_ATLAS_ACCESS_HLSLI
#define SDF_BRICK_ATLAS_ACCESS_HLSLI

// Вызывающий шейдер объявляет atlasInput и jobOffset в своём контракте b0.
// Сетка мира повторяет общую грань у двух соседей; физические слоты независимы.
struct BrickJob {
    int3 latticeBase;
    uint programOffset;
    uint3 atlasBase;
    uint programCount;
};
BrickJob load_brick_job(uint index) {
    uint address = jobOffset + 32 * index;
    uint4 a = atlasInput.Load4(address);
    uint4 b = atlasInput.Load4(address + 16);
    BrickJob job;
    job.latticeBase = asint(a.xyz);
    job.programOffset = a.w;
    job.atlasBase = b.xyz;
    job.programCount = b.w;
    return job;
}

float sample_sdf_brick(Texture3D<float> atlas, SamplerState linearClamp, uint3 base, float3 local,
                       float fieldBand) {
    uint width, height, depth;
    atlas.GetDimensions(width, height, depth);
    float3 texel = float3(base) + clamp(local, 0.0f, 7.0f) + 0.5f;
    return atlas.SampleLevel(linearClamp, texel / float3(width, height, depth), 0) * fieldBand;
}
#endif
