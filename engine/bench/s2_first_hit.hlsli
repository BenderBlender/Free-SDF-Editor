#ifndef S2_FIRST_HIT_HLSLI
#define S2_FIRST_HIT_HLSLI

// Узкий S2: +Z, Box/Sphere/CylinderZ, плоские hard Union/Difference.
// Малый остаток SDF не доказывает пересечение: строим интервалы твёрдого тела.
struct S2Hit { uint status; float depth; uint reason; float error; };
struct S2Interval { double2 z; double2 error; };
static const double s2_round = double(7.105427357601002e-15); // 32 * epsilon64.

double s2_abs(double x) { return x < 0 ? -x : x; }
bool s2_input(float x) {
    return isfinite(x) && (x == 0 || (abs(x) >= 0.0000152587890625f && abs(x) <= 256));
}
S2Hit s2_result(uint status, uint reason) {
    S2Hit r; r.status = status; r.depth = asfloat(0x7f800000u); r.reason = reason; r.error = 0;
    return r;
}
int s2_compare(double a, double ea, double b, double eb, inout bool uncertain) {
    if (ea == 0 && eb == 0) return a < b ? -1 : (a > b ? 1 : 0);
    if (a + ea < b - eb) return -1;
    if (a - ea > b + eb) return 1;
    uncertain = true;
    return 0;
}
bool s2_append(inout S2Interval list[17], inout uint count, S2Interval item) {
    if (count >= 17) return false;
    list[count++] = item;
    return true;
}

uint s2_shape(ByteAddressBuffer data, uint base, float2 xy, out S2Interval interval) {
    interval.z = 0; interval.error = 0;
    uint4 edit = data.Load4(base);
    float3 center = asfloat(data.Load3(base + 64));
    float4 params = asfloat(data.Load4(base + 80));
    if (!s2_input(center.x) || !s2_input(center.y) || !s2_input(center.z) ||
        !s2_input(params.x) || !s2_input(params.y) || !s2_input(params.z) ||
        edit.y > 1 || edit.z != 0 || asfloat(edit.w) != 0 ||
        asfloat(data.Load(base + 76)) != 1) return 4;
    float4 rx = asfloat(data.Load4(base + 16));
    float4 ry = asfloat(data.Load4(base + 32));
    float4 rz = asfloat(data.Load4(base + 48));
    bool cylinder = edit.x == 2;
    if (any(rx != float4(1,0,0,1)) ||
        any(ry != (cylinder ? float4(0,0,1,0) : float4(0,1,0,0))) ||
        any(rz != (cylinder ? float4(0,-1,0,0) : float4(0,0,1,0)))) return 4;
    precise double dx = double(xy.x) - double(center.x);
    precise double dy = double(xy.y) - double(center.y);
    double cz = double(center.z), halfZ = 0, endpointError = 0;
    if (edit.x == 0) {
        if (any(params.xyz <= 0)) return 4;
        double hx = double(params.x) * 0.5, hy = double(params.y) * 0.5;
        if (s2_abs(dx) > hx || s2_abs(dy) > hy) return 0;
        if (s2_abs(dx) == hx || s2_abs(dy) == hy) return 2;
        halfZ = double(params.z) * 0.5;
    } else if (cylinder || edit.x == 13) {
        if (params.x <= 0 || (cylinder && params.y <= 0) ||
            (!cylinder && (params.x != params.y || params.z != 0))) return 4;
        double radius = double(params.x);
        precise double rr = radius * radius, xx = dx * dx, yy = dy * dy;
        precise double q = (rr - xx) - yy;
        double error = s2_round * (rr + xx + yy + 1);
        if (q < -error) return 0;
        if (s2_abs(q) <= error) {
            // Это касательный операнд, не доказанное касание всей CSG-сцены.
            if ((dy == 0 && s2_abs(dx) == radius) || (dx == 0 && s2_abs(dy) == radius)) return 2;
            return 3;
        }
        if (cylinder) halfZ = double(params.y) * 0.5;
        else {
            precise double root = double(sqrt(float(q)));
            [unroll] for (uint n = 0; n < 3; ++n) root = 0.5 * (root + q / root);
            if (!(root > 0)) return 3;
            precise double square = root * root;
            double numerator = error + s2_abs(square - q) + s2_round * (square + s2_abs(q) + 1);
            endpointError = numerator / root;
            endpointError += s2_round * (s2_abs(cz) + root + endpointError + 1);
            if (!(endpointError <= double(1e-5f))) return 3;
            halfZ = root;
        }
    } else return 4;
    interval.z = double2(cz - halfZ, cz + halfZ);
    interval.error = double2(endpointError, endpointError);
    return 1;
}

