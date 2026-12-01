#ifndef SDF_CAMERA_EVENT_HLSLI
#define SDF_CAMERA_EVENT_HLSLI

// Время границы хранится как рациональное число исходного луча. Округлённые
// quotients не различают близкие грани и не могут доказывать одновременный переход.
#ifdef __cplusplus
#include <bit>
#include <cmath>
#include <cstdint>
#ifdef _MSC_VER
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif
using uint = std::uint32_t;
#define EVENT_PRECISE
#else
#define EVENT_PRECISE precise
#endif

struct CameraRawNumber { double value; uint valid; };
struct CameraEvent { double numerator_hi; double numerator_lo; double denominator; uint valid; };
struct CameraEventOrder { uint valid; int order; };
struct CameraEventPair { double high; double low; };

inline double camera_event_double(uint low, uint high) {
#ifdef __cplusplus
    return std::bit_cast<double>((std::uint64_t(high) << 32) | low);
#else
    return asdouble(low, high);
#endif
}

inline bool camera_event_finite(double value) {
#ifdef __cplusplus
    const uint high = uint(std::bit_cast<std::uint64_t>(value) >> 32);
#else
    uint low, high;
    asuint(value, low, high);
#endif
    return (high & 0x7ff00000u) != 0x7ff00000u;
}

inline CameraRawNumber camera_event_decode(uint bits) {
    CameraRawNumber result;
    result.value = 0;
    result.valid = 0;
    const uint exponent = (bits >> 23) & 255u;
    if (exponent == 255u) return result;
    const uint mantissa = bits & 0x7fffffu;
    const uint sign = bits & 0x80000000u;
    if (exponent == 0) {
        // Не использовать asfloat: даже smallest subnormal должен сохраниться.
        // 2^-149 нормально в binary64; int mantissa и произведение точны.
        EVENT_PRECISE double magnitude = double(mantissa) * camera_event_double(0, 874u << 20);
        result.value = mantissa == 0 ? camera_event_double(0, sign) : (sign != 0 ? -magnitude : magnitude);
    } else {
        result.value = camera_event_double(mantissa << 29, sign | ((exponent + 896u) << 20) | (mantissa >> 3));
    }
    result.valid = 1;
    return result;
}

inline CameraEventPair camera_event_two_sum(double a, double b) {
    EVENT_PRECISE double sum = a + b;
    EVENT_PRECISE double virtual_b = sum - a;
    EVENT_PRECISE double virtual_a = sum - virtual_b;
    EVENT_PRECISE double error_b = b - virtual_b;
    EVENT_PRECISE double error_a = a - virtual_a;
    EVENT_PRECISE double residual = error_a + error_b;
    CameraEventPair result;
    result.high = sum;
    result.low = residual;
    return result;
}

inline CameraEvent camera_event_invalid() {
    CameraEvent result;
    result.numerator_hi = result.numerator_lo = result.denominator = 0;
    result.valid = 0;
    return result;
}

inline CameraEvent camera_event_face(int face, uint origin_bits, uint direction_bits) {
    const CameraRawNumber origin = camera_event_decode(origin_bits);
    const CameraRawNumber direction = camera_event_decode(direction_bits);
    if (origin.valid == 0 || direction.valid == 0 || direction.value == 0) return camera_event_invalid();
    const CameraEventPair numerator = camera_event_two_sum(double(face), -origin.value);
    CameraEvent result;
    const bool negative = direction.value < 0;
    result.numerator_hi = negative ? -numerator.high : numerator.high;
    result.numerator_lo = negative ? -numerator.low : numerator.low;
    result.denominator = negative ? -direction.value : direction.value;
    result.valid = 1;
    return result;
}

inline CameraEvent camera_event_parameter(uint parameter_bits) {
    const CameraRawNumber parameter = camera_event_decode(parameter_bits);
    if (parameter.valid == 0) return camera_event_invalid();
    CameraEvent result;
    result.numerator_hi = parameter.value;
    result.numerator_lo = 0;
    result.denominator = 1;
    result.valid = 1;
    return result;
}

inline CameraEventPair camera_event_two_product(double a, double b) {
    EVENT_PRECISE double product = a * b;
#ifdef __cplusplus
    EVENT_PRECISE double residual = std::fma(a, b, -product);
#else
    EVENT_PRECISE double residual = fma(a, b, -product);
#endif
    CameraEventPair result;
    result.high = product;
    result.low = residual;
    return result;
}

// При добавлении слагаемого запись идёт в уже прочитанный элемент.
// После n слагаемых ненулевых компонент не больше n.
inline CameraEventOrder camera_event_terms_order(const double terms[8], uint length) {
    CameraEventOrder result;
    result.order = 0;
    result.valid = 0;
    if (length > 8) return result;
    double expansion[8];
    uint count = 0;
#ifndef __cplusplus
    [loop]
#endif
    for (uint term = 0; term < length; ++term) {
        EVENT_PRECISE double accumulator = terms[term];
        if (!camera_event_finite(accumulator)) return result;
        uint written = 0;
        for (uint i = 0; i < count; ++i) {
            const CameraEventPair sum = camera_event_two_sum(accumulator, expansion[i]);
            if (!camera_event_finite(sum.high) || !camera_event_finite(sum.low)) return result;
            if (sum.low != 0) expansion[written++] = sum.low;
            accumulator = sum.high;
        }
        if (accumulator != 0) expansion[written++] = accumulator;
        count = written;
    }
    result.valid = 1;
    if (count != 0) result.order = expansion[count - 1] < 0 ? -1 : 1;
    return result;
}

inline CameraEventOrder camera_event_compare(CameraEvent a, CameraEvent b) {
    CameraEventOrder result;
    result.valid = 0;
    result.order = 0;
    // Контракт принимает только результаты constructors. Произвольный набор
    // doubles не имеет их bounds/quantum и не является допустимым событием.
    if (a.valid == 0 || b.valid == 0) return result;
#ifdef SDF_CAMERA_SLAB_QUEUE
    // Эти события созданы face/parameter или восстановлены из их точных битов.
    // Знаменатели положительны. При нулевых хвостах строгий порядок двух
    // округлённых произведений совпадает с порядком исходных точных произведений.
    if (a.numerator_lo == 0 && b.numerator_lo == 0) {
        precise double left = a.numerator_hi * b.denominator;
        precise double right = b.numerator_hi * a.denominator;
        if (left < right || left > right) {
            result.valid = 1;
            result.order = left < right ? -1 : 1;
            return result;
        }
    }
    // Доказанный tie требует совпадения компонент; прочие округлённые
    // равенства и ненулевые хвосты передаём прежнему точному EFT.
    if (a.numerator_lo == 0 && b.numerator_lo == 0 &&
        a.numerator_hi == b.numerator_hi && a.denominator == b.denominator) {
        result.valid = 1;
        result.order = 0;
        return result;
    }
#endif // SDF_CAMERA_SLAB_QUEUE
    double terms[8];
    for (uint i = 0; i < 4; ++i) {
        const double numerator = i == 0 ? a.numerator_hi : i == 1 ? a.numerator_lo :
                                 i == 2 ? -b.numerator_hi : -b.numerator_lo;
        const double denominator = i < 2 ? b.denominator : a.denominator;
        const CameraEventPair product = camera_event_two_product(numerator, denominator);
        terms[2 * i] = product.low;
        terms[2 * i + 1] = product.high;
    }
    return camera_event_terms_order(terms, 8);
}

#undef EVENT_PRECISE
#ifdef __cplusplus
#ifdef _MSC_VER
#pragma float_control(pop)
#endif
#endif
#endif
