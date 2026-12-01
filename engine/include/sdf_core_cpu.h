// sdf_core_cpu.h — CPU wrapper for sdf_core.hlsli via hlsl++
// Provides SDF primitives on CPU, matching GPU HLSL implementation
#pragma once

#include <hlsl++.h>
#include <cmath>

// Bring hlslpp types into this header's scope
using hlslpp::float1;
using hlslpp::float2;
using hlslpp::float2;
using hlslpp::float3;
using hlslpp::float4;

// Bring common functions (except min/max/clamp/lerp — custom below)
using hlslpp::abs;
using hlslpp::sqrt;
using hlslpp::sin;
using hlslpp::cos;
using hlslpp::dot;
using hlslpp::cross;
using hlslpp::length;
using hlslpp::normalize;
// lerp/min/max/clamp: custom scalar versions below
using hlslpp::saturate;
using hlslpp::floor;
using hlslpp::sign;
using std::abs;
using std::atan2;
using std::cos;
using std::floor;
using std::sin;
using std::sqrt;

// Scalar lerp (hlslpp doesn't provide float, float, float)
inline float lerp(float a, float b, float t) {
    return a + t * (b - a);
}

// Scalar min/max/clamp to avoid ambiguity with double literals
inline float min(float a, float b) { return (a < b) ? a : b; }
inline float max(float a, float b) { return (a > b) ? a : b; }
inline float clamp(float v, float lo, float hi) { return max(lo, min(v, hi)); }
inline float asfloat(unsigned int bits) noexcept {
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

// Now include the shared HLSL/C++ code
#include "../shaders/sdf_core.hlsli"
