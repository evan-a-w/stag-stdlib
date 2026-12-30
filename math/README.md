# Math

Native scalar floating-point utilities, 64-bit bit intrinsics, and a deterministic PRNG for Stag 2 (`compiled_only`, linking `-lm` on POSIX).

- `Math.Scalar` — `F32_math` and `F64_math` wrappers around `<math.h>` (`sqrt`, `floor`, `ceil`, `sin`, `cos`, `atan2`, `acos`, `copysign`, `fma`, `min`, `max`), range/NaN-safe float↔int and `f32`↔`f64` casts, thread-safe `"C"`-locale fixed-precision formatting (`to_string_fixed`), plus the `Scalar` modular implicit (`F32_scalar`, `F64_scalar`) and generic `clamp`/`lerp`/`approx_eq` helpers.
- `Math.Bits` — `u64` population count (`popcnt`), trailing/leading zero counts (`ctz`, `clz`, returning `64` on `0u64`), single-bit helpers, and ascending set-bit iteration (`iter_set_bits`, `fold_set_bits`).
- `Math.Rng` — opaque 32-byte deterministic SplitMix64 + xoshiro256** PRNG (`seed`, `to_state`, `of_state`, `next_u64`, `next_f32_01`, `next_f64_01`, unbiased rejection-sampled `next_range_int`).