S2Hit s2_first_hit(ByteAddressBuffer data, uint editCount, uint programOffset, uint programCount,
                   float2 xy, float entry, float exitZ) {
    if (programCount > 16 || !s2_input(xy.x) || !s2_input(xy.y) ||
        !s2_input(entry) || !s2_input(exitZ) || entry >= exitZ) return s2_result(4, 1);
    S2Interval solid[17], next[17];
    uint count = 0;
    [loop] for (uint instructionIndex = 0; instructionIndex < programCount; ++instructionIndex) {
        uint4 command = data.Load4(programOffset + instructionIndex * 20);
        if (command.x != 1 || command.y >= editCount) return s2_result(4, 2);
        uint base = command.y * 128;
        S2Interval operand;
        uint shapeStatus = s2_shape(data, base, xy, operand);
        if (shapeStatus == 0) continue;
        if (shapeStatus != 1) return s2_result(shapeStatus, 3);
        bool uncertain = false, inserted = false;
        uint nextCount = 0, op = data.Load(base + 4);
        [loop] for (uint i = 0; i < count; ++i) {
            S2Interval current = solid[i];
            if (op == 0 && inserted) {
                if (!s2_append(next, nextCount, current)) return s2_result(4, 4);
                continue;
            }
            int before = s2_compare(current.z.y, current.error.y, operand.z.x, operand.error.x, uncertain);
            int after = s2_compare(operand.z.y, operand.error.y, current.z.x, current.error.x, uncertain);
            if (uncertain) return s2_result(3, 5);
            if (op == 0) {
                if (before < 0) {
                    if (!s2_append(next, nextCount, current)) return s2_result(4, 4);
                } else if (after < 0) {
                    if (!s2_append(next, nextCount, operand) || !s2_append(next, nextCount, current))
                        return s2_result(4, 4);
                    inserted = true;
                } else {
                    int left = s2_compare(current.z.x, current.error.x, operand.z.x, operand.error.x, uncertain);
                    int right = s2_compare(current.z.y, current.error.y, operand.z.y, operand.error.y, uncertain);
                    if (uncertain) return s2_result(3, 5);
                    if (left < 0) { operand.z.x = current.z.x; operand.error.x = current.error.x; }
                    if (right > 0) { operand.z.y = current.z.y; operand.error.y = current.error.y; }
                }
            } else if (before < 0 || after < 0) {
                if (!s2_append(next, nextCount, current)) return s2_result(4, 4);
            } else {
                int left = s2_compare(current.z.x, current.error.x, operand.z.x, operand.error.x, uncertain);
                int right = s2_compare(current.z.y, current.error.y, operand.z.y, operand.error.y, uncertain);
                if (uncertain) return s2_result(3, 5);
                if (left < 0) {
                    S2Interval part;
                    part.z = double2(current.z.x, operand.z.x);
                    part.error = double2(current.error.x, operand.error.x);
                    if (!s2_append(next, nextCount, part)) return s2_result(4, 4);
                }
                if (right > 0) {
                    S2Interval part;
                    part.z = double2(operand.z.y, current.z.y);
                    part.error = double2(operand.error.y, current.error.y);
                    if (!s2_append(next, nextCount, part)) return s2_result(4, 4);
                }
            }
        }
        if (op == 0 && !inserted && !s2_append(next, nextCount, operand)) return s2_result(4, 4);
        count = nextCount;
        [loop] for (uint i = 0; i < count; ++i) solid[i] = next[i];
    }
    [loop] for (uint i = 0; i < count; ++i) {
        bool uncertain = false;
        S2Interval current = solid[i];
        int endBefore = s2_compare(current.z.y, current.error.y, double(entry), 0, uncertain);
        if (uncertain) return s2_result(3, 6);
        if (endBefore < 0) continue;
        int beginBefore = s2_compare(current.z.x, current.error.x, double(entry), 0, uncertain);
        int beginAfter = s2_compare(current.z.x, current.error.x, double(exitZ), 0, uncertain);
        if (uncertain) return s2_result(3, 6);
        if (beginBefore < 0) return s2_result(4, 7);
        // Правая грань принадлежит следующему блоку; внешняя граница S2 пуста.
        if (beginAfter >= 0) return s2_result(0, 0);
        S2Hit hit = s2_result(1, 0);
        hit.depth = float(current.z.x);
        hit.error = float(current.error.x + s2_abs(double(hit.depth) - current.z.x));
        if (hit.error > 0) hit.error = asfloat(asuint(hit.error) + 1);
        return hit;
    }
    return s2_result(0, 0);
}
#endif
