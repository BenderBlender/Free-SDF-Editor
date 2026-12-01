#ifndef SDF_CELL_INTERSECTION_HLSLI
#define SDF_CELL_INTERSECTION_HLSLI

// Проверочный S5-путь: исходные SNORM-коды задают поверхность, малый |F|
// не заменяет доказанную скобку первого корня. Это не быстрый float renderer.
#ifdef __cplusplus
#include <bit>
#include <cmath>
#include <cstdint>
#ifdef _MSC_VER
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif
using uint = std::uint32_t;
#define CELL_PRECISE
#else
#define CELL_PRECISE precise
#endif

struct CellInterval { double lo; double hi; };
struct CellWords { uint lo; uint hi; };
struct CellPoint { double x; double y; double z; };
struct CellCoordinate { double value; uint valid; };
struct CellPolynomial { int k[8]; };
struct CellNode { CellInterval b[4]; double lo; double hi; uint depth; };
struct CellHit {
    uint status; // 0 Miss, 1 Hit, 2 Coincident, 3 Unresolved, 4 Invalid.
    uint reason; // Для Hit: 1 Crossing, 2 ExactBoundary; кратность не угадывается.
    uint visited;
    uint depth;
    double lo;
    double hi;
};

inline double cell_from_words(uint lo, uint hi) {
#ifdef __cplusplus
    return std::bit_cast<double>((std::uint64_t(hi) << 32) | std::uint64_t(lo));
#else
    return asdouble(lo, hi);
#endif
}

inline CellWords cell_words(double value) {
    CellWords result;
#ifdef __cplusplus
    const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
    result.lo = uint(bits);
    result.hi = uint(bits >> 32);
#else
    asuint(value, result.lo, result.hi);
#endif
    return result;
}

inline bool cell_finite(double value) {
    CellWords bits = cell_words(value);
    return (bits.hi & 0x7ff00000u) != 0x7ff00000u;
}

inline double cell_next_up(double value) {
    CellWords bits = cell_words(value);
    if ((bits.hi & 0x7fffffffu) == 0 && bits.lo == 0) return cell_from_words(1, 0);
    if ((bits.hi & 0x7ff00000u) == 0x7ff00000u) return value;
    if ((bits.hi & 0x80000000u) == 0) {
        ++bits.lo;
        if (bits.lo == 0) ++bits.hi;
    } else {
        if (bits.lo == 0) --bits.hi;
        --bits.lo;
    }
    return cell_from_words(bits.lo, bits.hi);
}

inline double cell_next_down(double value) { return -cell_next_up(-value); }

inline double cell_fma(double a, double b, double c) {
#ifdef __cplusplus
    return std::fma(a, b, c);
#else
    return fma(a, b, c);
#endif
}

inline CellInterval cell_point(double value) {
    CellInterval result;
    result.lo = result.hi = value;
    return result;
}

// TwoSum сохраняет точный остаток: точечный ноль допустим только когда
// вычисление действительно точно, а не когда округление дало double == 0.
inline CellInterval cell_bound_add(double a, double b) {
    CELL_PRECISE double sum = a + b;
    CELL_PRECISE double virtualB = sum - a;
    CELL_PRECISE double virtualA = sum - virtualB;
    CELL_PRECISE double errorB = b - virtualB;
    CELL_PRECISE double errorA = a - virtualA;
    CELL_PRECISE double residual = errorA + errorB;
    CellInterval result;
    result.lo = residual < 0 ? cell_next_down(sum) : sum;
    result.hi = residual > 0 ? cell_next_up(sum) : sum;
    return result;
}

// Нижняя граница quantum без поиска trailing zero bits. Для normal она
// может быть грубее фактической, но никогда не разрешит потерю FMA residual.
inline int cell_lsb_exponent(double value) {
    const uint exponent = (cell_words(value).hi >> 20) & 0x7ffu;
    return exponent == 0 ? -1074 : int(exponent) - 1075;
}

