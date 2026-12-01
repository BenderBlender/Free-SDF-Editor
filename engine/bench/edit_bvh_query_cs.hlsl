#include "../shaders/edit_bvh.hlsli"

ByteAddressBuffer inputData : register(t0);
RWStructuredBuffer<uint> outputWords : register(u0);
cbuffer QueryLayout : register(b0) {
    uint firstQuery, nodeCount, editCount, indicesOffset;
    uint boundsOffset, queryOffset, queryCount, wordsPerQuery;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    uint queryId = firstQuery + lane.x;
    if (queryId >= queryCount) return;
    uint start = queryId * (wordsPerQuery + 1);
    for (uint i = 0; i < wordsPerQuery; ++i) outputWords[start + i] = 0;
    EditQueryBox region = load_edit_box(inputData, queryOffset + queryId * 24);
    EditBVHCursor cursor;
    edit_bvh_begin(cursor, nodeCount);
    uint id;
    [loop] while (edit_bvh_next(inputData, nodeCount, editCount, indicesOffset, boundsOffset, region, cursor, id)) {
        uint index = start + id / 32;
        uint bit = 1u << (id % 32);
        uint word = outputWords[index];
        if ((word & bit) != 0) { cursor.status = 5; break; }
        outputWords[index] = word | bit;
    }
    outputWords[start + wordsPerQuery] = cursor.status;
}
