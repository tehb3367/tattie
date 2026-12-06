#include "detmath.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FLOAT_PI_OVER_4 0x1.921fb6p-1f
#define PI_SCALED_BY_2_POW_MINUS_63 0x1.921fb54442d18p-62
#define DEGREES_TO_RADIANS 0x1.1df46a2529d39p-6
#define FLOAT_EXPONENT_BIAS_AND_MANTISSA 150
#define TWO_OVER_PI_WINDOW_ORIGIN 30
#define QUADRANT_FRACTION_BITS 62u
#define QUIET_NAN_FLOAT_BITS UINT32_C(0x7fc00000)
#define QUIET_NAN_DOUBLE_BITS UINT64_C(0x7ff8000000000000)

static const uint32_t two_over_pi_words[] = {
    0x00000000u, 0xa2f9836eu, 0x4e441529u, 0xfc2757d1u, 0xf534ddc0u,
    0xdb629599u, 0x3c439041u, 0xfe5163abu, 0xdebbc561u,
};

static const double sin_coefficients[] = {
    -0x1.5555555555555p-3, 0x1.1111111111111p-7,  -0x1.a01a01a01a01ap-13,
    0x1.71de3a556c734p-19, -0x1.ae64567f544e4p-26, 0x1.6124613a86d09p-33,
    -0x1.ae7f3e733b81fp-41, 0x1.952c77030ad4ap-49,
};

static const double cos_coefficients[] = {
    -0x1.0000000000000p-1, 0x1.5555555555555p-5,  -0x1.6c16c16c16c17p-10,
    0x1.a01a01a01a01ap-16, -0x1.27e4fb7789f5cp-22, 0x1.1eed8eff8d898p-29,
    -0x1.93974a8c07c9dp-37, 0x1.ae7f3e733b81fp-45, -0x1.6827863b97d97p-53,
};