// Interval camera endpoints расширяют прежний raw32-домен: произведение
// может округлиться в ноль даже при ненулевом точном результате. Поэтому
// этот общий guard нужен также для cell_mid/de Casteljau внутри search.
inline CellInterval cell_bound_mul(double a, double b) {
    CELL_PRECISE double product = a * b;
    // Nonfinite нельзя превратить в exact zero через shortcut. Верхний
    // уровень увидит invalid interval и вернёт явный отказ, не Miss/Hit.
    if (!cell_finite(product)) return cell_point(product);
    if (a == 0 || b == 0 || a == 1 || b == 1 || a == -1 || b == -1)
        return cell_point(product);
    CellInterval result;
    if (cell_lsb_exponent(a) + cell_lsb_exponent(b) < -1074) {
        result.lo = cell_next_down(product);
        result.hi = cell_next_up(product);
        return result;
    }
    CELL_PRECISE double residual = cell_fma(a, b, -product);
    result.lo = residual < 0 ? cell_next_down(product) : product;
    result.hi = residual > 0 ? cell_next_up(product) : product;
    return result;
}

inline CellInterval cell_add(CellInterval a, CellInterval b) {
    CellInterval lower = cell_bound_add(a.lo, b.lo);
    CellInterval upper = cell_bound_add(a.hi, b.hi);
    CellInterval result;
    result.lo = lower.lo;
    result.hi = upper.hi;
    return result;
}

inline CellInterval cell_mul(CellInterval a, CellInterval b) {
    CellInterval products[4];
    products[0] = cell_bound_mul(a.lo, b.lo);
    products[1] = cell_bound_mul(a.lo, b.hi);
    products[2] = cell_bound_mul(a.hi, b.lo);
    products[3] = cell_bound_mul(a.hi, b.hi);
    CellInterval result = products[0];
    for (uint i = 1; i < 4; ++i) {
        result.lo = products[i].lo < result.lo ? products[i].lo : result.lo;
        result.hi = products[i].hi > result.hi ? products[i].hi : result.hi;
    }
    return result;
}

inline CellInterval cell_mid(CellInterval a, CellInterval b) {
    return cell_mul(cell_add(a, b), cell_point(double(0.5)));
}

inline bool cell_valid_interval(CellInterval value) {
    return cell_finite(value.lo) && cell_finite(value.hi) && value.lo <= value.hi;
}

inline bool cell_exact_zero(CellInterval value) { return value.lo == 0 && value.hi == 0; }
inline bool cell_nonzero(CellInterval value) { return value.lo > 0 || value.hi < 0; }

inline double cell_power_two(int exponent) {
    return cell_from_words(0, uint(exponent + 1023) << 20);
}

// Нельзя сначала выполнить asfloat и арифметику float: GPU может обнулить
// субнормальную координату. Мантисса и степень восстанавливаются в double.
inline CellCoordinate cell_coordinate(uint bits) {
    CellCoordinate result;
    result.value = 0;
    result.valid = 0;
    uint exponent = (bits >> 23) & 255u;
    uint mantissa = bits & 0x7fffffu;
    if (exponent == 255u) return result;
    if (exponent == 0) result.value = double(mantissa) * cell_power_two(-149);
    else result.value = double(mantissa | 0x800000u) * cell_power_two(int(exponent) - 150);
    if ((bits & 0x80000000u) != 0) result.value = -result.value;
    result.valid = result.value >= 0 && result.value <= 1 ? 1u : 0u;
    return result;
}

inline CellPoint cell_xyz(double x, double y, double z) {
    CellPoint result;
    result.x = x; result.y = y; result.z = z;
    return result;
}

inline CellPolynomial cell_polynomial(const int nodes[8]) {
    CellPolynomial result;
    result.k[0] = nodes[0];
    result.k[1] = nodes[1] - nodes[0];
    result.k[2] = nodes[2] - nodes[0];
    result.k[3] = nodes[4] - nodes[0];
    result.k[4] = nodes[3] - nodes[1] - nodes[2] + nodes[0];
    result.k[5] = nodes[5] - nodes[1] - nodes[4] + nodes[0];
    result.k[6] = nodes[6] - nodes[2] - nodes[4] + nodes[0];
    result.k[7] = nodes[7] - nodes[3] - nodes[5] - nodes[6] + nodes[1] + nodes[2] + nodes[4] - nodes[0];
    return result;
}

