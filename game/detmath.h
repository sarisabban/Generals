/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	detmath.h: bit-identical transcendental functions on every OS, CPU and
**	compiler, so the lockstep simulation computes the same results on macOS,
**	Linux and Windows (the C libraries' sin/cos/atan2/pow/... differ in the
**	last bit between Apple libm, glibc and the MSVC/MinGW CRTs).
**
**	Everything here uses only IEEE-754 basic operations (+ - * / sqrt) and
**	exact helpers (floor, frexp, ldexp, fabs), evaluated in double precision
**	in a fixed order; the build disables FMA contraction (-ffp-contract=off),
**	and the code is header-only so each translation unit gets it with the
**	game's floating-point flags. Accuracy: within a few double ulps, i.e. the
**	float versions are (almost always) correctly rounded.
**
**	compat.h maps the C names (sin, sinf, atan2, pow, ...) onto these, so the
**	original sources need no edits.
*/
#pragma once
#ifndef PORT_DETMATH_H
#define PORT_DETMATH_H

#include <cmath>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace PortDetMath {

constexpr double kPi      = 3.14159265358979311600e+00;
constexpr double kPiO2    = 1.57079632679489655800e+00;
constexpr double kPiO4    = 7.85398163397448278999e-01;
// pi/2 split in three parts whose products with a small integer k are exact (Cody-Waite)
constexpr double kPiO2_1  = 1.57079632673412561417e+00;	// first 33 bits of pi/2
constexpr double kPiO2_2  = 6.077100506303966e-11;	// next 33 bits
constexpr double kPiO2_3  = 2.0222662487959506e-21;	// rest (pi/2 - _1 - _2)
constexpr double kInvPiO2 = 6.36619772367581382433e-01;
constexpr double kLn2Hi   = 6.93147180369123816490e-01;	// ln 2, upper 32 bits (k*hi exact)
constexpr double kLn2Lo   = 1.90821492927058770002e-10;
constexpr double kInvLn2  = 1.44269504088896338700e+00;
constexpr double kInvLn10 = 4.34294481903251816668e-01;

inline double nan_() { return std::numeric_limits<double>::quiet_NaN(); }
inline bool isnan_(double x) { return std::isnan(x); }
inline bool isinf_(double x) { return std::isinf(x); }

// sin(r), cos(r) for |r| <= pi/4: Taylor series (terms below 2^-60 relative dropped)
inline double sinKernel(double r)
{
	const double z = r * r;
	double p = 1.0 / 355687428096000.0;		// 1/17!
	p = p * z - 1.0 / 1307674368000.0;		// 1/15!
	p = p * z + 1.0 / 6227020800.0;			// 1/13!
	p = p * z - 1.0 / 39916800.0;			// 1/11!
	p = p * z + 1.0 / 362880.0;				// 1/9!
	p = p * z - 1.0 / 5040.0;				// 1/7!
	p = p * z + 1.0 / 120.0;				// 1/5!
	p = p * z - 1.0 / 6.0;					// 1/3!
	return r + r * z * p;
}
inline double cosKernel(double r)
{
	const double z = r * r;
	double p = -1.0 / 6402373705728000.0;	// -1/18!
	p = p * z + 1.0 / 20922789888000.0;		// 1/16!
	p = p * z - 1.0 / 87178291200.0;		// 1/14!
	p = p * z + 1.0 / 479001600.0;			// 1/12!
	p = p * z - 1.0 / 3628800.0;			// 1/10!
	p = p * z + 1.0 / 40320.0;				// 1/8!
	p = p * z - 1.0 / 720.0;				// 1/6!
	p = p * z + 1.0 / 24.0;					// 1/4!
	const double hz = 0.5 * z;
	const double w = 1.0 - hz;
	return w + (((1.0 - w) - hz) + z * z * p);
}

