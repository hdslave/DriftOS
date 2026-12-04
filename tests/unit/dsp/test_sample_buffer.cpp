// dsp::SampleBuffer (dsp/SampleBuffer.h): one aligned allocation, zero padding on both sides, mono aliasing, the
// reference count and the zero-release counter its owner's collector polls; the int16 storage and its reader API.
#include "dsp/SampleBuffer.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace
{
using Ptr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;
using dsp::SampleFormat;

std::uint32_t bitsOf(float f)
{
    std::uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}
} // namespace

TEST_CASE("sample buffer: channels are 16-byte aligned and padded with zeros", "[dsp][sample]")
{
    for (const auto format : {SampleFormat::Float32, SampleFormat::Int16})
        for (const int channels : {1, 2})
            for (const std::int64_t frames :
                 {std::int64_t {0}, std::int64_t {1}, std::int64_t {3}, std::int64_t {1000}})
            {
                INFO(channels << " channel(s), " << frames << " frames, int16 " << (format == SampleFormat::Int16));
                Ptr b(dsp::allocateSampleBuffer(frames, channels, 44100.0, format));
                REQUIRE(b);
                CHECK(b->frames == frames);
                CHECK(b->channels == channels);
                CHECK(b->format == format);
                CHECK(b->sampleRate == 44100.0);
                CHECK(b->refs.load() == 0);
                CHECK(dsp::sampleBufferBytes(b.get()) == dsp::sampleBufferBytesFor(frames, channels, format));
                for (int c = 0; c < channels; ++c)
                {
                    CHECK(reinterpret_cast<std::uintptr_t>(b->data[c]) % 16 == 0);
                    if (format == SampleFormat::Float32)
                    {
                        float* w = dsp::writableChannel(b.get(), c);
                        REQUIRE(w == b->floats(c));
                        CHECK(dsp::writableInt16(b.get(), c) == nullptr);
                        CHECK(b->int16s(c) == nullptr);
                        for (std::int64_t i = 0; i < frames; ++i)
                            w[i] = 1.0f;
                    }
                    else
                    {
                        std::int16_t* w = dsp::writableInt16(b.get(), c);
                        REQUIRE(w == b->int16s(c));
                        CHECK(dsp::writableChannel(b.get(), c) == nullptr);
                        CHECK(b->floats(c) == nullptr);
                        for (std::int64_t i = 0; i < frames; ++i)
                            w[i] = 32767;
                    }
                    for (int i = 1; i <= dsp::SampleBuffer::pad; ++i)
                    {
                        CHECK(dsp::sampleAt(*b, c, -i) == 0.0f);
                        CHECK(dsp::sampleAt(*b, c, frames + i - 1) == 0.0f);
                    }
                }
                if (channels == 1)
                    CHECK(b->data[1] == b->data[0]); // a stereo reader needs no branch
                CHECK(dsp::writableChannel(b.get(), channels) == nullptr);
                CHECK(dsp::writableInt16(b.get(), channels) == nullptr);
            }
}

TEST_CASE("sample buffer: int16 storage holds half the bytes of float", "[dsp][sample][int16]")
{
    for (const int channels : {1, 2})
    {
        const auto f = dsp::sampleBufferBytesFor(44100 * 60, channels, SampleFormat::Float32);
        const auto s = dsp::sampleBufferBytesFor(44100 * 60, channels, SampleFormat::Int16);
        CHECK(f == dsp::sampleBufferBytesFor(44100 * 60, channels)); // float is the default
        CHECK(s < f / 2 + 256);                                    // the header and the padding are shared
        CHECK(s > f / 2 - 256);
    }
    CHECK(dsp::bytesPerSample(SampleFormat::Int16) == 2);
    CHECK(dsp::bytesPerSample(SampleFormat::Float32) == 4);
}

TEST_CASE("sample buffer: an int16 frame reads as the exact float v / 32768", "[dsp][sample][int16]")
{
    // Every int16 value: the reader gives the float a 16-bit decode gives (v · 2^-15), and packInt16 takes it back.
    Ptr b(dsp::allocateSampleBuffer(65536, 1, 44100.0, SampleFormat::Int16));
    REQUIRE(b);
    std::int16_t* w = dsp::writableInt16(b.get(), 0);
    std::vector<float> expect(65536);
    for (int v = -32768; v <= 32767; ++v)
    {
        w[v + 32768] = static_cast<std::int16_t>(v);
        expect[static_cast<std::size_t>(v + 32768)] = static_cast<float>(v) * (1.0f / 32768.0f);
    }
    std::vector<float> got(65536);
    dsp::readFrames(*b, 0, 0, 65536, got.data());
    int mismatches = 0;
    for (std::size_t i = 0; i < got.size(); ++i)
        mismatches += bitsOf(got[i]) != bitsOf(expect[i]) ||
                      bitsOf(dsp::sampleAt(*b, 0, static_cast<std::int64_t>(i))) != bitsOf(expect[i]);
    CHECK(mismatches == 0);
    std::vector<std::int16_t> back(65536);
    CHECK(dsp::packInt16(expect.data(), back.data(), 65536));
    CHECK(std::memcmp(back.data(), w, back.size() * sizeof(std::int16_t)) == 0);
}