inline CellInterval cell_field(CellPolynomial polynomial, CellPoint p) {
    CellInterval x = cell_point(p.x), y = cell_point(p.y), z = cell_point(p.z);
    CellInterval xPart = cell_mul(x, cell_point(double(polynomial.k[1])));
    CellInterval yPart = cell_mul(y, cell_add(cell_point(double(polynomial.k[2])),
                                            cell_mul(x, cell_point(double(polynomial.k[4])))));
    CellInterval zy = cell_add(cell_point(double(polynomial.k[6])),
                               cell_mul(x, cell_point(double(polynomial.k[7]))));
    CellInterval zInside = cell_add(cell_point(double(polynomial.k[3])),
        cell_add(cell_mul(x, cell_point(double(polynomial.k[5]))), cell_mul(y, zy)));
    return cell_add(cell_add(cell_point(double(polynomial.k[0])), xPart),
                    cell_add(yPart, cell_mul(z, zInside)));
}

inline CellNode cell_controls(CellPolynomial polynomial, CellPoint a, CellPoint b) {
    CellNode result;
    result.lo = 0; result.hi = 1; result.depth = 0;
    result.b[0] = cell_mul(cell_point(double(3)), cell_field(polynomial, a));
    result.b[3] = cell_mul(cell_point(double(3)), cell_field(polynomial, b));
    result.b[1] = cell_add(cell_add(
        cell_field(polynomial, cell_xyz(b.x, a.y, a.z)),
        cell_field(polynomial, cell_xyz(a.x, b.y, a.z))),
        cell_field(polynomial, cell_xyz(a.x, a.y, b.z)));
    result.b[2] = cell_add(cell_add(
        cell_field(polynomial, cell_xyz(b.x, b.y, a.z)),
        cell_field(polynomial, cell_xyz(b.x, a.y, b.z))),
        cell_field(polynomial, cell_xyz(a.x, b.y, b.z)));
    return result;
}

inline CellHit cell_result(uint status, uint reason, uint visited, uint depth, double lo, double hi) {
    CellHit result;
    result.status = status; result.reason = reason;
    result.visited = visited; result.depth = depth;
    result.lo = lo; result.hi = hi;
    return result;
}

inline CellHit cell_search(CellNode root, uint tauPower) {
    if (tauPower < 12 || tauPower > 24) return cell_result(4, 12, 0, 0, 0, 1);
    double tolerance = cell_power_two(-int(tauPower));
    CellNode stack[49];
    stack[0] = root;
    uint count = 1, visited = 0, deepest = 0;
    while (count != 0) {
        if (visited >= 1024) return cell_result(3, 22, visited, deepest, 0, 1);
        CellNode current = stack[--count];
        ++visited;
        deepest = current.depth > deepest ? current.depth : deepest;
        bool allZero = true, strictPositive = true, strictNegative = true;
        bool nonnegative = true, nonpositive = true, anyPositive = false, anyNegative = false;
        for (uint i = 0; i < 4; ++i) {
            CellInterval control = current.b[i];
            if (!cell_valid_interval(control)) return cell_result(4, 14, visited, deepest, current.lo, current.hi);
            allZero = allZero && cell_exact_zero(control);
            strictPositive = strictPositive && control.lo > 0;
            strictNegative = strictNegative && control.hi < 0;
            nonnegative = nonnegative && control.lo >= 0;
            nonpositive = nonpositive && control.hi <= 0;
            anyPositive = anyPositive || control.lo > 0;
            anyNegative = anyNegative || control.hi < 0;
        }
        if (allZero) return cell_result(2, 0, visited, deepest, 0, 1);
        if (cell_exact_zero(current.b[0])) return cell_result(1, 2, visited, deepest, current.lo, current.lo);
        if (strictPositive || strictNegative) continue;
        if ((nonnegative && anyPositive) || (nonpositive && anyNegative)) {
            // Неопределённый ранний endpoint нельзя скрыть более поздним
            // доказанным корнем на правой границе даже при пустом интерьере.
            if (!cell_nonzero(current.b[0])) return cell_result(3, 20, visited, deepest, current.lo, current.hi);
            if (cell_exact_zero(current.b[3])) return cell_result(1, 2, visited, deepest, current.hi, current.hi);
            if (!cell_nonzero(current.b[3])) return cell_result(3, 20, visited, deepest, current.lo, current.hi);
            continue;
        }
        if (current.hi - current.lo <= tolerance) {
            bool opposite = (current.b[0].lo > 0 && current.b[3].hi < 0) ||
                            (current.b[0].hi < 0 && current.b[3].lo > 0);
            return cell_result(opposite ? 1u : 3u, opposite ? 1u : 21u,
                               visited, deepest, current.lo, current.hi);
        }
        if (current.depth >= 48 || count + 2 > 49)
            return cell_result(3, 23, visited, deepest, current.lo, current.hi);
        CellInterval p01 = cell_mid(current.b[0], current.b[1]);
        CellInterval p12 = cell_mid(current.b[1], current.b[2]);
        CellInterval p23 = cell_mid(current.b[2], current.b[3]);
        CellInterval p012 = cell_mid(p01, p12), p123 = cell_mid(p12, p23);
        CellInterval middle = cell_mid(p012, p123);
        double t = (current.lo + current.hi) * double(0.5);
        CellNode left, right;
        left.b[0] = current.b[0]; left.b[1] = p01; left.b[2] = p012; left.b[3] = middle;
        right.b[0] = middle; right.b[1] = p123; right.b[2] = p23; right.b[3] = current.b[3];
        left.lo = current.lo; left.hi = t; left.depth = current.depth + 1;
        right.lo = t; right.hi = current.hi; right.depth = current.depth + 1;
        stack[count++] = right;
        stack[count++] = left;
    }
    return cell_result(0, 0, visited, deepest, 0, 1);
}

