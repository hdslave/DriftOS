// The unit's internal audio device (see CodecGroup.h).
#include "platform/imx6/audio/CodecGroup.h"

#include "base/Log.h"
#include "base/os/Memory.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/Spawn.h"
#include "platform/imx6/audio/AnalogLoop.h"
#include "platform/imx6/io/CodecMap.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace platform::imx6
{
struct CodecGroup::Pcm
{
    snd_pcm_t* pcm = nullptr;
    snd_pcm_uframes_t prefillPeriods = 0, bufferFrames = 0;
    bool fadeIn = true; // capture only
    ~Pcm()
    {
        if (pcm != nullptr)
        {
            snd_pcm_drop(pcm);
            snd_pcm_close(pcm);
        }
    }
};

namespace
{
std::string alsaError(const std::string& pcm, const char* what, int err)
{
    return pcm + ": " + what + ": " + snd_strerror(err);
}

// One stream at 44.1 kHz, `channels` × `format`, the request's period; non-blocking unless `blocking`.
base::Result<std::unique_ptr<CodecGroup::Pcm>> openPcm(const std::string& name, snd_pcm_stream_t stream,
                                                       snd_pcm_format_t format, unsigned channels, unsigned rate,
                                                       snd_pcm_uframes_t period, unsigned periods, bool blocking)
{
    using R = base::Result<std::unique_ptr<CodecGroup::Pcm>>;
    auto p = std::make_unique<CodecGroup::Pcm>();
    if (int e = snd_pcm_open(&p->pcm, name.c_str(), stream, blocking ? 0 : SND_PCM_NONBLOCK); e < 0)
    {
        p->pcm = nullptr;
        return R::failure("The internal audio device is not available", alsaError(name, "open", e));
    }
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_uframes_t buffer = period * periods;
    int e = snd_pcm_hw_params_any(p->pcm, hw);
    if (e >= 0)
        e = snd_pcm_hw_params_set_access(p->pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    if (e >= 0)
        e = snd_pcm_hw_params_set_format(p->pcm, hw, format);
    if (e >= 0)
        e = snd_pcm_hw_params_set_channels(p->pcm, hw, channels);
    if (e >= 0)
        e = snd_pcm_hw_params_set_rate(p->pcm, hw, rate, 0);
    if (e >= 0)
        e = snd_pcm_hw_params_set_period_size(p->pcm, hw, period, 0);
    if (e >= 0)
        e = snd_pcm_hw_params_set_buffer_size_near(p->pcm, hw, &buffer);
    if (e >= 0)
        e = snd_pcm_hw_params(p->pcm, hw);
    if (e < 0)
        return R::failure("The internal audio device refuses the format", alsaError(name, "hw_params", e));
    p->bufferFrames = buffer;
    snd_pcm_sw_params_t* sw = nullptr;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(p->pcm, sw);
    if (stream == SND_PCM_STREAM_PLAYBACK)
    {
        const auto capacity = std::max<snd_pcm_uframes_t>(2, buffer / period);
        p->prefillPeriods = std::min<snd_pcm_uframes_t>(capacity - 1, periods - 1u);
    }
    snd_pcm_sw_params_set_start_threshold(p->pcm, sw, p->prefillPeriods > 0 ? period * p->prefillPeriods : 1);
    snd_pcm_sw_params_set_avail_min(p->pcm, sw, period);
    int swStatus = 0;
    if (blocking && stream == SND_PCM_STREAM_PLAYBACK)
    {
        // Match the stock MAIN stream: keep playback running across underruns and request silence fill.
        snd_pcm_uframes_t boundary = 0;
        swStatus = snd_pcm_sw_params_get_boundary(sw, &boundary);
        if (swStatus >= 0)
            swStatus = snd_pcm_sw_params_set_stop_threshold(p->pcm, sw, boundary);
        if (swStatus >= 0)
            swStatus = snd_pcm_sw_params_set_silence_threshold(p->pcm, sw, 0);
        if (swStatus >= 0)
            swStatus = snd_pcm_sw_params_set_silence_size(p->pcm, sw, boundary);
    }
    if (swStatus >= 0)
        swStatus = snd_pcm_sw_params(p->pcm, sw);
    if (swStatus < 0)
        return R::failure("The internal audio device refuses the start settings", alsaError(name, "sw_params", swStatus));
    return p;
}

const char* const kOutputNames[] = {"MAIN L", "MAIN R",   "OUT 3",         "OUT 4",        "OUT 5", "OUT 6",
                                    "OUT 7",  "OUT 8",    "PHONES L",      "PHONES R",     "FILTER SEND L",
                                    "FILTER SEND R"};
const char* const kInputNames[] = {"LINE IN L", "LINE IN R", "FILTER RETURN L", "FILTER RETURN R"};

// Whether a request for `asked` channels (−1 = all) reaches past the first `upTo`.
bool wants(int asked, int upTo) noexcept { return asked < 0 || asked > upTo; }
} // namespace

CodecGroup::CodecGroup(hal::AudioDeviceInfo info, const CodecOptions& options, const base::threads::ThreadMap& map)
    : info_(std::move(info)), options_(options), map_(map)
{
}

CodecGroup::~CodecGroup() { stop(); }

base::Result<std::unique_ptr<CodecGroup>> CodecGroup::open(hal::AudioDeviceInfo info, const hal::AudioRequest& request,
                                                           const CodecOptions& options,
                                                           const base::threads::ThreadMap& map)
{
    using R = base::Result<std::unique_ptr<CodecGroup>>;
    if (std::abs(request.rate - 44100.0) > 0.5)
        return R::failure("The internal audio device runs at 44.1 kHz only", std::to_string(request.rate));
    std::unique_ptr<CodecGroup> d(new CodecGroup(std::move(info), options, map));
    const auto period = static_cast<snd_pcm_uframes_t>(std::clamp(request.periodFrames, 64, 2048));
    const auto periods = static_cast<unsigned>(std::clamp(request.periods, 2, 8));
    auto main = openPcm(options.mainPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S16_LE, boards::kMainPcmChannels,
                        44100, period, periods, true);
    if (! main)
        return main.error();
    d->main_ = std::move(main.value());
    d->format_ = {44100.0, static_cast<int>(period), static_cast<int>(periods), 0, 2 * io::kTdmPairs,
                  hal::SampleFormat::S16};
    if (! options.phonesPcm.empty() && wants(request.outputChannels, io::kPhonesFirst))
    {
        if (auto p = openPcm(options.phonesPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->phones_ = std::move(p.value());
            d->format_.outputChannels += 2;
        }
        else
            d->note_ += "PHONES unavailable (" + p.error().detail + "); ";
    }
    if (! options.lineInPcm.empty() && wants(request.inputChannels, 0))
    {
        if (auto c = openPcm(options.lineInPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->lineIn_ = std::move(c.value());
            d->format_.inputChannels = 2;
        }
        else
            d->note_ += "LINE IN unavailable (" + c.error().detail + "); ";
    }
    // The filter loop follows PHONES and LINE IN (its channels come after theirs).
    if (! options.loopPcm.empty() && d->phones_ && wants(request.outputChannels, io::kSendFirst))
    {
        if (auto p = openPcm(options.loopPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->send_ = std::move(p.value());
            d->format_.outputChannels += 2;
        }
        else
            d->note_ += "FILTER SEND unavailable (" + p.error().detail + "); ";
    }
    if (! options.loopPcm.empty() && d->lineIn_ && wants(request.inputChannels, 2))
    {
        if (auto c = openPcm(options.loopPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->return_ = std::move(c.value());
            d->format_.inputChannels += 2;
        }
        else
            d->note_ += "FILTER RETURN unavailable (" + c.error().detail + "); ";
    }
    for (int c = 0; c < d->format_.outputChannels; ++c)
        d->outputNames_.push_back({kOutputNames[c]});
    for (int c = 0; c < d->format_.inputChannels; ++c)
        d->inputNames_.push_back({kInputNames[c]});
    d->tdm_.assign(period * boards::kMainPcmChannels, 0);
    // Zeros as long as the widest period (MAIN: 16 × S16 = 32 bytes a frame; the S24 pairs need 8).
    d->silence_.assign(period * boards::kMainPcmChannels / 2, 0);
    d->phonesBytes_.assign(period * 2, 0);
    d->lineBytes_.assign(period * 2, 0);
    d->sendBytes_.assign(period * 2, 0);
    d->returnBytes_.assign(period * 2, 0);
    d->buffers_.allocate(d->format_.inputChannels, d->format_.outputChannels, static_cast<int>(period));
    return d;
}

hal::AnalogLoop* CodecGroup::analogLoop() noexcept { return options_.loop; }

std::string CodecGroup::describe() const
{
    return options_.mainPcm + " TDM16 S16 (MAIN " + std::to_string(options_.map[0].left) + "/" +
           std::to_string(options_.map[0].right) + ")" + (phones_ ? ", PHONES " + options_.phonesPcm : "") +
           (lineIn_ ? ", LINE IN " + options_.lineInPcm : "") +
           (send_ ? ", FILTER SEND" : "") + (return_ ? ", FILTER RETURN " + options_.loopPcm : "") +
           (note_.empty() ? "" : "; " + note_);
}

base::Result<void> CodecGroup::start(hal::AudioCallback& callback)
{
    if (thread_.joinable())
        return {};
    if (options_.loop != nullptr)
    {
        options_.loop->setRouting(false); // keep the analog send and return connected before streaming
        options_.loop->setLimiter(true);
    }
    callback_ = &callback;
    callback.prepare(format_);
    quit_.store(false, std::memory_order_release);
    lost_.store(false, std::memory_order_release);
    lastCap_.fill(0.0f);
    for (auto* capture : {lineIn_.get(), return_.get()})
        if (capture != nullptr)
            capture->fadeIn = true;
    if (options_.lockMemory)
        (void) base::os::lockCurrentMemory();
    timing_ = {};
    phonesDrops_ = sendDrops_ = captureGaps_ = 0;
    using base::threads::Role;
    const auto role = map_[Role::Audio];
    auto t = base::threads::spawn(
        map_, Role::Audio, [this] { run(); }, "audio",
        [this, role](const base::os::Applied& applied)
        {
            callback_->audioThreadReady(role.cores == (1u << 1) && applied.pinned && applied.realtime &&
                                        applied.priority == role.priority);
        });
    if (! t)
        return base::Result<void>::failure("The audio thread cannot start", t.error().detail);
    thread_ = std::move(t.value());
    return {};
}

void CodecGroup::stop()
{
    quit_.store(true, std::memory_order_release);
    if (thread_.joinable())
    {
        thread_.join();
        if (options_.diagnostics)
            reportTiming();
    }
    for (auto* p : {return_.get(), send_.get(), lineIn_.get(), phones_.get(), main_.get()})
        if (p != nullptr)
            snd_pcm_drop(p->pcm);
}

void CodecGroup::prefill() noexcept
{
    // Prefill periods - 1 silence periods (2 periods = 11.6 ms at periods == 3) ahead of the first computed one,
    // matching start_threshold both at initial start and after -EPIPE recovery.
    // From a buffer of its own: after an xrun writeMain() writes the period it was given behind this prefill, so the
    // packed period must not be cleared here.
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    const void* silence = silence_.data();
    const auto fill = [period, silence](Pcm* pcm)
    {
        if (pcm != nullptr)
            for (snd_pcm_uframes_t i = 0; i < pcm->prefillPeriods; ++i)
                if (snd_pcm_writei(pcm->pcm, silence, period) != static_cast<snd_pcm_sframes_t>(period))
                    break;
    };
    fill(main_.get());
    fill(phones_.get());
    fill(send_.get());
}

bool CodecGroup::writeMain() noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    snd_pcm_uframes_t done = 0;
    int stalls = 0;
    while (done < period)
    {
        auto n = snd_pcm_writei(main_->pcm, tdm_.data() + done * boards::kMainPcmChannels, period - done);
        if (n > 0)
        {
            done += static_cast<snd_pcm_uframes_t>(n);
            stalls = 0;
            continue;
        }
        if (n == -EAGAIN || n == 0)
        {
            // MAIN can report a full buffer even in blocking mode. Wait for room, and give up if DMA
            // times out three times without a successful write.
            if (quit_.load(std::memory_order_acquire))
                return true;
            n = snd_pcm_wait(main_->pcm, 50);
            if (n >= 0)
            {
                if (n == 0 && ++stalls >= 3)
                    return false;
                continue;
            }
            // ALSA can also report an xrun, suspend or device error from the wait.
        }
        if (n == -EINTR)
            continue;
        if (n == -EPIPE || n == -ESTRPIPE)
        {
            xruns_.fetch_add(1, std::memory_order_relaxed);
            if (snd_pcm_recover(main_->pcm, static_cast<int>(n), 1) < 0)
                return false;
            if (phones_)
                snd_pcm_prepare(phones_->pcm);
            if (send_)
                snd_pcm_prepare(send_->pcm);
            prefill();
            stalls = 0;
            continue;
        }
        return false; // the codec is gone (driver error)
    }
    return true;
}

bool CodecGroup::writeAux(Pcm& p, const std::int32_t* bytes) noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    const auto n = snd_pcm_writei(p.pcm, bytes, period);
    if (n == static_cast<snd_pcm_sframes_t>(period))
        return true;
    // Full, short or an xrun: never wait for it.
    if (n == -EPIPE)
        snd_pcm_prepare(p.pcm); // restarts at its threshold
    return false;
}

void CodecGroup::readCapture(Pcm& p, std::int32_t* bytes, int firstInput, float gain) noexcept
{
    const auto period = static_cast<snd_pcm_sframes_t>(format_.periodFrames);
    snd_pcm_t* pcm = p.pcm;
    auto avail = snd_pcm_avail_update(pcm);
    if (avail < 0) // an overrun (or the device is gone): restart the capture
    {
        snd_pcm_prepare(pcm);
        snd_pcm_start(pcm);
        avail = 0;
    }
    if (avail > 2 * period) // one period behind, never more than two
        snd_pcm_forward(pcm, static_cast<snd_pcm_uframes_t>(avail - 2 * period));
    float* l = buffers_.input(firstInput);
    float* r = buffers_.input(firstInput + 1);
    constexpr int kFade = 32;
    const int fade = std::min(kFade, static_cast<int>(period));
    if (avail >= period && snd_pcm_readi(pcm, bytes, static_cast<snd_pcm_uframes_t>(period)) == period)
    {
        io::unpackS24(bytes, static_cast<int>(period), gain, l, r); // gain: the FILTER RETURN's unity calibration
        if (p.fadeIn)
        {
            for (int i = 0; i < fade; ++i)
            {
                const float g = static_cast<float>(i + 1) / static_cast<float>(fade);
                l[i] *= g;
                r[i] *= g;
            }
            p.fadeIn = false;
        }
        lastCap_[static_cast<std::size_t>(firstInput)] = l[period - 1];
        lastCap_[static_cast<std::size_t>(firstInput + 1)] = r[period - 1];
        return;
    }
    ++captureGaps_;
    p.fadeIn = true;
    const float lastL = lastCap_[static_cast<std::size_t>(firstInput)];
    const float lastR = lastCap_[static_cast<std::size_t>(firstInput + 1)];
    for (int i = 0; i < fade; ++i)
    {
        const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(fade);
        l[i] = lastL * g;
        r[i] = lastR * g;
    }
    std::fill(l + fade, l + period, 0.0f);
    std::fill(r + fade, r + period, 0.0f);
    lastCap_[static_cast<std::size_t>(firstInput)] = 0.0f;
    lastCap_[static_cast<std::size_t>(firstInput + 1)] = 0.0f;
}

void CodecGroup::recordQueue() noexcept
{
    snd_pcm_sframes_t avail = 0, delay = 0;
    if (snd_pcm_avail_delay(main_->pcm, &avail, &delay) < 0)
    {
        ++timing_.queueErrors;
        return;
    }
    const auto queued = static_cast<std::int64_t>(main_->bufferFrames) - avail;
    if (timing_.queueSamples++ == 0 || queued < timing_.minQueued)
        timing_.minQueued = queued;
    timing_.emptyQueue += queued <= 0;
    timing_.nearEmptyQueue += queued > 0 && queued <= format_.periodFrames / 4;
}

void CodecGroup::reportTiming() const noexcept
{
    const auto report = [](const char* stage, const base::rt::TimingHistogram& h)
    {
        APP_LOG_INFO("audio", "%s: n=%llu p99_us=%llu p999_us=%llu max_us=%llu", stage,
                     static_cast<unsigned long long>(h.count()), static_cast<unsigned long long>(h.percentileUs(990)),
                     static_cast<unsigned long long>(h.percentileUs(999)), static_cast<unsigned long long>(h.maxUs()));
    };
    report("capture and clear", timing_.capture);
    report("engine callback", timing_.callback);
    report("output packing", timing_.packing);
    report("auxiliary writes", timing_.auxWrite);
    report("period ready to write", timing_.ready);
    report("MAIN queue probe", timing_.queueProbe);
    report("MAIN write and wait", timing_.mainWrite);
    report("whole period", timing_.wholePeriod);
    APP_LOG_INFO("audio", "MAIN queue: buffer_frames=%lu samples=%llu min_frames=%lld empty=%llu near_empty=%llu "
                          "query_errors=%llu",
                 static_cast<unsigned long>(main_->bufferFrames),
                 static_cast<unsigned long long>(timing_.queueSamples), static_cast<long long>(timing_.minQueued),
                 static_cast<unsigned long long>(timing_.emptyQueue), static_cast<unsigned long long>(timing_.nearEmptyQueue),
                 static_cast<unsigned long long>(timing_.queueErrors));
    APP_LOG_INFO("audio", "capture_gaps=%llu headphone_drops=%llu filter_send_drops=%llu",
                 static_cast<unsigned long long>(captureGaps_), static_cast<unsigned long long>(phonesDrops_),
                 static_cast<unsigned long long>(sendDrops_));
}

void CodecGroup::run() noexcept
{
    // Priming can start playback DMA. Start the streams on the thread that will service them.
    snd_pcm_prepare(main_->pcm);
    if (phones_)
        snd_pcm_prepare(phones_->pcm);
    if (send_)
        snd_pcm_prepare(send_->pcm);
    prefill();
    for (auto* c : {lineIn_.get(), return_.get()})
        if (c != nullptr)
        {
            snd_pcm_prepare(c->pcm);
            snd_pcm_start(c->pcm);
        }

    const int frames = format_.periodFrames;
    std::array<const float*, 2 * io::kTdmPairs> logical {};
    std::uint64_t index = 0;
    std::int64_t wake = base::os::monotonicNs();
    // A period's length for the load meter, at the device's rate, worked out once.
    const auto rate = static_cast<std::int64_t>(format_.rate > 0.0 ? format_.rate : 44100.0);
    const std::int64_t periodNs = static_cast<std::int64_t>(frames) * 1'000'000'000 / rate;
    while (! quit_.load(std::memory_order_acquire))
    {
        const auto periodStart = options_.diagnostics ? base::os::monotonicNs() : 0;
        if (lineIn_)
            readCapture(*lineIn_, lineBytes_.data(), 0, 1.0f);
        if (return_)
            readCapture(*return_, returnBytes_.data(), 2, options_.returnGain);
        for (int c = 0; c < format_.outputChannels; ++c)
        {
            float* out = const_cast<float*>(buffers_.output(c));
            std::fill(out, out + frames, 0.0f);
        }
        const std::int64_t begin = base::os::monotonicNs();
        {
            const base::rt::ScopedRealtimeThread realtime;
            callback_->process(buffers_.io(index, wake));
        }
        const auto packedStart = base::os::monotonicNs();
        const auto spent = packedStart - begin;
        for (int c = 0; c < 2 * io::kTdmPairs; ++c)
            logical[static_cast<std::size_t>(c)] = buffers_.output(c);
        auto* dither = options_.dither ? &dither_ : nullptr;
        io::packTdm(logical, frames, options_.map, options_.mainGain, tdm_.data(), dither);
        std::int64_t auxWriteNs = 0;
        if (phones_)
        {
            io::packS24(buffers_.output(io::kPhonesFirst), buffers_.output(io::kPhonesFirst + 1), frames,
                        options_.phonesGain, phonesBytes_.data(), dither);
            const auto write = options_.diagnostics ? base::os::monotonicNs() : 0;
            phonesDrops_ += ! writeAux(*phones_, phonesBytes_.data());
            if (options_.diagnostics)
                auxWriteNs += base::os::monotonicNs() - write;
        }
        if (send_)
        {
            io::packS24(buffers_.output(io::kSendFirst), buffers_.output(io::kSendFirst + 1), frames,
                        options_.sendGain, sendBytes_.data(), dither);
            const auto write = options_.diagnostics ? base::os::monotonicNs() : 0;
            sendDrops_ += ! writeAux(*send_, sendBytes_.data());
            if (options_.diagnostics)
                auxWriteNs += base::os::monotonicNs() - write;
        }
        auto ready = std::int64_t {0}, writeStart = std::int64_t {0};
        if (options_.diagnostics)
        {
            ready = base::os::monotonicNs();
            recordQueue();
            writeStart = base::os::monotonicNs();
        }
        if (! writeMain())
        {
            lost_.store(true, std::memory_order_release);
            callback_->stopped();
            return;
        }
        const std::int64_t now = base::os::monotonicNs();
        if (options_.diagnostics)
        {
            timing_.capture.add(begin - periodStart);
            timing_.callback.add(spent);
            timing_.packing.add(ready - packedStart - auxWriteNs);
            timing_.auxWrite.add(auxWriteNs);
            timing_.ready.add(ready - periodStart);
            timing_.queueProbe.add(writeStart - ready);
            timing_.mainWrite.add(now - writeStart);
            timing_.wholePeriod.add(now - periodStart);
        }
        load_.record(spent, periodNs);
        wake = now;
        ++index;
        periods_.fetch_add(1, std::memory_order_relaxed);
    }
}

hal::AudioStats CodecGroup::stats() const noexcept
{
    hal::AudioStats s;
    s.periods = periods_.load(std::memory_order_relaxed);
    s.xruns = xruns_.load(std::memory_order_relaxed);
    s.outputLatencyFrames = static_cast<std::int64_t>(format_.periodFrames) * format_.periods;
    s.inputLatencyFrames = lineIn_ ? format_.periodFrames : 0;
    s.load = load_.last();
    return s;
}
} // namespace platform::imx6
