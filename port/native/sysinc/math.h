/* Minimal <math.h> for the lifted game (no macOS SDK). */
#pragma once
double sqrt(double); float sqrtf(float); double fabs(double); float fabsf(float);
double floor(double); float floorf(float); double ceil(double); float ceilf(float);
double trunc(double); float truncf(float); double rint(double); float rintf(float);
double nearbyint(double); float nearbyintf(float); double round(double); float roundf(float);
double frexp(double, int *); double ldexp(double, int); double remainder(double, double); double fmod(double, double);
double copysign(double, double); float copysignf(float, float);
#define INFINITY __builtin_inff()
#define NAN __builtin_nanf("")
#define HUGE_VAL __builtin_huge_val()
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
