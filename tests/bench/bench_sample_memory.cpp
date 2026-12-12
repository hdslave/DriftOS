// 16-bit sample memory (dsp/SampleBuffer.h): the cost of reading a sample held as int16 instead of float, and the
// memory it saves. The same 16-bit stereo audio is played from a float buffer (how every sample was held before) and
// from an int16 buffer (how an 8- or 16-bit source at the engine rate is held now); the outputs are bit-identical
// (tests/unit/engine/test_voice_int16.cpp), only the time differs. Budgets in A9 cycles per 64-frame block (a voice
// ≤ 6 k, bench_engine's 16 voices ≤ 111 k); a host or qemu-arm run ranks the pairs, the unit measures them.
//
//   voice_{float,int16}_copy         one stereo voice, unpitched forward (the copy path), looping
//   voice_{float,int16,int24}_hermite  +3 semitones, Hermite (the default interpolator)
//   voice_{float,int16}_sinc         +3 semitones, the 16-tap sinc (render mode)
//   voice_{float,int16}_reverse      −7 semitones, reverse loop, Hermite
//   voice_{float,int16}_hermite_16x  +48 semitones (the pitch limit: an int16 voice converts its window in passes)
//   engine_16_voices_{float,int16}   bench_engine's engine_16_voices (16 looping tracks, RESAMPLE +3 st) per storage
//   decode_wav16_1s_{float,int16}    decoding 1 s of 16-bit stereo 44.1 kHz into each storage
// The memory each storage holds for one minute of stereo is printed first (MEMORY lines).
#include "bench/harness/Bench.h"
#include "unit/services/LibraryTestAudio.h"

#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/voice/TrackVoice.h"
#include "services/library/Decoder.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

using engine::Engine;
using params::ParamId;

namespace
{
constexpr int N = engine::kBlockFrames;
constexpr double kRate = 44100.0;
using Ptr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

// One second of 16-bit stereo audio (a sine under noise) in the requested storage.
Ptr sixteenBit(dsp::SampleFormat format, int frames = 44100)
{
    Ptr b(dsp::allocateSampleBuffer(frames, 2, kRate, format));
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> noise(-2000, 2000);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < frames; ++i)
        {
            const auto v = static_cast<std::int16_t>(9000.0 * std::sin(0.031 * i + c) + noise(rng));
            if (format == dsp::SampleFormat::Int16)
                dsp::writableInt16(b.get(), c)[i] = v;
            else if (format == dsp::SampleFormat::Int24)
                dsp::writableInt24(b.get(), c)[i] = {{0, static_cast<std::uint8_t>(v),
                                                      static_cast<std::uint8_t>(v >> 8)}};
            else
                dsp::writableChannel(b.get(), c)[i] = dsp::toFloat(v);
        }
    return b;
}

void voiceBench(bench::State& state, dsp::SampleFormat format, engine::voice::InterpolatorKind kind, float cents,
                bool reverse)
{
    const Ptr buf = sixteenBit(format);
    engine::voice::TrackVoice v;
    v.prepare(kRate, N);
    v.setSample(buf.get());
    v.setQuality(kind);
    engine::voice::PlaybackParams p;
    p.region = {0, 0, engine::voice::kWholeSample, true, reverse};
    p.pitchCents = cents;
    v.start(p, 0.0f, 0, 1.0f);
    alignas(16) std::array<float, N> l {}, r {}, tl {}, tr {};
    state.run([&] {
        v.render(l.data(), r.data(), tl.data(), tr.data());
        bench::doNotOptimize(l[5] + r[60]);
    });
    v.setSample(nullptr);
}

constexpr auto F32 = dsp::SampleFormat::Float32;
constexpr auto I16 = dsp::SampleFormat::Int16;
using engine::voice::InterpolatorKind;

// bench_engine's Io and voices(), for the 16-voice pair.
struct Io
{
    std::vector<float> inL = std::vector<float>(N), inR = std::vector<float>(N);
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(Engine::kOutputs, std::vector<float>(N));
    std::array<float*, Engine::kOutputs> out {};
    std::array<const float*, 2> in {};
    engine::AudioIO io {};
    Io()
    {
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        in = {inL.data(), inR.data()};
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = N;
    }
};

base::Scope trackScope(int t) { return base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {t}); }

