// Takes a file's content id ("sha256:<hex>", as contentIdOfFile gives it) from the bytes that somebody else reads anyway,
// so that a file which is loaded and needs an id is read once. The id counts the file's bytes in their order. What a
// reader leaves out before the audio (a cover picture) is read for it when the audio begins, and what it never comes to
// is read at the end.
#pragma once

#include "base/Result.h"
#include "base/Sha256.h"
#include "services/library/AudioFile.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace services::library
{
// One thread at a time, unlike other sources. `in` must outlive it.
class DigestSource final : public ByteSource
{
public:
    explicit DigestSource(ByteSource& in) noexcept : in_(in) {}

    std::int64_t size() const noexcept override { return in_.size(); }
    std::size_t read(std::int64_t offset, void* dst, std::size_t n) noexcept override;
    bool broken() const noexcept override { return in_.broken(); }

    // The whole file's. Reads what is still missing of it. An error when the file cannot be read to its end.
    base::Result<std::string> contentId(const std::atomic<bool>* cancel = nullptr);

private:
    void take(std::int64_t offset, const void* bytes, std::size_t n) noexcept;

    ByteSource& in_;
    base::Sha256 sha_;
    std::int64_t at_ = 0;               // counted up to here
    std::int64_t next_ = 0, inRow_ = 0; // where the last read ended, and how much was read in a row up to there
};
} // namespace services::library
