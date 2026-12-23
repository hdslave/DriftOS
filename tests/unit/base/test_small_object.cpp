// A small object's copy in place (base/SmallObject.h): every byte of it, and none beside it, at the sizes either side
// of each 64-byte piece.
#include "base/SmallObject.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace
{
template <std::size_t Words> void copiesExactly()
{
    struct Object
    {
        std::array<std::uint32_t, Words> words;
    };
    struct Guarded
    {
        std::uint32_t before = 0xa5a5a5a5u;
        Object object {};
        std::uint32_t after = 0x5a5a5a5au;
    } to;
    Object from {};
    for (std::size_t i = 0; i < Words; ++i)
        from.words[i] = 0x01020304u * static_cast<std::uint32_t>(i + 1);
    base::copySmall(to.object, from);
    CAPTURE(Words);
    CHECK(to.object.words == from.words);
    CHECK(to.before == 0xa5a5a5a5u);
    CHECK(to.after == 0x5a5a5a5au);
}
} // namespace

TEST_CASE("small-object: a copy moves every byte and no other", "[base][small-object]")
{
    []<std::size_t... I>(std::index_sequence<I...>) { (copiesExactly<I + 1>(), ...); }(std::make_index_sequence<48> {});
}
