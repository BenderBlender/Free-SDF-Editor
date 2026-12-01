// Номера операций и сопряжений используются и в C++, и в HLSL.
#ifdef SDF_OPERATION_ID
SDF_OPERATION_ID(Union, 0)
SDF_OPERATION_ID(Difference, 1)
SDF_OPERATION_ID(Intersect, 2)
SDF_OPERATION_ID(Inset, 3)
SDF_OPERATION_ID(Replace, 4)
#endif
#ifdef SDF_BLEND_ID
SDF_BLEND_ID(None, 0)
SDF_BLEND_ID(Smooth, 1)
SDF_BLEND_ID(Chamfer, 2)
SDF_BLEND_ID(InvertedRound, 3)
#endif
