// Compiler specifics, in one place (plan §2 rule 10). Code outside base/os and platform/ uses these macros, never
// __attribute__ or a compiler name check of its own.
#pragma once

#if defined(__GNUC__) || defined(__clang__)
 #define APP_ALWAYS_INLINE inline __attribute__((always_inline))
 #define APP_NOINLINE __attribute__((noinline))
 #define APP_RESTRICT __restrict__
 #define APP_LIKELY(x) __builtin_expect(! ! (x), 1)
 #define APP_UNLIKELY(x) __builtin_expect(! ! (x), 0)
 #define APP_HOT __attribute__((hot))
 #define APP_COLD __attribute__((cold))
 #define APP_PRINTF_FORMAT(fmt, args) __attribute__((format(printf, fmt, args)))
#else
 #error "base/Compiler.h: add this compiler (GCC and Clang are supported)"
#endif

// In register-heavy loops GCC's first scheduling pass can move loads
// ahead of their consumers and spill live vectors. Keep the second pass.
#if defined(__GNUC__) && ! defined(__clang__)
 #define APP_SCHEDULE_AFTER_RELOAD __attribute__((optimize("no-schedule-insns")))
#else
 #define APP_SCHEDULE_AFTER_RELOAD
#endif

// GCC's 32-bit ARM header writes the NEON float comparisons as C operators, and without fast-math it compares such
// vectors one lane at a time through the status register: some 40 instructions instead of one (base/simd/F32x4.h).
#if defined(__GNUC__) && ! defined(__clang__) && defined(__arm__)
 #define APP_SPLITS_FLOAT_COMPARES 1
#else
 #define APP_SPLITS_FLOAT_COMPARES 0
#endif

// Ask for the cache line `bytes` past p ahead of its use, in loops that walk sample data in order. On the SP-16's
// Cortex-A9 every first-level miss holds up the vector instructions behind it. Reads nothing: any address will do.
// APP_NO_PREFETCH leaves the hints out, to time a build with them against one without.
#if defined(__arm__) && ! defined(APP_NO_PREFETCH)
 #define APP_PREFETCH_AHEAD(p, bytes) __builtin_prefetch(reinterpret_cast<const char*>(p) + (bytes))
#else
 #define APP_PREFETCH_AHEAD(p, bytes) static_cast<void>(0)
#endif

// The size of the cache line used to keep producer and consumer data apart (Cortex-A9: 32 bytes; 64 is safe on every
// CPU we build for and is what x86-64 and Cortex-A53/A72 use).
inline constexpr unsigned kCacheLine = 64;

static_assert(sizeof(void*) == 4 || sizeof(void*) == 8, "32- or 64-bit targets only");
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
 #error "little-endian targets only (stock project files and the panel protocol are little-endian)"
#endif
