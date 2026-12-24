#pragma once
#define HUGE_VAL __builtin_huge_val()
#define INFINITY __builtin_inff()
#define NAN __builtin_nanf("")
#define M_PI 3.14159265358979323846
#define M_PI_2 1.57079632679489661923
#define M_E 2.7182818284590452354
#define M_SQRT2 1.41421356237309504880
#define isnan(x) ((x) != (x))
#define isinf(x) (__builtin_fabs(x) == __builtin_inf())
#define isfinite(x) (__builtin_fabs(x) < __builtin_inf())
#define signbit(x) (__builtin_copysign(1.0, (x)) < 0)
double sin(double x); double cos(double x); double tan(double x);
double asin(double x); double acos(double x); double atan(double x); double atan2(double y, double x);
double sinh(double x); double cosh(double x); double tanh(double x);
double asinh(double x); double acosh(double x); double atanh(double x);
double exp(double x); double log(double x); double log2(double x); double log10(double x); double log1p(double x); double expm1(double x); double exp2(double x);
double pow(double x, double y); double sqrt(double x); double cbrt(double x); double hypot(double x, double y);
double floor(double x); double ceil(double x); double trunc(double x); double round(double x); double rint(double x); double nearbyint(double x);
double fabs(double x); double fmod(double x, double y); double copysign(double x, double y);
double fmin(double x, double y); double fmax(double x, double y);
double ldexp(double x, int e); double frexp(double x, int *e); double modf(double x, double *i); double scalbn(double x, int e);
float sinf(float x); float cosf(float x); float tanf(float x); float atan2f(float y, float x); float sqrtf(float x);
float fabsf(float x); float floorf(float x); float ceilf(float x); float powf(float x, float y); float expf(float x); float logf(float x); float fmodf(float x, float y); float roundf(float x);
long lround(double x); long lrint(double x); long long llround(double x);
#define ldexpl ldexp
#define fabsl fabs
#define floorl floor
#define frexpl frexp
#define powl pow
#define fmodl fmod
