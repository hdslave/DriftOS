// Copies one small object where it is. Past 64 bytes GCC calls memcpy for an assignment on 32-bit ARM, and a call costs
// more there than the words themselves: a note's start makes several.
#pragma once

#include "base/Compiler.h"

#include <cstddef>
#include <cstring>
#include <type_traits>

namespace base
{
template <typename T> APP_ALWAYS_INLINE void copySmall(T& to, const T& from) noexcept
{
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 192);
    constexpr std::size_t kInline = 64; // the longest copy GCC writes out
    constexpr std::size_t whole = sizeof(T) / kInline * kInline;
    // Named here, the alignment gives load and store multiple. GCC does not follow it through the cast.
    auto* const d = static_cast<std::byte*>(__builtin_assume_aligned(&to, alignof(T)));
    const auto* const s = static_cast<const std::byte*>(__builtin_assume_aligned(&from, alignof(T)));
    if constexpr (whole >= kInline)
        std::memcpy(d, s, kInline);
    if constexpr (whole >= 2 * kInline)
        std::memcpy(d + kInline, s + kInline, kInline);
    if constexpr (whole >= 3 * kInline)
        std::memcpy(d + 2 * kInline, s + 2 * kInline, kInline);
    if constexpr (sizeof(T) > whole)
        std::memcpy(d + whole, s + whole, sizeof(T) - whole);
}
} // namespace base