// x = k*(pi/2) + r with |r| <= ~pi/4; returns k mod 4
inline int reduce(double x, double &r)
{
	const double ax = std::fabs(x);
	if (ax <= kPiO4) { r = x; return 0; }
	if (ax < 1.0e9) {
		const double k = std::floor(x * kInvPiO2 + 0.5);
		r = ((x - k * kPiO2_1) - k * kPiO2_2) - k * kPiO2_3;
		const int64_t ki = (int64_t)k;
		return (int)(ki & 3);
	}
	// huge arguments (never in the game): exact reduction modulo the double 2*pi,
	// deterministic though not an exact multiple of the true pi
	const double t = std::fmod(x, 2.0 * kPi);
	const double k = std::floor(t * kInvPiO2 + 0.5);
	r = t - k * kPiO2;
	return (int)(((int64_t)k) & 3);
}

inline double sin(double x)
{
	if (isnan_(x) || isinf_(x)) return nan_();
	if (x == 0.0) return x;	// keeps -0
	double r; const int q = reduce(x, r);
	switch (q) {
	case 0: return sinKernel(r);
	case 1: return cosKernel(r);
	case 2: return -sinKernel(r);
	default: return -cosKernel(r);
	}
}
inline double cos(double x)
{
	if (isnan_(x) || isinf_(x)) return nan_();
	double r; const int q = reduce(x, r);
	switch (q) {
	case 0: return cosKernel(r);
	case 1: return -sinKernel(r);
	case 2: return -cosKernel(r);
	default: return sinKernel(r);
	}
}
inline double tan(double x)
{
	if (isnan_(x) || isinf_(x)) return nan_();
	if (x == 0.0) return x;
	double r; const int q = reduce(x, r);
	const double s = sinKernel(r), c = cosKernel(r);
	return (q & 1) ? -c / s : s / c;
}

// atan for 0 <= x <= 1: halve the angle twice (atan x = 2 atan(x / (1 + sqrt(1 + x^2))))
// to t <= tan(pi/16) ~ 0.199, then atan t = t (1 - z/3 + z^2/5 - ...), z = t^2, to z^13
inline double atanKernel(double x)
{
	double t = x / (1.0 + std::sqrt(1.0 + x * x));
	t = t / (1.0 + std::sqrt(1.0 + t * t));
	const double z = t * t;
	double q = -1.0 / 27.0;
	for (int k = 12; k >= 0; --k)
		q = ((k & 1) ? -1.0 : 1.0) / (2 * k + 1) + z * q;
	return 4.0 * (t * q);
}
inline double atan(double x)
{
	if (isnan_(x)) return x;
	if (isinf_(x)) return x > 0 ? kPiO2 : -kPiO2;
	if (x == 0.0) return x;
	const double ax = std::fabs(x);
	double r;
	if (ax <= 1.0) r = atanKernel(ax);
	else r = kPiO2 - atanKernel(1.0 / ax);
	return x < 0 ? -r : r;
}
inline double atan2(double y, double x)
{
	if (isnan_(x) || isnan_(y)) return x + y;
	const bool yneg = std::signbit(y), xneg = std::signbit(x);
	if (y == 0.0) {
		if (!xneg) return y;	// +-0
		return yneg ? -kPi : kPi;
	}
	if (x == 0.0) return yneg ? -kPiO2 : kPiO2;
	if (isinf_(x)) {
		if (isinf_(y)) {
			const double a = xneg ? 3.0 * kPiO4 : kPiO4;
			return yneg ? -a : a;
		}
		if (!xneg) return yneg ? -0.0 : 0.0;
		return yneg ? -kPi : kPi;
	}
	if (isinf_(y)) return yneg ? -kPiO2 : kPiO2;
	const double ax = std::fabs(x), ay = std::fabs(y);
	double a;
	if (ay <= ax) a = atanKernel(ay / ax);
	else a = kPiO2 - atanKernel(ax / ay);
	if (xneg) a = kPi - a;
	return yneg ? -a : a;
}
inline double asin(double x)
{
	if (isnan_(x)) return x;
	const double ax = std::fabs(x);
	if (ax > 1.0) return nan_();
	if (x == 0.0) return x;
	const double r = atan2(ax, std::sqrt((1.0 - ax) * (1.0 + ax)));
	return x < 0 ? -r : r;
}
inline double acos(double x)
{
	if (isnan_(x)) return x;
	if (std::fabs(x) > 1.0) return nan_();
	return atan2(std::sqrt((1.0 - x) * (1.0 + x)), x);
}

