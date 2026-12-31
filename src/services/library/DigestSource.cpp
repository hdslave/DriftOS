#include "services/library/DigestSource.h"

#include "services/library/Decoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace services::library
{
namespace
{
// A reader that jumps ahead either looks at something behind the audio, a few bytes, and comes back, or goes on from there.
constexpr std::int64_t kGoesOn = 16 * 1024;
constexpr std::int64_t kMostSkipped = 16 << 20; // read for the id in one go; more than that waits for the end
constexpr std::size_t kPiece = 256 * 1024;
} // namespace

void DigestSource::take(std::int64_t offset, const void* bytes, std::size_t n) noexcept
{
    const auto end = offset + static_cast<std::int64_t>(n);
    if (offset > at_ || end <= at_)
        return;
    sha_.update(std::span(static_cast<const std::byte*>(bytes), n).subspan(static_cast<std::size_t>(at_ - offset)));
    at_ = end;
}

std::size_t DigestSource::read(std::int64_t offset, void* dst, std::size_t n) noexcept
{
    if (offset != next_)
        inRow_ = 0;
    const bool goesOn = inRow_ + static_cast<std::int64_t>(n) >= kGoesOn;
    if (goesOn && offset > at_ && offset - at_ <= kMostSkipped && offset < size())
    {
        std::array<std::byte, 4096> skipped;
        while (at_ < offset)
        {
            const auto want = std::min(skipped.size(), static_cast<std::size_t>(offset - at_));
            const auto got = in_.read(at_, skipped.data(), want);
            if (got == 0)
                break;
            take(at_, skipped.data(), got);
        }
    }
    const auto got = in_.read(offset, dst, n);
    take(offset, dst, got);
    next_ = offset + static_cast<std::int64_t>(got);
    inRow_ += static_cast<std::int64_t>(got);
    return got;
}

base::Result<std::string> DigestSource::contentId(const std::atomic<bool>* cancel)
{
    std::vector<std::byte> rest;
    if (at_ < size())
        rest.resize(static_cast<std::size_t>(std::min<std::int64_t>(static_cast<std::int64_t>(kPiece), size() - at_)));
    while (at_ < size())
    {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed))
            return base::Error {Decoder::kCancelled};
        if (read(at_, rest.data(), rest.size()) == 0)
            break;
    }
    if (at_ < size() || broken())
        return base::Error {kCannotRead, "it ended early"};
    auto whole = sha_; // finish() starts the next one
    return "sha256:" + base::Sha256::hex(whole.finish());
}
} // namespace services::library
