// SHA-256 against the FIPS 180-4 / NIST CAVP vectors, block boundaries and incremental updates.
#include "base/Sha256.h"

#include <catch_amalgamated.hpp>

#include <string_view>
#include <vector>

namespace
{
std::span<const std::byte> bytes(std::string_view s) { return std::as_bytes(std::span(s.data(), s.size())); }
std::string hexOf(std::string_view s) { return base::Sha256::hex(base::Sha256::of(bytes(s))); }
} // namespace

TEST_CASE("sha256: the standard vectors", "[base]")
{
    CHECK(hexOf("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hexOf("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hexOf("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(hexOf("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrst"
                "nopqrstu") == "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
    const std::string million(1'000'000, 'a');
    CHECK(hexOf(million) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    CHECK(base::Sha256::contentId(bytes("abc")).starts_with("sha256:ba7816bf"));
}

TEST_CASE("sha256: any split into updates gives the one-shot digest", "[base]")
{
    std::vector<std::byte> data(300);
    for (std::size_t k = 0; k < data.size(); ++k)
        data[k] = static_cast<std::byte>(k * 31 + 7);
    for (std::size_t len : {55u, 56u, 63u, 64u, 65u, 119u, 128u, 300u})
    {
        const auto whole = base::Sha256::of(std::span(data).first(len));
        for (std::size_t cut : {0u, 1u, 13u, 63u, 64u})
        {
            if (cut > len)
                continue;
            base::Sha256 s;
            s.update(std::span(data).first(cut));
            s.update(std::span(data).subspan(cut, len - cut));
            INFO(len << " / " << cut);
            CHECK(s.finish() == whole);
        }
    }
}

TEST_CASE("sha256: thousands of different blocks, each hash the next one's input", "[base]")
{
    // The digest was worked out with another implementation (Python's hashlib).
    std::vector<std::byte> data(64 * 40);
    for (std::size_t k = 0; k < data.size(); ++k)
        data[k] = static_cast<std::byte>((k * k + 3 * k + 5) >> 2);
    for (int round = 0; round < 500; ++round)
    {
        const auto d = base::Sha256::of(data);
        for (std::size_t k = 0; k < d.size(); ++k)
            data[(static_cast<std::size_t>(round) * 37 + k) % data.size()] ^= static_cast<std::byte>(d[k]);
    }
    CHECK(base::Sha256::hex(base::Sha256::of(data)) ==
          "9237f37d0214926a15b2899c1d9eb733862e7af915a1ad2683fce62c1f1a0005");
}