inline double exp(double x)
{
	if (isnan_(x)) return x;
	if (x > 709.782712893384) return std::numeric_limits<double>::infinity();
	if (x < -745.2) return 0.0;
	const double k = std::floor(x * kInvLn2 + 0.5);
	const double r = (x - k * kLn2Hi) - k * kLn2Lo;	// |r| <= ~0.347
	// e^r by Taylor to r^14
	double p = 1.0 / 87178291200.0;			// 1/14!
	p = p * r + 1.0 / 6227020800.0;
	p = p * r + 1.0 / 479001600.0;
	p = p * r + 1.0 / 39916800.0;
	p = p * r + 1.0 / 3628800.0;
	p = p * r + 1.0 / 362880.0;
	p = p * r + 1.0 / 40320.0;
	p = p * r + 1.0 / 5040.0;
	p = p * r + 1.0 / 720.0;
	p = p * r + 1.0 / 120.0;
	p = p * r + 1.0 / 24.0;
	p = p * r + 1.0 / 6.0;
	p = p * r + 0.5;
	const double e = 1.0 + (r + r * r * p);
	return std::ldexp(e, (int)k);
}
inline double log(double x)
{
	if (isnan_(x)) return x;
	if (x < 0.0) return nan_();
	if (x == 0.0) return -std::numeric_limits<double>::infinity();
	if (isinf_(x)) return x;
	int e;
	double m = std::frexp(x, &e);		// x = m * 2^e, m in [0.5, 1)
	if (m < 0.70710678118654752440) { m *= 2.0; e -= 1; }
	const double f = m - 1.0;			// [-0.293, 0.414]
	const double sv = f / (2.0 + f);	// |s| <= 0.1716; log(1+f) = 2 atanh(s)
	const double z = sv * sv;
	double q = 1.0 / 25.0;				// 2s (1 + z/3 + z^2/5 + ... + z^12/25)
	for (int k = 11; k >= 0; --k)
		q = 1.0 / (2 * k + 1) + z * q;
	const double logm = 2.0 * sv * q;
	const double de = (double)e;
	return de * kLn2Hi + (logm + de * kLn2Lo);
}
inline double log10(double x) { return log(x) * kInvLn10; }

inline bool isInteger(double y) { return std::floor(y) == y; }
inline bool isOddInteger(double y) { return isInteger(y) && std::fabs(y) < 9007199254740992.0 && std::fmod(y, 2.0) != 0.0; }

inline double pow(double x, double y)
{
	if (y == 0.0) return 1.0;
	if (x == 1.0) return 1.0;
	if (isnan_(x) || isnan_(y)) return x + y;
	if (isinf_(y)) {
		const double ax = std::fabs(x);
		if (ax == 1.0) return 1.0;
		return ((ax > 1.0) == (y > 0)) ? std::numeric_limits<double>::infinity() : 0.0;
	}
	const bool yOdd = isOddInteger(y);
	if (x == 0.0) {
		if (y < 0) return yOdd ? std::copysign(std::numeric_limits<double>::infinity(), x) : std::numeric_limits<double>::infinity();
		return yOdd ? x : 0.0;
	}
	if (isinf_(x)) {
		if (x > 0) return y > 0 ? x : 0.0;
		const double r = y > 0 ? std::numeric_limits<double>::infinity() : 0.0;
		return yOdd ? -r : r;
	}
	double sign = 1.0;
	if (x < 0.0) {
		if (!isInteger(y)) return nan_();
		if (yOdd) sign = -1.0;
		x = -x;
	}
	// small integer exponents: repeated squaring (exact for the common squares/cubes)
	if (isInteger(y) && std::fabs(y) <= 64.0) {
		int n = (int)std::fabs(y);
		double result = 1.0, b = x;
		while (n) { if (n & 1) result *= b; b *= b; n >>= 1; }
		if (y < 0) result = 1.0 / result;
		return sign * result;
	}
	return sign * exp(y * log(x));
}

} // namespace PortDetMath