inline CellHit cell_first_hit(const int nodes[8], const uint a_bits[3], const uint b_bits[3], uint tau_power) {
    bool allPositive = true, allNegative = true;
    for (uint i = 0; i < 8; ++i) {
        if (nodes[i] < -32767 || nodes[i] > 32767) return cell_result(4, 10, 0, 0, 0, 1);
        allPositive = allPositive && nodes[i] > 0;
        allNegative = allNegative && nodes[i] < 0;
    }
    bool different = false;
    for (uint i = 0; i < 3; ++i) {
        // Для неотрицательных binary32 порядок битов совпадает с числовым.
        // -0 допустим отдельно; subnormal нельзя сравнивать через float с FTZ.
        if (!(a_bits[i] <= 0x3f800000u || a_bits[i] == 0x80000000u) ||
            !(b_bits[i] <= 0x3f800000u || b_bits[i] == 0x80000000u))
            return cell_result(4, 11, 0, 0, 0, 1);
        uint aCanonical = a_bits[i] == 0x80000000u ? 0u : a_bits[i];
        uint bCanonical = b_bits[i] == 0x80000000u ? 0u : b_bits[i];
        different = different || aCanonical != bCanonical;
    }
    if (!different) return cell_result(4, 13, 0, 0, 0, 1);
    if (tau_power < 12 || tau_power > 24) return cell_result(4, 12, 0, 0, 0, 1);
    // В закрытом кубе трилинейные веса неотрицательны и дают сумму1.
    // Строгий знак всех восьми узлов исключает ноль во всей ячейке; узел0
    // не допускает этот отсев. Это прежний корневой сертификат с visited=1.
    if (allPositive || allNegative) return cell_result(0, 0, 1, 0, 0, 1);
    CellCoordinate a[3], b[3];
    for (uint i = 0; i < 3; ++i) {
        a[i] = cell_coordinate(a_bits[i]);
        b[i] = cell_coordinate(b_bits[i]);
    }
    CellPolynomial polynomial = cell_polynomial(nodes);
    CellNode root = cell_controls(polynomial,
        cell_xyz(a[0].value, a[1].value, a[2].value), cell_xyz(b[0].value, b[1].value, b[2].value));
    return cell_search(root, tau_power);
}

#undef CELL_PRECISE
#ifdef __cplusplus
#ifdef _MSC_VER
#pragma float_control(pop)
#endif
#endif
#endif