static float quiet_nan_float(void) {
    uint32_t bits = QUIET_NAN_FLOAT_BITS;
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static double quiet_nan_double(void) {
    uint64_t bits = QUIET_NAN_DOUBLE_BITS;
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static double polynomial(const double *coefficients, size_t count, double z) {
    double sum = coefficients[count - 1u];
    for (size_t i = count - 1u; i > 0u; --i) {
        sum = sum * z + coefficients[i - 1u];
    }
    return sum;
}

static double sin_kernel(double r) {
    double z = r * r;
    return r + (r * z) * polynomial(sin_coefficients, sizeof sin_coefficients / sizeof(double), z);
}

static double cos_kernel(double r) {
    double z = r * r;
    return 1.0 + z * polynomial(cos_coefficients, sizeof cos_coefficients / sizeof(double), z);
}

static void quadrant_sincos(double r, unsigned int quadrant, double *out_sin, double *out_cos) {
    double s = sin_kernel(r);
    double c = cos_kernel(r);
    switch (quadrant & 3u) {
    case 0u:
        *out_sin = s;
        *out_cos = c;
        break;
    case 1u:
        *out_sin = c;
        *out_cos = -s;
        break;
    case 2u:
        *out_sin = -s;
        *out_cos = -c;
        break;
    default:
        *out_sin = -c;
        *out_cos = s;
        break;
    }
}

static uint32_t two_over_pi_window(unsigned int bit) {
    unsigned int word = bit >> 5;
    unsigned int shift = bit & 31u;
    uint64_t pair = ((uint64_t)two_over_pi_words[word] << 32) | two_over_pi_words[word + 1u];
    return (uint32_t)(pair >> (32u - shift));
}

static double reduce_quadrants_bits(uint32_t abs_bits, unsigned int *out_quadrant) {
    int exponent = (int)(abs_bits >> 23) - FLOAT_EXPONENT_BIAS_AND_MANTISSA;
    uint64_t mantissa = (uint64_t)((abs_bits & 0x7fffffu) | 0x800000u);
    unsigned int origin = (unsigned int)(exponent + TWO_OVER_PI_WINDOW_ORIGIN);
    uint64_t high = mantissa * two_over_pi_window(origin);
    uint64_t middle = mantissa * two_over_pi_window(origin + 32u);
    uint64_t low = mantissa * two_over_pi_window(origin + 64u);
    uint64_t turns = (high << 32) + middle + (low >> 32);
    uint64_t quadrant = (turns + (UINT64_C(1) << (QUADRANT_FRACTION_BITS - 1u))) >>
                        QUADRANT_FRACTION_BITS;
    uint64_t fraction = turns - (quadrant << QUADRANT_FRACTION_BITS);
    double signed_fraction = fraction >= (UINT64_C(1) << 63)
                                 ? -(double)(~fraction + 1u)
                                 : (double)fraction;
    *out_quadrant = (unsigned int)(quadrant & 3u);
    return signed_fraction * PI_SCALED_BY_2_POW_MINUS_63;
}

static void sincos_kernel_estrin(double r, double *out_sin, double *out_cos) {
    double z = r * r;
    double z2 = z * z;
    double z4 = z2 * z2;

    double s0 = -0x1.5555555555555p-3 + z * 0x1.1111111111111p-7;
    double s1 = -0x1.a01a01a01a01ap-13 + z * 0x1.71de3a556c734p-19;
    double s2 = -0x1.ae64567f544e4p-26 + z * 0x1.6124613a86d09p-33;
    double s3 = -0x1.ae7f3e733b81fp-41 + z * 0x1.952c77030ad4ap-49;
    double sp = (s0 + z2 * s1) + z4 * (s2 + z2 * s3);
    *out_sin = r + (r * z) * sp;

    double c0 = -0x1.0000000000000p-1 + z * 0x1.5555555555555p-5;
    double c1 = -0x1.6c16c16c16c17p-10 + z * 0x1.a01a01a01a01ap-16;
    double c2 = -0x1.27e4fb7789f5cp-22 + z * 0x1.1eed8eff8d898p-29;
    double c3 =
        -0x1.93974a8c07c9dp-37 + z * (0x1.ae7f3e733b81fp-45 + z * -0x1.6827863b97d97p-53);
    double cp = (c0 + z2 * c1) + z4 * (c2 + z2 * c3);
    *out_cos = 1.0 + z * cp;
}

void tt_sincosf(float x, float *out_sin, float *out_cos) {
    uint32_t bits;
    memcpy(&bits, &x, sizeof bits);
    uint32_t abs_bits = bits & UINT32_C(0x7fffffff);
    if (abs_bits >= UINT32_C(0x7f800000)) {
        float nan_val = quiet_nan_float();
        *out_sin = nan_val;
        *out_cos = nan_val;
        return;
    }
    if (abs_bits < UINT32_C(0x3f490fdb)) {
        float mag;
        memcpy(&mag, &abs_bits, sizeof mag);
        double s;
        double c;
        sincos_kernel_estrin((double)mag, &s, &c);
        *out_sin = (float)((bits & UINT32_C(0x80000000)) ? -s : s);
        *out_cos = (float)c;
        return;
    }
    unsigned int quadrant = 0u;
    double r = reduce_quadrants_bits(abs_bits, &quadrant);
    double sk;
    double ck;
    sincos_kernel_estrin(r, &sk, &ck);
    double s;
    double c;
    switch (quadrant) {
    case 0u:
        s = sk;
        c = ck;
        break;
    case 1u:
        s = ck;
        c = -sk;
        break;
    case 2u:
        s = -sk;
        c = -ck;
        break;
    default:
        s = -ck;
        c = sk;
        break;
    }
    *out_sin = (float)((bits & UINT32_C(0x80000000)) ? -s : s);
    *out_cos = (float)c;
}

float tt_sinf(float x) {
    float s;
    float c;
    tt_sincosf(x, &s, &c);
    return s;
}

float tt_cosf(float x) {
    float s;
    float c;
    tt_sincosf(x, &s, &c);
    return c;
}

void tt_sincos_degrees(double degrees, double *out_sin, double *out_cos) {
    if (isnan(degrees) || isinf(degrees)) {
        *out_sin = quiet_nan_double();
        *out_cos = quiet_nan_double();
        return;
    }
    double reduced = fmod(degrees, 360.0);
    double quarter_turns = nearbyint(reduced / 90.0);
    double radians = (reduced - quarter_turns * 90.0) * DEGREES_TO_RADIANS;
    int quadrant = ((int)quarter_turns % 4 + 4) % 4;
    quadrant_sincos(radians, (unsigned int)quadrant, out_sin, out_cos);
}

static double det_log2(double x) {
    int exponent = 0;
    double m = frexp(x, &exponent);
    if (m < 0x1.6a09e667f3bcdp-1) {
        m *= 2.0;
        exponent -= 1;
    }
    double s = (m - 1.0) / (m + 1.0);
    double z = s * s;
    double series = 1.0 / 19.0;
    for (int k = 17; k >= 1; k -= 2) {
        series = series * z + 1.0 / (double)k;
    }
    return (double)exponent + 2.0 * s * series * 0x1.71547652b82fep0;
}

static double det_exp2(double t) {
    if (t > 1024.0) {
        return HUGE_VAL;
    }
    if (t < -1100.0) {
        return 0.0;
    }
    double n = floor(t);
    double f = (t - n) * 0x1.62e42fefa39efp-1;
    double term = 1.0;
    double sum = 1.0;
    for (int k = 1; k <= 18; ++k) {
        term = term * f / (double)k;
        sum += term;
    }
    return ldexp(sum, (int)n);
}

float tt_powf(float base, float exponent) {
    if (exponent == 0.0f || base == 1.0f) {
        return 1.0f;
    }
    if (isnan(base) || isnan(exponent) || isinf(base) || isinf(exponent)) {
        return quiet_nan_float();
    }
    if (base == 0.0f) {
        return exponent > 0.0f ? 0.0f : (float)HUGE_VAL;
    }
    if (base < 0.0f) {
        return quiet_nan_float();
    }
    return (float)det_exp2((double)exponent * det_log2((double)base));
}