// C-callable names the libm calls are redirected to (see the macros below)
inline double port_sin(double x) { return PortDetMath::sin(x); }
inline double port_cos(double x) { return PortDetMath::cos(x); }
inline double port_tan(double x) { return PortDetMath::tan(x); }
inline double port_asin(double x) { return PortDetMath::asin(x); }
inline double port_acos(double x) { return PortDetMath::acos(x); }
inline double port_atan(double x) { return PortDetMath::atan(x); }
inline double port_atan2(double y, double x) { return PortDetMath::atan2(y, x); }
inline double port_exp(double x) { return PortDetMath::exp(x); }
inline double port_log(double x) { return PortDetMath::log(x); }
inline double port_log10(double x) { return PortDetMath::log10(x); }
inline double port_pow(double x, double y) { return PortDetMath::pow(x, y); }
inline float port_sin(float x) { return (float)PortDetMath::sin(x); }
inline float port_cos(float x) { return (float)PortDetMath::cos(x); }
inline float port_tan(float x) { return (float)PortDetMath::tan(x); }
inline float port_asin(float x) { return (float)PortDetMath::asin(x); }
inline float port_acos(float x) { return (float)PortDetMath::acos(x); }
inline float port_atan(float x) { return (float)PortDetMath::atan(x); }
inline float port_atan2(float y, float x) { return (float)PortDetMath::atan2(y, x); }
inline float port_exp(float x) { return (float)PortDetMath::exp(x); }
inline float port_log(float x) { return (float)PortDetMath::log(x); }
inline float port_log10(float x) { return (float)PortDetMath::log10(x); }
inline float port_pow(float x, float y) { return (float)PortDetMath::pow(x, y); }
inline long double port_sin(long double x) { return PortDetMath::sin((double)x); }
inline long double port_cos(long double x) { return PortDetMath::cos((double)x); }
inline long double port_tan(long double x) { return PortDetMath::tan((double)x); }
inline long double port_asin(long double x) { return PortDetMath::asin((double)x); }
inline long double port_acos(long double x) { return PortDetMath::acos((double)x); }
inline long double port_atan(long double x) { return PortDetMath::atan((double)x); }
inline long double port_atan2(long double y, long double x) { return PortDetMath::atan2((double)y, (double)x); }
inline long double port_exp(long double x) { return PortDetMath::exp((double)x); }
inline long double port_log(long double x) { return PortDetMath::log((double)x); }
inline long double port_log10(long double x) { return PortDetMath::log10((double)x); }
inline long double port_pow(long double x, long double y) { return PortDetMath::pow((double)x, (double)y); }
// integer arguments promote to double, as with <cmath>
#define PORT_DETMATH_INT1(f) \
	template <class T, typename std::enable_if<std::is_integral<T>::value, int>::type = 0> \
	inline double f(T x) { return f((double)x); }
