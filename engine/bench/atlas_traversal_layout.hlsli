#ifndef SDF_ATLAS_TRAVERSAL_LAYOUT
#define SDF_ATLAS_TRAVERSAL_LAYOUT
#ifdef __cplusplus
#include <cstdint>
using uint = std::uint32_t;
struct AtlasTraversalConstants
#else
ByteAddressBuffer atlasInput : register(t0);
cbuffer AtlasTraversalConstants : register(b0)
#endif
{
    uint editCount, jobOffset, jobCount, sampleOffset;
    uint sampleCount;
    float spacing, band, evaluationBand;
    uint firstLane, laneCount, fieldOffset, fieldCount;
    uint traversalJobOffset, mode, maxCells, skipNode;
    uint badStatusJob, rayCount, inputBytes, outputWords;
};
#ifdef __cplusplus
static_assert(sizeof(AtlasTraversalConstants) == 80);
#endif
#endif