TEST_CASE("sample buffer: packInt16 refuses what int16 cannot hold bit for bit", "[dsp][sample][int16]")
{
    std::int16_t out[1];
    const float bad[] = {0.5f / 32768.0f, 1.0f, -1.0000001f, -0.0f, 1e-9f, std::numeric_limits<float>::quiet_NaN(),
                         std::numeric_limits<float>::infinity(), 0.3f};
    for (const float x : bad)
    {
        INFO(x);
        CHECK_FALSE(dsp::packInt16(&x, out, 1));
    }
    const float good[] = {0.0f, -1.0f, 32767.0f / 32768.0f, 3.0f / 32768.0f, -0.5f};
    for (const float x : good)
    {
        INFO(x);
        REQUIRE(dsp::packInt16(&x, out, 1));
        CHECK(bitsOf(dsp::toFloat(out[0])) == bitsOf(x));
    }
}

TEST_CASE("sample buffer: readFrames gives any window, silent outside the sample", "[dsp][sample][int16]")
{
    for (const auto format : {SampleFormat::Float32, SampleFormat::Int16})
    {
        Ptr b(dsp::allocateSampleBuffer(10, 2, 44100.0, format));
        REQUIRE(b);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 10; ++i)
            {
                const auto v = static_cast<std::int16_t>((i + 1) * (c == 0 ? 1000 : -1000));
                if (format == SampleFormat::Int16)
                    dsp::writableInt16(b.get(), c)[i] = v;
                else
                    dsp::writableChannel(b.get(), c)[i] = dsp::toFloat(v);
            }
        for (const std::int64_t start : {std::int64_t {-100}, std::int64_t {-3}, std::int64_t {0}, std::int64_t {4},
                                         std::int64_t {8}, std::int64_t {10}, std::int64_t {50}})
            for (const int count : {1, 5, 13, 200})
                for (int c = 0; c < 2; ++c)
                {
                    INFO("start " << start << " count " << count << " channel " << c);
                    std::vector<float> out(static_cast<std::size_t>(count), 9.0f);
                    dsp::readFrames(*b, c, start, count, out.data());
                    for (int k = 0; k < count; ++k)
                    {
                        const std::int64_t i = start + k;
                        const float want = i < 0 || i >= 10 ? 0.0f
                                                            : dsp::toFloat(static_cast<std::int16_t>(
                                                                  (i + 1) * (c == 0 ? 1000 : -1000)));
                        CHECK(out[static_cast<std::size_t>(k)] == want);
                    }
                }
        // visitChannels hands the typed channels to one generic loop.
        const float sum = dsp::visitChannels(*b, [&](const auto* l, const auto* r) {
            float s = 0.0f;
            for (int i = 0; i < 10; ++i)
                s += dsp::toFloat(l[i]) + dsp::toFloat(r[i]);
            return s;
        });
        CHECK(sum == 0.0f);
    }
}

TEST_CASE("sample buffer: impossible sizes are refused", "[dsp][sample]")
{
    CHECK(dsp::allocateSampleBuffer(-1, 1, 44100.0) == nullptr);
    CHECK(dsp::allocateSampleBuffer(10, 0, 44100.0) == nullptr);
    CHECK(dsp::allocateSampleBuffer(10, 3, 44100.0) == nullptr);
    CHECK(dsp::sampleBufferBytesFor(INT64_MAX, 2) == 0);
    CHECK(dsp::sampleBufferBytesFor(INT64_MAX, 2, SampleFormat::Int16) == 0);
    dsp::freeSampleBuffer(nullptr); // ignored
}

TEST_CASE("sample buffer: retain / release count, a release to zero bumps the collector counter", "[dsp][sample]")
{
    Ptr b(dsp::allocateSampleBuffer(16, 2, 48000.0));
    REQUIRE(b);
    const auto zeros = dsp::zeroReleaseCount();
    dsp::retain(b.get());
    dsp::retain(b.get());
    CHECK(b->refs.load() == 2);
    dsp::release(b.get());
    CHECK(dsp::zeroReleaseCount() == zeros);
    dsp::release(b.get());
    CHECK(b->refs.load() == 0);
    CHECK(dsp::zeroReleaseCount() == zeros + 1);
    dsp::retain(nullptr); // ignored
    dsp::release(nullptr);
}
