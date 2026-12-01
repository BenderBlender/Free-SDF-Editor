#ifndef SDF_BRICK_ATLAS_LAYOUT_HLSLI
#define SDF_BRICK_ATLAS_LAYOUT_HLSLI

ByteAddressBuffer atlasInput : register(t0);
cbuffer AtlasLayout : register(b0) {
    uint editCount, jobOffset, jobCount, sampleOffset;
    uint sampleCount;
    float spacing, band;
    float evaluationBand;
}

#include "brick_atlas_access.hlsli"
#endif