PORT_DETMATH_INT1(port_sin) PORT_DETMATH_INT1(port_cos) PORT_DETMATH_INT1(port_tan)
PORT_DETMATH_INT1(port_asin) PORT_DETMATH_INT1(port_acos) PORT_DETMATH_INT1(port_atan)
PORT_DETMATH_INT1(port_exp) PORT_DETMATH_INT1(port_log) PORT_DETMATH_INT1(port_log10)
#undef PORT_DETMATH_INT1
// mixed two-argument calls (pow(float, double), atan2(int, float), ...) follow the <cmath> promotion rules
template <class A, class B, typename std::enable_if<std::is_arithmetic<A>::value && std::is_arithmetic<B>::value
	&& !(std::is_same<A, B>::value && std::is_floating_point<A>::value), int>::type = 0>
inline auto port_pow(A x, B y) -> decltype(x + y + 0.0f)
{
	typedef decltype(x + y + 0.0f) R;
	typedef typename std::conditional<std::is_same<R, float>::value, float, double>::type C;
	return (R)port_pow((C)x, (C)y);
}
template <class A, class B, typename std::enable_if<std::is_arithmetic<A>::value && std::is_arithmetic<B>::value
	&& !(std::is_same<A, B>::value && std::is_floating_point<A>::value), int>::type = 0>
inline auto port_atan2(A y, B x) -> decltype(x + y + 0.0f)
{
	typedef decltype(x + y + 0.0f) R;
	typedef typename std::conditional<std::is_same<R, float>::value, float, double>::type C;
	return (R)port_atan2((C)y, (C)x);
}
inline float port_sinf(float x) { return port_sin(x); }
inline float port_cosf(float x) { return port_cos(x); }
inline float port_tanf(float x) { return port_tan(x); }
inline float port_asinf(float x) { return port_asin(x); }
inline float port_acosf(float x) { return port_acos(x); }
inline float port_atanf(float x) { return port_atan(x); }
inline float port_atan2f(float y, float x) { return port_atan2(y, x); }
inline float port_expf(float x) { return port_exp(x); }
inline float port_logf(float x) { return port_log(x); }
inline float port_log10f(float x) { return port_log10(x); }
inline float port_powf(float x, float y) { return port_pow(x, y); }

namespace std {
	using ::port_sin; using ::port_cos; using ::port_tan; using ::port_asin; using ::port_acos;
	using ::port_atan; using ::port_atan2; using ::port_exp; using ::port_log; using ::port_log10; using ::port_pow;
	using ::port_sinf; using ::port_cosf; using ::port_tanf; using ::port_asinf; using ::port_acosf;
	using ::port_atanf; using ::port_atan2f; using ::port_expf; using ::port_logf; using ::port_log10f; using ::port_powf;
}

#ifndef PORT_DETMATH_NO_MACROS
#	define sin(...) port_sin(__VA_ARGS__)
#	define cos(...) port_cos(__VA_ARGS__)
#	define tan(...) port_tan(__VA_ARGS__)
#	define asin(...) port_asin(__VA_ARGS__)
#	define acos(...) port_acos(__VA_ARGS__)
#	define atan(...) port_atan(__VA_ARGS__)
#	define atan2(...) port_atan2(__VA_ARGS__)
#	define exp(...) port_exp(__VA_ARGS__)
#	define log(...) port_log(__VA_ARGS__)
#	define log10(...) port_log10(__VA_ARGS__)
#	define pow(...) port_pow(__VA_ARGS__)
#	define sinf(...) port_sinf(__VA_ARGS__)
#	define cosf(...) port_cosf(__VA_ARGS__)
#	define tanf(...) port_tanf(__VA_ARGS__)
#	define asinf(...) port_asinf(__VA_ARGS__)
#	define acosf(...) port_acosf(__VA_ARGS__)
#	define atanf(...) port_atanf(__VA_ARGS__)
#	define atan2f(...) port_atan2f(__VA_ARGS__)
#	define expf(...) port_expf(__VA_ARGS__)
#	define logf(...) port_logf(__VA_ARGS__)
#	define log10f(...) port_log10f(__VA_ARGS__)
#	define powf(...) port_powf(__VA_ARGS__)
#endif

#endif /* PORT_DETMATH_H */
