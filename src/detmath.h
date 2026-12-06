#ifndef TATTIE_DETMATH_H
#define TATTIE_DETMATH_H

float tt_sinf(float x);
float tt_cosf(float x);
void tt_sincosf(float x, float *out_sin, float *out_cos);
void tt_sincos_degrees(double degrees, double *out_sin, double *out_cos);
float tt_powf(float base, float exponent);

#endif
