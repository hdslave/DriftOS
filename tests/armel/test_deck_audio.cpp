// The real DJS-1000 adapter on ALSA null streams. Inject two MAIN underruns with a missing LINE IN
// between them, then a stuck zero write. Check that MAIN paces the pair and PHONES keeps its own gain.
#include "platform/imx6/audio/DeckDjsAudio.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace
{
constexpr int kPeriod = 64;
platform::imx6::DjsAudioState state;
snd_pcm_t* mainPcm = nullptr;
int mainOpens = 0, phonesOpens = 0, lineOpens = 0;
int periods = 0, lastMain = 0, lastPhones = 0, zeroWrites = 0;
int recoveredFrames = 0;
bool before = false, repeated = false, restored = false;
bool badOutput = false, liveDuringOpen = false;

struct Probe final : hal::AudioCallback
{
    void prepare(const hal::AudioFormat&) override {}
    void process(const hal::AudioIO& io) noexcept override
    {
        ++periods;
        for (auto* samples : io.outputs)
            std::fill_n(samples, io.frames, 0.125f);
        const bool signal = io.inputs[0][kPeriod - 1] > 0.1f && io.inputs[1][kPeriod - 1] > 0.1f;
        if (periods == 3)
            before = signal;
        if (periods >= 4 && periods <= 6)
            for (const auto* channel : io.inputs)
                repeated |= std::any_of(channel, channel + io.frames, [](float v) { return v != 0.0f; });
        if (periods == 8)
            restored = signal;
    }
};
} // namespace

extern "C"
{
int __real_snd_pcm_open(snd_pcm_t**, const char*, snd_pcm_stream_t, int);
int __wrap_snd_pcm_open(snd_pcm_t** pcm, const char* name, snd_pcm_stream_t stream, int mode)
{
    const bool main = std::strcmp(name, "main") == 0;
    if (main)
    {
        liveDuringOpen |= state.live.load();
        if (++mainOpens == 2)
            return -EBUSY;
    }
    else if (stream == SND_PCM_STREAM_CAPTURE)
    {
        if (++lineOpens == 2)
            return -ENODEV;
    }
    else
        ++phonesOpens;
    const int result = __real_snd_pcm_open(pcm, "null", stream, mode);
    if (main && result == 0)
        mainPcm = *pcm;
    return result;
}

snd_pcm_sframes_t __real_snd_pcm_writei(snd_pcm_t*, const void*, snd_pcm_uframes_t);
snd_pcm_sframes_t __wrap_snd_pcm_writei(snd_pcm_t* pcm, const void* samples, snd_pcm_uframes_t frames)
{
    // The old device accepted half a period before it failed. Its replacement has an empty queue.
    if (pcm == mainPcm && periods == 3 && mainOpens == 1 && frames == kPeriod)
        return __real_snd_pcm_writei(pcm, samples, kPeriod / 2);
    if (pcm == mainPcm && ((periods == 3 && mainOpens == 1) || (periods == 6 && mainOpens == 3)))
        return -EPIPE;
    if (pcm == mainPcm && periods == 9 && mainOpens == 4)
    {
        ++zeroWrites;
        return 0;
    }
    const auto sample = *static_cast<const std::int32_t*>(samples);
    if (sample && periods <= 10) // skip silence prefill
    {
        if (pcm == mainPcm)
        {
            if (periods == 3 && mainOpens == 3)
                recoveredFrames += static_cast<int>(frames);
            badOutput |= sample != (1 << 20);
            lastMain = periods;
        }
        else
        {
            badOutput |= sample != (1 << 18) || lastMain != periods;
            lastPhones = periods;
        }
    }
    return __real_snd_pcm_writei(pcm, samples, frames);
}

snd_pcm_sframes_t __wrap_snd_pcm_avail_update(snd_pcm_t*) { return kPeriod; }
snd_pcm_sframes_t __wrap_snd_pcm_readi(snd_pcm_t*, void* samples, snd_pcm_uframes_t frames)
{
    std::fill_n(static_cast<std::int32_t*>(samples), 2 * frames, 1 << 21);
    return static_cast<snd_pcm_sframes_t>(frames);
}
}

int main()
{
    Probe callback;
    hal::AudioRequest request;
    request.periodFrames = kPeriod;
    request.periods = 2;
    auto device = platform::imx6::openDeckDjsAudio({}, request, {"main", "phones", "line", 1, 1, state}, {});
    if (! device || device.value()->format().inputChannels != 2 || device.value()->format().outputChannels != 4 ||
        ! device.value()->start(callback))
        return 1;
    for (int i = 0; i < 2000 && device.value()->stats().periods < 10 && ! device.value()->lost(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    device.value()->stop();
    const auto stats = device.value()->stats();
    std::printf("DJS: MAIN opens %d, PHONES %d, LINE IN %d, before %d, stale %d, restored %d, xruns %llu\n",
                mainOpens, phonesOpens, lineOpens, before, repeated, restored, static_cast<unsigned long long>(stats.xruns));
    std::printf("Zero writes %d, last MAIN/PHONES %d/%d, bad output %d, live during open %d\n",
                zeroWrites, lastMain, lastPhones, badOutput, liveDuringOpen);
    std::printf("MAIN frames on replacement after short write %d/%d\n", recoveredFrames, kPeriod);
    return !(before && ! repeated && restored && mainOpens == 5 && phonesOpens == 4 && lineOpens == 4 &&
             recoveredFrames == kPeriod &&
             zeroWrites == 3 && ! badOutput && lastPhones == 10 && ! liveDuringOpen &&
             stats.xruns == 2 && stats.periods >= 10 && ! device.value()->lost() && ! state.live.load());
}