void engineBench(bench::State& state, dsp::SampleFormat format)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    Io io;
    Ptr buf = sixteenBit(format);
    auto b = std::make_unique<engine::bridge::EngineBridge>(*e);
    for (int t = 0; t < base::kTracks; ++t)
    {
        b->installSample(0, t, buf.get());
        b->setParam(ParamId::PlaybackLoop, trackScope(t), 1.0f);
        b->setParam(ParamId::PlaybackPitch, trackScope(t), 3.0f);
        b->setParam(ParamId::PlaybackStretch, trackScope(t), 1.0f);
    }
    b->transport(engine::TransportCmd::Play);
    e->process(io.io);
    for (int t = 0; t < base::kTracks; ++t)
    {
        engine::notes::LiveNote n;
        n.pad = static_cast<std::int8_t>(t);
        n.track = static_cast<std::uint8_t>(t);
        n.velocity = 100;
        b->postNote(n);
    }
    for (int i = 0; i < 64; ++i)
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
    b.reset();
    e.reset(); // the engine drops its references before the buffer goes
}

std::vector<unsigned char> wav16Stereo1s()
{
    libtest::Spec s;
    s.channels = 2;
    s.rate = kRate;
    std::vector<std::vector<float>> src;
    for (int c = 0; c < 2; ++c)
        src.push_back(libtest::noise(44100, static_cast<std::uint32_t>(c + 1), 0.7));
    return libtest::encode(s, src);
}

void decodeBench(bench::State& state, bool keepFloat)
{
    const auto bytes = wav16Stereo1s();
    state.run([&] {
        services::library::MemorySource in(bytes.data(), bytes.size());
        services::library::DecodeReport report;
        auto r = services::library::Decoder::decode(in, kRate, report, {.keepFloat = keepFloat});
        bench::doNotOptimize(r.ok() ? dsp::sampleAt(*r.value().buffer, 0, 1) : 0.0f);
    });
}

// The memory lines, printed once when the executable starts.
const int memoryLines = [] {
    const std::int64_t minute = 44100 * 60;
    for (const int channels : {1, 2})
    {
        const auto f = dsp::sampleBufferBytesFor(minute, channels, F32);
        const auto s = dsp::sampleBufferBytesFor(minute, channels, I16);
        std::printf("MEMORY 1 min %s 16-bit at 44.1 kHz: float %zu bytes, int16 %zu bytes (%.1f %% saved)\n",
                    channels == 1 ? "mono" : "stereo", f, s,
                    100.0 * (1.0 - static_cast<double>(s) / static_cast<double>(f)));
    }
    return 0;
}();
} // namespace

BENCH(voice_float_copy, 6000) { voiceBench(state, F32, InterpolatorKind::Hermite4, 0.0f, false); }
BENCH(voice_int16_copy, 6000) { voiceBench(state, I16, InterpolatorKind::Hermite4, 0.0f, false); }
BENCH(voice_float_hermite, 6000) { voiceBench(state, F32, InterpolatorKind::Hermite4, 300.0f, false); }
BENCH(voice_int16_hermite, 6000) { voiceBench(state, I16, InterpolatorKind::Hermite4, 300.0f, false); }
BENCH(voice_int24_hermite, 6000)
{
    voiceBench(state, dsp::SampleFormat::Int24, InterpolatorKind::Hermite4, 300.0f, false);
}
BENCH(voice_float_sinc, 12000) { voiceBench(state, F32, InterpolatorKind::Sinc16, 300.0f, false); }
BENCH(voice_int16_sinc, 12000) { voiceBench(state, I16, InterpolatorKind::Sinc16, 300.0f, false); }
BENCH(voice_float_reverse, 6000) { voiceBench(state, F32, InterpolatorKind::Hermite4, -700.0f, true); }
BENCH(voice_int16_reverse, 6000) { voiceBench(state, I16, InterpolatorKind::Hermite4, -700.0f, true); }
BENCH(voice_float_hermite_16x, 12000) { voiceBench(state, F32, InterpolatorKind::Hermite4, 4800.0f, false); }
BENCH(voice_int16_hermite_16x, 12000) { voiceBench(state, I16, InterpolatorKind::Hermite4, 4800.0f, false); }
BENCH(engine_16_voices_float, 111000) { engineBench(state, F32); }
BENCH(engine_16_voices_int16, 111000) { engineBench(state, I16); }
BENCH(decode_wav16_1s_float, 10'000'000) { decodeBench(state, true); }
BENCH(decode_wav16_1s_int16, 10'000'000) { decodeBench(state, false); }
