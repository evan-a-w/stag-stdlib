#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdatomic.h>
#endif

#include <stag_ffi.h>
#include <locale.h>

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

_Static_assert(sizeof(unsigned long long) == 8,
               "expected 64-bit unsigned long long for bit intrinsics");

/* --- Numeric conversions (defined for NaN and out-of-range inputs) --- */

static int64_t f32_to_i64_checked(float x) {
    if (isnan(x)) {
        return 0;
    }
    if (x <= -0x1p63f) {
        return INT64_MIN;
    }
    if (x >= 0x1p63f) {
        return INT64_MAX;
    }
    return (int64_t)x;
}

static int64_t f64_to_i64_checked(double x) {
    if (isnan(x)) {
        return 0;
    }
    if (x <= -0x1p63) {
        return INT64_MIN;
    }
    if (x >= 0x1p63) {
        return INT64_MAX;
    }
    return (int64_t)x;
}

float stag_math_f32_of_int(int64_t x) { return (float)x; }
int64_t stag_math_f32_to_int_trunc(float x) { return f32_to_i64_checked(x); }
int64_t stag_math_f32_to_int_floor(float x) { return f32_to_i64_checked(floorf(x)); }

double stag_math_f64_of_int(int64_t x) { return (double)x; }
int64_t stag_math_f64_to_int_trunc(double x) { return f64_to_i64_checked(x); }
int64_t stag_math_f64_to_int_floor(double x) { return f64_to_i64_checked(floor(x)); }

float stag_math_f32_of_f64(double x) { return (float)x; }
double stag_math_f64_of_f32(float x) { return (double)x; }

/* --- Deterministic decimal formatting (normalizes -0.0 and -0.000) --- */

/* The published locale is immutable and lives for the process lifetime. */
#ifdef _WIN32
static INIT_ONCE numeric_locale_once = INIT_ONCE_STATIC_INIT;
static _locale_t cached_numeric_locale = NULL;

static BOOL CALLBACK init_numeric_locale_cb(PINIT_ONCE once, PVOID param,
                                            PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    cached_numeric_locale = _create_locale(LC_NUMERIC, "C");
    return cached_numeric_locale != NULL;
}

static _locale_t numeric_locale(void) {
    if (!InitOnceExecuteOnce(&numeric_locale_once, init_numeric_locale_cb,
                             NULL, NULL)) {
        return NULL;
    }
    return cached_numeric_locale;
}
#else
static locale_t numeric_locale(void) {
    static _Atomic(locale_t) cached;
    locale_t current = atomic_load(&cached);
    if (current) {
        return current;
    }
    locale_t candidate = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (!candidate) {
        return (locale_t)0;
    }
    if (atomic_compare_exchange_strong(&cached, &current, candidate)) {
        return candidate;
    }
    freelocale(candidate);
    return current;
}
#endif

static stag_str_t format_double_fixed(double x, int64_t decimals) {
    if (isnan(x)) {
        return stag_str_new((const uint8_t *)"nan", 3);
    }
    if (isinf(x)) {
        if (signbit(x)) {
            return stag_str_new((const uint8_t *)"-inf", 4);
        }
        return stag_str_new((const uint8_t *)"inf", 3);
    }
    if (decimals < 0) {
        decimals = 0;
    } else if (decimals > 18) {
        decimals = 18;
    }
    if (x == 0.0) {
        x = 0.0;
    }
    char buf[512];
#ifdef _WIN32
    _locale_t numeric = numeric_locale();
    if (!numeric) {
        return stag_str_new(NULL, 0);
    }
    int n = _snprintf_l(buf, sizeof(buf), "%.*f", numeric, (int)decimals, x);
#else
    /* Change only the calling thread's numeric locale. */
    locale_t numeric = numeric_locale();
    if (!numeric) {
        return stag_str_new(NULL, 0);
    }
    locale_t previous = uselocale(numeric);
    if (!previous) {
        return stag_str_new(NULL, 0);
    }
    int n = snprintf(buf, sizeof(buf), "%.*f", (int)decimals, x);
    uselocale(previous);
#endif
    if (n < 0 || (size_t)n >= sizeof(buf)) {
        return stag_str_new(NULL, 0);
    }
    size_t len = (size_t)n;
    if (len > 1 && buf[0] == '-') {
        bool all_zero = true;
        for (size_t i = 1; i < len; i++) {
            if (buf[i] != '0' && buf[i] != '.') {
                all_zero = false;
                break;
            }
        }
        if (all_zero) {
            return stag_str_new((const uint8_t *)(buf + 1), len - 1);
        }
    }
    return stag_str_new((const uint8_t *)buf, len);
}

stag_str_t stag_math_f32_to_string_fixed(int64_t decimals, float x) {
    return format_double_fixed((double)x, decimals);
}

stag_str_t stag_math_f64_to_string_fixed(int64_t decimals, double x) {
    return format_double_fixed(x, decimals);
}

/* --- 64-bit bit intrinsics --- */

int64_t stag_math_popcnt_u64(uint64_t x) {
#if defined(_MSC_VER) && !defined(__clang__)
#if defined(_M_X64)
    return (int64_t)__popcnt64(x);
#elif defined(_M_ARM64)
    return (int64_t)_CountOneBits64(x);
#else
    x = x - ((x >> 1) & UINT64_C(0x5555555555555555));
    x = (x & UINT64_C(0x3333333333333333)) +
        ((x >> 2) & UINT64_C(0x3333333333333333));
    x = (x + (x >> 4)) & UINT64_C(0x0f0f0f0f0f0f0f0f);
    return (int64_t)((x * UINT64_C(0x0101010101010101)) >> 56);
#endif
#else
    return (int64_t)__builtin_popcountll((unsigned long long)x);
#endif
}

int64_t stag_math_ctz_u64(uint64_t x) {
    if (x == 0) {
        return 64;
    }
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long idx = 0;
    _BitScanForward64(&idx, x);
    return (int64_t)idx;
#else
    return (int64_t)__builtin_ctzll((unsigned long long)x);
#endif
}

int64_t stag_math_clz_u64(uint64_t x) {
    if (x == 0) {
        return 64;
    }
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long idx = 0;
    _BitScanReverse64(&idx, x);
    return (int64_t)(63u - idx);
#else
    return (int64_t)__builtin_clzll((unsigned long long)x);
#endif
}
