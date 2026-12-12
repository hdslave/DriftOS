// Which numbers a model enum names (Enums.h: "append values, never renumber"). The native codec keeps a field's
// default for a number its enum does not name, so a damaged file, a hand edit or a project saved by a newer build
// cannot put an undeclared value in the model, where a table of names indexed by it would read past its end.
//
// Found at compile time from the compiler's spelling of a template argument: GCC and Clang print a named value as its
// name ("model::TrackType::Midi", "model::LfoShape::Pulse25") and any other number as a cast ending in that number
// ("(model::TrackType)7"). An enumerator named Count_ closes a list (LockSlot) and is not a value. The self-check at the
// end stops the build on a compiler that spells them otherwise, and so does any enum whose 0 does not read as named
// (every model enum starts there; Clang spells an enum inside a class template's values as casts), so the table can
// never quietly accept every number or none.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>

namespace model
{
namespace detail
{
template <auto V>
constexpr std::string_view spelling() noexcept
{
    return __PRETTY_FUNCTION__;
}

template <auto V>
constexpr bool named() noexcept
{
    constexpr std::string_view s = spelling<V>();
    constexpr auto at = s.find("V = "); // GCC "[with auto V = …; …]", Clang "[V = …]"
    static_assert(at != std::string_view::npos, "the function signature does not show the template argument");
    constexpr auto rest = s.substr(at + 4);
    constexpr auto arg = rest.substr(0, rest.find_first_of(";]"));
    // A number no enumerator has: digits after the cast's ')' (or a sign, or nothing). A name may end in digits too, but
    // after a letter or '_'; a name may start with '(' as well ("(anonymous namespace)::…" on Clang).
    constexpr auto last = arg.find_last_not_of("0123456789");
    if constexpr (last == std::string_view::npos || (last + 1 < arg.size() && (arg[last] == ')' || arg[last] == '-')))
        return false;
    else
        return arg != "Count_" && ! arg.ends_with("::Count_");
}

template <typename E, std::size_t... I>
constexpr std::array<bool, sizeof...(I)> namedValues(std::index_sequence<I...>) noexcept
{
    return {named<static_cast<E>(I)>()...};
}

// Every value of an 8-bit enum, named or not.
template <typename E>
inline constexpr auto kNamedValues = namedValues<E>(std::make_index_sequence<256> {});
} // namespace detail

// Whether `value` is one of enum E's named values (Count_ excluded).
template <typename E>
    requires std::is_enum_v<E>
constexpr bool namesValue(std::int64_t value) noexcept
{
    static_assert(std::is_same_v<std::underlying_type_t<E>, std::uint8_t>,
                  "model enums are std::uint8_t: a wider one needs a bounded check here");
    static_assert(detail::kNamedValues<E>[0],
                  "this compiler spells E's values as casts (an enum inside a class template?): see the top of this file");
    return value >= 0 && value < static_cast<std::int64_t>(detail::kNamedValues<E>.size()) &&
           detail::kNamedValues<E>[static_cast<std::size_t>(value)];
}

namespace detail
{
enum class SelfCheck : std::uint8_t { First, Second, Count_ };
static_assert(namesValue<SelfCheck>(0) && namesValue<SelfCheck>(1), "named values must be accepted");
static_assert(! namesValue<SelfCheck>(2) && ! namesValue<SelfCheck>(3) && ! namesValue<SelfCheck>(255) &&
                  ! namesValue<SelfCheck>(-1) && ! namesValue<SelfCheck>(256),
              "Count_, unnamed and out-of-range numbers must be refused");
} // namespace detail
} // namespace model
