#include "base/Sha256.h"

#include <algorithm>
#include <cstring>

namespace base
{
namespace
{
constexpr std::array<std::uint32_t, 64> kK {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

constexpr std::size_t kBlockWords = 16; // lint-ok: SHA-256's 512-bit block
constexpr std::uint32_t rotr(std::uint32_t x, int n) noexcept { return (x >> n) | (x << (32 - n)); }
} // namespace

void Sha256::reset() noexcept
{
    h_ = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    used_ = 0;
    total_ = 0;
}

// A long sample's id is taken while the sample loads, so this decides how long that takes on the unit. The schedule is
// made in a loop of its own, and in the rounds the variables change their names instead of their places: both leave the
// Cortex-A9's few registers to the work (a third fewer instructions than the plain form).
void Sha256::block(const std::uint8_t* p) noexcept
{
    std::array<std::uint32_t, 64> w, kw; // the schedule, and the same with the constants added
    for (std::size_t i = 0; i < kBlockWords; ++i)
    {
        w[i] = (std::uint32_t {p[4 * i]} << 24) | (std::uint32_t {p[4 * i + 1]} << 16) | // lint-ok: big-endian bytes
               (std::uint32_t {p[4 * i + 2]} << 8) | std::uint32_t {p[4 * i + 3]};
        kw[i] = w[i] + kK[i];
    }
    auto before = w[14], last = w[15];
    for (std::size_t i = kBlockWords; i < 64; ++i)
    {
        const auto x = w[i - 15];
        const auto s0 = rotr(rotr(x, 11) ^ x, 7) ^ (x >> 3);                 // rotr 7 ^ rotr 18 ^ shift 3
        const auto s1 = rotr(rotr(before, 2) ^ before, 17) ^ (before >> 10); // rotr 17 ^ rotr 19 ^ shift 10
        const auto next = w[i - kBlockWords] + s0 + w[i - 7] + s1;
        w[i] = next;
        kw[i] = next + kK[i];
        before = last;
        last = next;
    }
    auto [a, b, c, d, e, f, g, h] = h_;
    auto bc = b ^ c; // the round before has it: maj(a, b, c) = ((b ^ c) & (a ^ b)) ^ b
    const auto round = [&bc](std::uint32_t a_, std::uint32_t b_, std::uint32_t& d_, std::uint32_t e_, std::uint32_t f_,
                             std::uint32_t g_, std::uint32_t& h_in, std::uint32_t word) {
        h_in += word;
        h_in += ((f_ ^ g_) & e_) ^ g_;                    // ch
        h_in += rotr(rotr(rotr(e_, 14) ^ e_, 5) ^ e_, 6); // rotr 6 ^ rotr 11 ^ rotr 25
        const auto ab = a_ ^ b_;
        d_ += h_in;
        h_in += rotr(rotr(rotr(a_, 9) ^ a_, 11) ^ a_, 2); // rotr 2 ^ rotr 13 ^ rotr 22
        h_in += (bc & ab) ^ b_;
        bc = ab;
    };
    for (std::size_t i = 0; i < 64; i += 8)
    {
        round(a, b, d, e, f, g, h, kw[i]);
        round(h, a, c, d, e, f, g, kw[i + 1]);
        round(g, h, b, c, d, e, f, kw[i + 2]);
        round(f, g, a, b, c, d, e, kw[i + 3]);
        round(e, f, h, a, b, c, d, kw[i + 4]);
        round(d, e, g, h, a, b, c, kw[i + 5]);
        round(c, d, f, g, h, a, b, kw[i + 6]);
        round(b, c, e, f, g, h, a, kw[i + 7]);
    }
    const std::array<std::uint32_t, 8> add {a, b, c, d, e, f, g, h};
    for (std::size_t i = 0; i < 8; ++i)
        h_[i] += add[i];
}

void Sha256::update(std::span<const std::byte> bytes) noexcept
{
    total_ += bytes.size();
    const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data());
    std::size_t n = bytes.size();
    if (used_ > 0)
    {
        const auto take = std::min(n, buf_.size() - used_);
        std::memcpy(buf_.data() + used_, p, take);
        used_ += take;
        p += take;
        n -= take;
        if (used_ < buf_.size())
            return;
        block(buf_.data());
        used_ = 0;
    }
    for (; n >= buf_.size(); p += buf_.size(), n -= buf_.size())
        block(p);
    if (n > 0)
        std::memcpy(buf_.data(), p, n);
    used_ = n;
}

Sha256::Digest Sha256::finish() noexcept
{
    const std::uint64_t bits = total_ * 8;
    buf_[used_++] = 0x80;
    if (used_ > 56)
    {
        std::memset(buf_.data() + used_, 0, buf_.size() - used_);
        block(buf_.data());
        used_ = 0;
    }
    std::memset(buf_.data() + used_, 0, 56 - used_);
    for (int k = 0; k < 8; ++k)
        buf_[56 + static_cast<std::size_t>(k)] = static_cast<std::uint8_t>(bits >> (56 - 8 * k));
    block(buf_.data());
    Digest d {};
    for (std::size_t i = 0; i < 8; ++i)
        for (std::size_t k = 0; k < 4; ++k)
            d[4 * i + k] = static_cast<std::uint8_t>(h_[i] >> (24 - 8 * k));
    reset();
    return d;
}

Sha256::Digest Sha256::of(std::span<const std::byte> bytes) noexcept
{
    Sha256 s;
    s.update(bytes);
    return s.finish();
}

std::string Sha256::hex(const Digest& d)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(d.size() * 2);
    for (const auto b : d)
    {
        out += kHex[b >> 4];
        out += kHex[b & 0x0f]; // lint-ok: a hex digit
    }
    return out;
}

std::string Sha256::contentId(std::span<const std::byte> bytes) { return "sha256:" + hex(of(bytes)); }
} // namespace base
