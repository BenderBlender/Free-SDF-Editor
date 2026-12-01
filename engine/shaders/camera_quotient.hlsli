#ifndef SDF_CAMERA_QUOTIENT_HLSLI
#define SDF_CAMERA_QUOTIENT_HLSLI

#include "camera_event.hlsli"

#ifdef __cplusplus
#ifdef _MSC_VER
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif
#define QUOTIENT_PRECISE
#else
#define QUOTIENT_PRECISE precise
#endif

static const uint camera_quotient_exact = 0;
static const uint camera_quotient_bracket = 1;
static const uint camera_quotient_invalid_event = 10;
static const uint camera_quotient_seed_domain = 20;
static const uint camera_quotient_zero_seed = 21;
static const uint camera_quotient_candidate_domain = 22;
static const uint camera_quotient_step_budget = 23;
static const uint camera_quotient_expansion_failure = 24;

struct CameraEventInterval {
    double lo;
    double hi;
    uint valid;
    uint reason;
    uint steps;
};

inline CameraEventInterval camera_quotient_failure(uint reason, uint steps) {
    CameraEventInterval result;
    result.lo = result.hi = 0;
    result.valid = 0;
    result.reason = reason;
    result.steps = steps;
    return result;
}

inline CameraEventInterval camera_quotient_point(double value, uint steps) {
    CameraEventInterval result;
    // Оба знака точного нуля приводим к +0 для одинаковых CPU/GPU bits.
    result.lo = result.hi = value == 0 ? 0.0 : value;
    result.valid = 1;
    result.reason = camera_quotient_exact;
    result.steps = steps;
    return result;
}

inline bool camera_quotient_event_valid(CameraEvent event) {
    // Допустимы только результаты camera_event_face/parameter. Эта проверка
    // не превращает произвольные пользовательские doubles в factory event.
    return event.valid != 0 && camera_event_finite(event.numerator_hi) &&
           camera_event_finite(event.numerator_lo) &&
           camera_event_finite(event.denominator) && event.denominator > 0;
}

inline bool camera_quotient_candidate_valid(double value) {
    if (!camera_event_finite(value)) return false;
    if (value == 0) return true;
    const double magnitude = value < 0 ? -value : value;
    const double lower = camera_event_double(0, 743u << 20);  // 2^-280
    const double upper = camera_event_double(0, 1303u << 20); // 2^280
    return magnitude >= lower && magnitude <= upper;
}

inline double camera_quotient_next(double value, bool upward) {
#ifdef __cplusplus
    const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
    uint low = uint(bits);
    uint high = uint(bits >> 32);
#else
    uint low, high;
    asuint(value, low, high);
#endif
    // Вызывается после guard конечного кандидата. Даже перенос между словами
    // использует uint: signed overflow и HLSL int64 здесь не требуются.
    if (value == 0) return camera_event_double(1, upward ? 0u : 0x80000000u);
    const bool negative = (high & 0x80000000u) != 0;
    if (upward != negative) {
        low += 1u;
        if (low == 0) high += 1u;
    } else {
        if (low == 0) high -= 1u;
        low -= 1u;
    }
    return camera_event_double(low, high);
}

inline CameraEventOrder camera_quotient_residual(CameraEvent event, double candidate) {
    CameraEventOrder result;
    result.valid = 0;
    result.order = 0;
    if (!camera_quotient_event_valid(event) || !camera_quotient_candidate_valid(candidate))
        return result;

    // Только factory event и guarded q: quantum(q*D) >= 2^-481,
    // |q*D| < 2^408. Ни product, ни его FMA residual не теряются из-за
    // underflow/overflow. Ненулевой quantum всей expansion не мельче 2^-481.
    const CameraEventPair product = camera_event_two_product(candidate, event.denominator);
    const double terms[8] = {event.numerator_lo, event.numerator_hi, -product.low, -product.high, 0, 0, 0, 0};
    return camera_event_terms_order(terms, 4);
}

inline CameraEventInterval camera_event_interval_seeded(CameraEvent event, double seed) {
    if (!camera_quotient_event_valid(event))
        return camera_quotient_failure(camera_quotient_invalid_event, 0);
    if (!camera_quotient_candidate_valid(seed))
        return camera_quotient_failure(camera_quotient_seed_domain, 0);

    // Seeded API проверяет именно переданную оценку, даже для parameter event:
    // точечный shortcut здесь скрыл бы ошибочные seed в независимых проверках.
    const CameraEventOrder initial = camera_quotient_residual(event, seed);
    if (initial.valid == 0)
        return camera_quotient_failure(camera_quotient_expansion_failure, 0);
    if (initial.order == 0) return camera_quotient_point(seed, 0);
    if (seed == 0) return camera_quotient_failure(camera_quotient_zero_seed, 0);

    const bool upward = initial.order > 0;
    double previous = seed;
    for (uint step = 1; step <= 4; ++step) {
        const double candidate = camera_quotient_next(previous, upward);
        if (!camera_quotient_candidate_valid(candidate))
            return camera_quotient_failure(camera_quotient_candidate_domain, step);
        const CameraEventOrder residual = camera_quotient_residual(event, candidate);
        if (residual.valid == 0)
            return camera_quotient_failure(camera_quotient_expansion_failure, step);
        if (residual.order == 0) return camera_quotient_point(candidate, step);
        if (residual.order != initial.order) {
            // Знаки N-qD противоположны, D>0. Это доказанная огибающая
            // между соседними doubles, а не допуск по величине остатка.
            CameraEventInterval result;
            result.lo = upward ? previous : candidate;
            result.hi = upward ? candidate : previous;
            result.valid = 1;
            result.reason = camera_quotient_bracket;
            result.steps = step;
            return result;
        }
        previous = candidate;
    }
    return camera_quotient_failure(camera_quotient_step_budget, 4);
}

inline CameraEventInterval camera_event_interval(CameraEvent event) {
    if (!camera_quotient_event_valid(event))
        return camera_quotient_failure(camera_quotient_invalid_event, 0);
    if (event.numerator_hi == 0 && event.numerator_lo == 0)
        return camera_quotient_point(0, 0);
    if (event.denominator == 1 && event.numerator_lo == 0)
        return camera_quotient_point(event.numerator_hi, 0);

    // Native divide предлагает seed; его точность/понижение компилятором
    // не входит в доказательство. Результат без exact residual не выдаётся.
    QUOTIENT_PRECISE double numerator = event.numerator_hi + event.numerator_lo;
    QUOTIENT_PRECISE double seed = numerator / event.denominator;
    return camera_event_interval_seeded(event, seed);
}

#undef QUOTIENT_PRECISE
#ifdef __cplusplus
#ifdef _MSC_VER
#pragma float_control(pop)
#endif
#endif
#endif
