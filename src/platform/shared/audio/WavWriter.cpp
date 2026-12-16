#include "platform/shared/audio/WavWriter.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>

namespace platform::shared
{
namespace
{
void put16(unsigned char* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<unsigned char>(v & 0xFF);
    p[1] = static_cast<unsigned char>((v >> 8) & 0xFF);
}
void put32(unsigned char* p, std::uint32_t v) noexcept
{
    for (int i = 0; i < 4; ++i)
        p[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xFF);
}
} // namespace

WavWriter::~WavWriter() { (void) close(); }

int WavWriter::bytesPerFrame() const noexcept
{
    return channels_ * (format_ == WavSampleFormat::Pcm16 ? 2 : format_ == WavSampleFormat::Pcm24 ? 3 : 4);
}

bool WavWriter::writeHeader(std::uint32_t dataBytes)
{
    // Float data needs WAVE_FORMAT_IEEE_FLOAT (3) and an 18-byte fmt chunk with cbSize = 0 (plus a fact chunk is
    // optional and omitted; every reader we use accepts it).
    const bool isFloat = format_ == WavSampleFormat::Float32;
    const std::uint32_t fmtSize = isFloat ? 18 : 16;
    unsigned char h[46] {};
    std::memcpy(h, "RIFF", 4);
    put32(h + 4, 4 + (8 + fmtSize) + 8 + dataBytes + (dataBytes & 1u));
    std::memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, fmtSize);
    put16(h + 20, isFloat ? 3 : 1);
    put16(h + 22, static_cast<std::uint32_t>(channels_));
    put32(h + 24, static_cast<std::uint32_t>(rate_));
    put32(h + 28, static_cast<std::uint32_t>(rate_ * bytesPerFrame()));
    put16(h + 32, static_cast<std::uint32_t>(bytesPerFrame()));
    put16(h + 34, static_cast<std::uint32_t>(bytesPerFrame() / channels_) * 8u);
    std::size_t n = 36;
    if (isFloat)
        n += 2; // cbSize = 0
    std::memcpy(h + n, "data", 4);
    put32(h + n + 4, dataBytes);
    n += 8;
    return std::fwrite(h, 1, n, file_) == n;
}

base::Result<void> WavWriter::open(const std::string& path, int rate, int channels, WavSampleFormat format)
{
    (void) close();
    if (rate <= 0 || channels <= 0 || channels > UINT16_MAX / 4 ||
        rate > std::numeric_limits<int>::max() / (channels * 4))
        return base::Result<void>::failure("Invalid WAV format");
    file_ = std::fopen(path.c_str(), "wb");
    if (file_ == nullptr)
        return base::Result<void>::failure("Cannot create the audio file", path + ": " + std::strerror(errno));
    path_ = path;
    rate_ = rate;
    channels_ = channels;
    format_ = format;
    dataBytes_ = 0;
    failed_ = false;
    if (! writeHeader(0xFFFFFFFFu - 64)) // "unknown length" until close() patches it
    {
        std::fclose(file_);
        file_ = nullptr;
        return base::Result<void>::failure("Cannot write the audio file", path);
    }
    return {};
}

bool WavWriter::write(std::span<const std::int16_t> samples)
{
    return writeNative(std::as_bytes(samples), WavSampleFormat::Pcm16);
}

bool WavWriter::write(std::span<const std::int32_t> samples)
{
    return writeNative(std::as_bytes(samples), WavSampleFormat::Pcm32);
}

bool WavWriter::writeNative(std::span<const std::byte> data, WavSampleFormat required)
{
    if (file_ == nullptr || format_ != required || failed_)
        return false;
    // All supported hosts are little-endian, as is PCM in RIFF/WAVE.
    const auto n = std::fwrite(data.data(), 1, data.size(), file_);
    dataBytes_ += n;
    failed_ = n != data.size();
    return ! failed_;
}

std::int32_t wavPcmCode(float sample, std::uint32_t scale) noexcept
{
    const double x = std::isfinite(sample) ? std::clamp(static_cast<double>(sample), -1.0, 1.0) : 0.0;
    return static_cast<std::int32_t>(std::min(std::round(x * scale), static_cast<double>(scale - 1)));
}

bool WavWriter::write(std::span<const float> samples)
{
    if (file_ == nullptr || failed_)
        return false;
    if (format_ != WavSampleFormat::Float32)
    {
        const int bytes = bytesPerFrame() / channels_;
        const auto scale = 1u << (8 * bytes - 1);
        std::array<unsigned char, 4 * 512> packed;
        while (! samples.empty())
        {
            const auto block = samples.first(std::min<std::size_t>(samples.size(), 512));
            auto* out = packed.data();
            for (float sample : block)
            {
                const auto value = static_cast<std::uint32_t>(wavPcmCode(sample, scale));
                for (int i = 0; i < bytes; ++i)
                    *out++ = static_cast<unsigned char>(value >> (8 * i));
            }
            const auto n = std::fwrite(packed.data(), static_cast<std::size_t>(bytes), block.size(), file_);
            dataBytes_ += n * static_cast<std::size_t>(bytes);
            if (n != block.size())
            {
                failed_ = true;
                return false;
            }
            samples = samples.subspan(n);
        }
        return true;
    }
    return writeNative(std::as_bytes(samples), WavSampleFormat::Float32);
}

base::Result<void> WavWriter::close()
{
    if (file_ == nullptr)
        return {};
    bool ok = ! failed_;
    if ((dataBytes_ & 1u) != 0)
        ok = std::fputc(0, file_) != EOF && ok;
    if (std::fseek(file_, 0, SEEK_SET) == 0) // not on a FIFO
        ok = writeHeader(static_cast<std::uint32_t>(dataBytes_ > 0xFFFFFFF0u ? 0xFFFFFFF0u : dataBytes_)) && ok;
    ok = std::fclose(file_) == 0 && ok;
    file_ = nullptr;
    if (! ok)
        return base::Result<void>::failure("Writing the audio file failed", path_);
    return {};
}
} // namespace platform::shared
