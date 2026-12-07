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
#include <cerrno>
#include <cmath>

namespace platform::imx6
{
struct CodecGroup::Pcm
{
    Pcm(const std::string& device, snd_pcm_stream_t direction, snd_pcm_format_t format, unsigned width, bool headroom)
        : name(device), stream(direction), sampleFormat(format), channels(width), requestHeadroom(headroom)
    {
    }

    ~Pcm() { close(); }

    void close() noexcept
    {
        if (pcm != nullptr)
        {
            snd_pcm_drop(pcm);
            snd_pcm_close(pcm);
            pcm = nullptr;
        }
    }

    int open(snd_pcm_uframes_t period, unsigned periods) noexcept;
    int configure(snd_pcm_uframes_t period, unsigned periods) noexcept;
    int start() noexcept
    {
        const int e = snd_pcm_start(pcm);
        if (e >= 0)
        {
            ++counts.starts;
            counts.lastStartFrames = startFrames;
            counts.fallbackStarts += requestHeadroom && ! usingHeadroom;
        }
        else
            ++counts.startErrors;
        return e;
    }
    void restartCapture() noexcept
    {
        restart = snd_pcm_prepare(pcm) < 0 || start() < 0;
        counts.localRestarts += ! restart;
    }

    std::string name;
    snd_pcm_stream_t stream;
    snd_pcm_format_t sampleFormat;
    unsigned channels;
    bool requestHeadroom;
    snd_pcm_t* pcm = nullptr;
    snd_pcm_uframes_t bufferFrames = 0, startFrames = 0;
    bool usingHeadroom = false;
    bool restart = false;
    bool fadeIn = true; // capture only
    struct Counts
    {
        unsigned long long starts = 0, localRestarts = 0, startErrors = 0, primeErrors = 0, fallbackStarts = 0;
        unsigned long long xruns = 0, suspends = 0, drops = 0, wouldBlock = 0, shortUnwrittenFrames = 0;
        unsigned long long otherWriteErrors = 0, gaps = 0, skippedFrames = 0;
        snd_pcm_uframes_t lastStartFrames = 0;
    } counts;
};

int CodecGroup::Pcm::open(snd_pcm_uframes_t period, unsigned periods) noexcept
{
    const unsigned requested = requestHeadroom ? std::max(4u, periods) : periods;
    int e = configure(period, requested);
    usingHeadroom = requestHeadroom && e >= 0 && bufferFrames >= 4 * period;
    // A codec may reject the larger ring or round it below the required capacity.
    // Reopen at the original profile if it differed. A failed device open has no handle to retry.
    if (requested != periods && ! usingHeadroom && pcm != nullptr)
    {
        close();
        e = configure(period, periods);
    }
    if (e >= 0 && stream == SND_PCM_STREAM_PLAYBACK)
        startFrames = usingHeadroom ? 3 * period : bufferFrames;
    return e;
}

int CodecGroup::Pcm::configure(snd_pcm_uframes_t period, unsigned periods) noexcept
{
    if (const int e = snd_pcm_open(&pcm, name.c_str(), stream, SND_PCM_NONBLOCK); e < 0)
    {
        pcm = nullptr;
        return e;
    }
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_uframes_t buffer = period * periods;
    int e = snd_pcm_hw_params_any(pcm, hw);
    if (e >= 0)
        e = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    if (e >= 0)
        e = snd_pcm_hw_params_set_format(pcm, hw, sampleFormat);
    if (e >= 0)
        e = snd_pcm_hw_params_set_channels(pcm, hw, channels);
    if (e >= 0)
        e = snd_pcm_hw_params_set_rate(pcm, hw, 44100, 0);
    if (e >= 0)
        e = snd_pcm_hw_params_set_period_size(pcm, hw, period, 0);
    if (e >= 0)
        e = snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer);
    if (e >= 0)
        e = snd_pcm_hw_params(pcm, hw);
    if (e >= 0)
        e = snd_pcm_hw_params_get_buffer_size(hw, &buffer);
    if (e < 0 || buffer < period)
        return e < 0 ? e : -EINVAL;

    snd_pcm_sw_params_t* sw = nullptr;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_uframes_t boundary = 0;
    e = snd_pcm_sw_params_current(pcm, sw);
    if (e >= 0)
        e = snd_pcm_sw_params_get_boundary(sw, &boundary);
    if (e >= 0)
        e = snd_pcm_sw_params_set_start_threshold(pcm, sw, boundary);
    // Stop on a real underrun so an exhausted MAIN buffer is visible and can be recovered.
    if (e >= 0)
        e = snd_pcm_sw_params_set_stop_threshold(pcm, sw, buffer);
    if (e >= 0)
        e = snd_pcm_sw_params_set_avail_min(pcm, sw, period);
    if (e >= 0)
        e = snd_pcm_sw_params(pcm, sw);
    if (e >= 0)
        bufferFrames = buffer;
    return e;
}

namespace
{
base::Result<std::unique_ptr<CodecGroup::Pcm>> openPcm(const std::string& name, snd_pcm_stream_t stream,
                                                       snd_pcm_format_t format, unsigned channels,
                                                       snd_pcm_uframes_t period, unsigned periods, bool headroom = false)
{
    auto p = std::make_unique<CodecGroup::Pcm>(name, stream, format, channels, headroom);
    if (const int e = p->open(period, periods); e < 0)
        return base::Result<std::unique_ptr<CodecGroup::Pcm>>::failure("The internal audio device cannot be configured",
                                                                    name + ": " + snd_strerror(e));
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

CodecGroup::~CodecGroup()
{
    stop();
    closeStreams();
}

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
                        period, periods);
    if (! main)
        return main.error();
    d->main_ = std::move(main.value());
    d->mainBufferFrames_ = static_cast<int>(d->main_->bufferFrames);
    d->format_ = {44100.0, static_cast<int>(period), static_cast<int>(periods), 0, 2 * io::kTdmPairs,
                  hal::SampleFormat::S16};
    if (! options.phonesPcm.empty() && wants(request.outputChannels, io::kPhonesFirst))
    {
        if (auto p = openPcm(options.phonesPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, period, periods,
                             options.auxPlaybackHeadroom))
        {
            d->phones_ = std::move(p.value());
            d->format_.outputChannels += 2;
        }
        else
            d->note_ += "PHONES unavailable (" + p.error().detail + "); ";
    }
    if (! options.lineInPcm.empty() && wants(request.inputChannels, 0))
    {
        if (auto c = openPcm(options.lineInPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, period, periods))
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
        if (auto p = openPcm(options.loopPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, period, periods,
                             options.auxPlaybackHeadroom))
        {
            d->send_ = std::move(p.value());
            d->format_.outputChannels += 2;
        }
        else
            d->note_ += "FILTER SEND unavailable (" + p.error().detail + "); ";
    }
    if (! options.loopPcm.empty() && d->lineIn_ && wants(request.inputChannels, 2))
    {
        if (auto c = openPcm(options.loopPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, period, periods))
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
    auxOpenErrors_ = 0;
    if (const int e = openStreams(); e < 0)
        return base::Result<void>::failure("The internal audio device cannot restart", snd_strerror(e));
    callback_ = &callback;
    callback.prepare(format_);
    quit_.store(false, std::memory_order_release);
    lost_.store(false, std::memory_order_release);
    if (options_.lockMemory)
        (void) base::os::lockCurrentMemory();
    timing_ = {};
    mainErrors_ = recoveries_ = recoveryAttempts_ = 0;
    lastMainError_ = 0;
    lastRecoveryNs_ = 0;
    for (auto* p : {main_.get(), phones_.get(), send_.get(), lineIn_.get(), return_.get()})
        if (p != nullptr)
            p->counts = {};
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
        if (options_.diagnostics || mainErrors_ > 0 || auxOpenErrors_ > 0)
            APP_LOG_INFO("audio", "MAIN recovery: errors=%llu attempts=%llu resumed=%llu last_error=%d aux_open_errors=%llu",
                         static_cast<unsigned long long>(mainErrors_), static_cast<unsigned long long>(recoveryAttempts_),
                         static_cast<unsigned long long>(recoveries_), lastMainError_,
                         static_cast<unsigned long long>(auxOpenErrors_));
    }
    for (auto* p : {return_.get(), send_.get(), lineIn_.get(), phones_.get(), main_.get()})
        if (p != nullptr && p->pcm != nullptr)
            snd_pcm_drop(p->pcm);
}

void CodecGroup::closeStreams() noexcept
{
    // MAIN supplies the clock. Close its dependants first.
    for (auto* p : {return_.get(), send_.get(), lineIn_.get(), phones_.get(), main_.get()})
        if (p != nullptr)
            p->close();
}

int CodecGroup::openStreams() noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    const auto periods = static_cast<unsigned>(format_.periods);
    if (main_->pcm == nullptr)
        if (const int e = main_->open(period, periods); e < 0)
        {
            main_->close();
            return e;
        }
    // Keep the negotiated channel layout if an optional PCM disappears. Its input reads as
    // silence or its output drops, and the next group reopen can bring it back.
    for (auto* p : {phones_.get(), lineIn_.get(), send_.get(), return_.get()})
        if (p != nullptr && p->pcm == nullptr && p->open(period, periods) < 0)
        {
            p->close();
            ++auxOpenErrors_;
        }
    mainBufferFrames_.store(static_cast<int>(main_->bufferFrames), std::memory_order_relaxed);
    return 0;
}

int CodecGroup::primePlayback(Pcm& p) noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    int e = snd_pcm_prepare(p.pcm);
    // One rendered period completes the target before DMA starts. MAIN uses its whole negotiated ring.
    auto remaining = p.startFrames - period;
    int interruptions = 0;
    while (e >= 0 && remaining != 0)
    {
        if (quit_.load(std::memory_order_acquire))
            return -ECANCELED;
        // The source is silence, so the same one-period buffer serves partial writes.
        const auto n = snd_pcm_writei(p.pcm, silence_.data(), std::min(remaining, period));
        if (n > 0)
            remaining -= static_cast<snd_pcm_uframes_t>(n);
        else if (n != -EINTR || ++interruptions > 3)
            e = n < 0 ? static_cast<int>(n) : -EIO;
    }
    p.counts.primeErrors += e < 0;
    return e;
}

int CodecGroup::primeStreams() noexcept
{
    if (const int e = primePlayback(*main_); e < 0)
        return e;
    for (auto* p : {phones_.get(), send_.get()})
        if (p != nullptr)
            p->restart = p->pcm == nullptr || primePlayback(*p) < 0;
    lastCap_.fill(0.0f);
    for (auto* p : {lineIn_.get(), return_.get()})
        if (p != nullptr)
        {
            p->restart = p->pcm == nullptr || snd_pcm_prepare(p->pcm) < 0;
            p->fadeIn = true;
        }
    return 0;
}

int CodecGroup::startStreams() noexcept
{
    if (const int e = main_->start(); e < 0)
        return e;
    for (auto* p : {phones_.get(), send_.get()})
        if (p != nullptr && ! p->restart)
            p->restart = p->start() < 0;
    for (auto* p : {lineIn_.get(), return_.get()})
        if (p != nullptr && ! p->restart)
            p->restart = p->start() < 0;
    return 0;
}

int CodecGroup::writeMain() noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    snd_pcm_uframes_t done = 0;
    std::int64_t stallDeadline = 0;
    bool wokeReady = false;
    while (done < period)
    {
        if (quit_.load(std::memory_order_acquire))
            return -ECANCELED;
        auto n = snd_pcm_writei(main_->pcm, tdm_.data() + done * boards::kMainPcmChannels, period - done);
        if (n > 0)
        {
            done += static_cast<snd_pcm_uframes_t>(n);
            stallDeadline = 0;
            wokeReady = false;
            continue;
        }
        if (n == -EAGAIN || n == 0 || n == -EINTR)
        {
            const auto now = base::os::monotonicNs();
            if (stallDeadline == 0)
                stallDeadline = now + 150'000'000;
            if (now >= stallDeadline)
                return -ETIMEDOUT;
            // Give the driver time to advance if it signalled ready but the retry still could not write.
            if (wokeReady)
                base::os::sleepForNs(100'000);
            if (n == -EINTR)
                continue;
            n = snd_pcm_wait(main_->pcm, 50);
            wokeReady = n > 0;
            if (n >= 0 || n == -EINTR || n == -EAGAIN)
                continue;
        }
        return static_cast<int>(n);
    }
    return 0;
}

bool CodecGroup::writeAux(Pcm& p, const std::int32_t* bytes, bool starting) noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    if (p.pcm == nullptr || (p.restart && (starting || primePlayback(p) < 0)))
        return false;
    auto n = snd_pcm_writei(p.pcm, bytes, period);
    if (n > 0 && static_cast<snd_pcm_uframes_t>(n) < period)
    {
        // Try the tail once without waiting or queuing audio ahead of the next MAIN period.
        const auto written = static_cast<snd_pcm_uframes_t>(n);
        const auto tail = snd_pcm_writei(p.pcm, bytes + 2 * written, period - written);
        const auto accepted = static_cast<snd_pcm_uframes_t>(std::max<snd_pcm_sframes_t>(0, tail));
        p.counts.shortUnwrittenFrames += period - written - accepted;
        p.counts.wouldBlock += tail == 0;
        n = tail < 0 ? tail : n + tail;
    }
    if (n == static_cast<snd_pcm_sframes_t>(period))
    {
        if (! starting && p.restart)
        {
            p.restart = p.start() < 0;
            p.counts.localRestarts += ! p.restart;
        }
        return ! p.restart;
    }
    // Auxiliary outputs never wait. An underrun is re-primed on the following period.
    p.counts.wouldBlock += n == -EAGAIN || n == 0;
    p.counts.xruns += n == -EPIPE;
    p.counts.suspends += n == -ESTRPIPE;
    p.counts.otherWriteErrors += n < 0 && n != -EAGAIN && n != -EPIPE && n != -ESTRPIPE && n != -EINTR;
    p.restart = p.restart || starting || n == -EPIPE || n == -ESTRPIPE;
    return false;
}

int CodecGroup::writePeriod(bool starting, std::int64_t periodStart) noexcept
{
    if (quit_.load(std::memory_order_acquire))
        return -ECANCELED;
    if (options_.diagnostics)
    {
        const auto ready = base::os::monotonicNs();
        if (periodStart != 0)
            timing_.ready.add(ready - periodStart);
        if (! starting)
        {
            recordQueue();
            timing_.queueProbe.add(base::os::monotonicNs() - ready);
        }
    }
    // MAIN paces all the codecs. Give it the period before trying the nonblocking outputs, so
    // they get serviced after MAIN's wait for playback to make room. On startup all writes
    // still happen before any playback stream starts.
    const auto writeStart = options_.diagnostics ? base::os::monotonicNs() : 0;
    const int e = writeMain();
    const auto auxStart = options_.diagnostics ? base::os::monotonicNs() : 0;
    if (options_.diagnostics)
        timing_.mainWrite.add(auxStart - writeStart);
    if (e < 0)
        return e;
    if (phones_)
        phones_->counts.drops += ! writeAux(*phones_, phonesBytes_.data(), starting);
    if (send_)
        send_->counts.drops += ! writeAux(*send_, sendBytes_.data(), starting);
    if (options_.diagnostics)
        timing_.auxWrite.add(base::os::monotonicNs() - auxStart);
    if (starting)
        return quit_.load(std::memory_order_acquire) ? -ECANCELED : startStreams();
    return 0;
}

bool CodecGroup::recoverPeriod(int error) noexcept
{
    ++mainErrors_;
    if (error == -EPIPE || error == -ESTRPIPE)
        xruns_.fetch_add(1, std::memory_order_relaxed);
    lastMainError_ = error;

    // Reopen the codec group after a MAIN fault. Preparing the same handle can leave DMA
    // at the position where it stopped, causing another underrun as soon as MAIN starts.
    // Restart behind a silence prefill and retry the whole packed period on the new handles.
    for (int attempt = 0; attempt < 3 && ! quit_.load(std::memory_order_acquire); ++attempt)
    {
        closeStreams();
        if (attempt > 0 || (lastRecoveryNs_ != 0 && base::os::monotonicNs() - lastRecoveryNs_ < 100'000'000))
            base::os::sleepForNs(20'000'000);
        if (quit_.load(std::memory_order_acquire))
            break;
        ++recoveryAttempts_;
        int e = openStreams();
        if (e >= 0)
            e = primeStreams();
        if (e >= 0)
            e = writePeriod(true);
        if (e >= 0)
        {
            ++recoveries_;
            lastRecoveryNs_ = base::os::monotonicNs();
            return true;
        }
        if (e != -ECANCELED)
            lastMainError_ = e;
    }
    closeStreams();
    return false;
}

void CodecGroup::readCapture(Pcm& p, std::int32_t* bytes, int firstInput, float gain) noexcept
{
    const auto period = static_cast<snd_pcm_sframes_t>(format_.periodFrames);
    snd_pcm_t* pcm = p.pcm;
    if (pcm != nullptr && p.restart)
        p.restartCapture();
    auto avail = pcm != nullptr && ! p.restart ? snd_pcm_avail_update(pcm) : 0;
    snd_pcm_sframes_t skipped = 0;
    if (avail > 2 * period)
    {
        skipped = snd_pcm_forward(pcm, static_cast<snd_pcm_uframes_t>(avail - 2 * period));
        // Some ALSA plugins cannot forward. Still try the normal read in that case.
        if (skipped > 0)
            p.counts.skippedFrames += static_cast<std::uint64_t>(skipped);
    }
    auto n = avail >= period ? snd_pcm_readi(pcm, bytes, static_cast<snd_pcm_uframes_t>(period))
                             : std::min<snd_pcm_sframes_t>(avail, 0);
    auto error = std::min<snd_pcm_sframes_t>(n, 0);
    if (n > 0 && n < period)
    {
        // One nonblocking retry can complete the block. Keep any samples already captured.
        const auto tail = snd_pcm_readi(pcm, bytes + 2 * n, static_cast<snd_pcm_uframes_t>(period - n));
        error = std::min<snd_pcm_sframes_t>(tail, 0);
        n += std::max<snd_pcm_sframes_t>(tail, 0);
    }

    float* l = buffers_.input(firstInput);
    float* r = buffers_.input(firstInput + 1);
    auto& lastL = lastCap_[static_cast<std::size_t>(firstInput)];
    auto& lastR = lastCap_[static_cast<std::size_t>(firstInput + 1)];
    constexpr int kFade = 32;
    const auto framesRead = static_cast<int>(std::max<snd_pcm_sframes_t>(n, 0));
    if (framesRead > 0)
    {
        io::unpackS24(bytes, framesRead, gain, l, r); // gain: the FILTER RETURN's unity calibration
        // A shortened queue jumps forward in the input. Bridge the seam from the last delivered sample.
        if (p.fadeIn || skipped > 0)
        {
            const int fade = std::min(kFade, static_cast<int>(period));
            const int samples = std::min(fade, framesRead);
            for (int i = 0; i < samples; ++i)
            {
                const float g = static_cast<float>(i + 1) / static_cast<float>(fade);
                l[i] = lastL + (l[i] - lastL) * g;
                r[i] = lastR + (r[i] - lastR) * g;
            }
        }
        lastL = l[framesRead - 1];
        lastR = r[framesRead - 1];
    }
    if (framesRead == period)
    {
        p.fadeIn = false;
        return;
    }

    if (error < 0 && error != -EAGAIN && error != -EINTR)
    {
        p.counts.xruns += error == -EPIPE;
        p.counts.suspends += error == -ESTRPIPE;
        p.restartCapture();
    }
    ++p.counts.gaps;
    p.fadeIn = true;
    const int fade = std::min(kFade, static_cast<int>(period) - framesRead);
    for (int i = 0; i < fade; ++i)
    {
        const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(fade);
        l[framesRead + i] = lastL * g;
        r[framesRead + i] = lastR * g;
    }
    std::fill(l + framesRead + fade, l + period, 0.0f);
    std::fill(r + framesRead + fade, r + period, 0.0f);
    lastL = lastR = 0.0f;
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
    report("input capture", timing_.capture);
    report("engine callback", timing_.callback);
    report("output packing", timing_.packing);
    report("auxiliary writes", timing_.auxWrite);
    report("period ready to write", timing_.ready);
    report("MAIN queue probe", timing_.queueProbe);
    report("MAIN write and wait", timing_.mainWrite);
    report("whole period", timing_.wholePeriod);
    APP_LOG_INFO("audio", "MAIN queue: buffer_frames=%lu samples=%llu min_frames=%lld empty=%llu near_empty=%llu "
                          "query_errors=%llu start_frames=%lu starts=%llu prime_errors=%llu",
                 static_cast<unsigned long>(main_->bufferFrames),
                 static_cast<unsigned long long>(timing_.queueSamples), static_cast<long long>(timing_.minQueued),
                 static_cast<unsigned long long>(timing_.emptyQueue), static_cast<unsigned long long>(timing_.nearEmptyQueue),
                 static_cast<unsigned long long>(timing_.queueErrors), main_->counts.lastStartFrames,
                 main_->counts.starts, main_->counts.primeErrors);
    const auto playback = [](const char* route, const Pcm* p)
    {
        if (p == nullptr)
        {
            APP_LOG_INFO("audio", "%s playback: open=0", route);
            return;
        }
        const auto& c = p->counts;
        APP_LOG_INFO("audio", "%s playback: open=%d buffer_frames=%lu start_frames=%lu starts=%llu "
                              "fallback_starts=%llu local_restarts=%llu start_errors=%llu prime_errors=%llu drops=%llu "
                              "would_block=%llu short_unwritten_frames=%llu underruns=%llu suspends=%llu write_errors=%llu",
                     route, p->pcm != nullptr, p->bufferFrames, c.lastStartFrames, c.starts, c.fallbackStarts,
                     c.localRestarts, c.startErrors, c.primeErrors, c.drops, c.wouldBlock, c.shortUnwrittenFrames, c.xruns,
                     c.suspends, c.otherWriteErrors);
    };
    playback("PHONES", phones_.get());
    playback("FILTER SEND", send_.get());
    const auto capture = [](const char* route, const Pcm* p)
    {
        if (p == nullptr)
        {
            APP_LOG_INFO("audio", "%s capture: open=0", route);
            return;
        }
        const auto& c = p->counts;
        APP_LOG_INFO("audio", "%s capture: open=%d buffer_frames=%lu starts=%llu local_restarts=%llu start_errors=%llu "
                              "gaps=%llu overruns=%llu suspends=%llu skipped_frames=%llu",
                     route, p->pcm != nullptr, p->bufferFrames, c.starts, c.localRestarts, c.startErrors,
                     c.gaps, c.xruns, c.suspends, c.skippedFrames);
    };
    capture("LINE IN", lineIn_.get());
    capture("FILTER RETURN", return_.get());
    const Pcm::Counts empty {};
    const auto& line = lineIn_ ? lineIn_->counts : empty;
    const auto& ret = return_ ? return_->counts : empty;
    APP_LOG_INFO("audio", "capture_gaps=%llu headphone_drops=%llu filter_send_drops=%llu capture_skipped_frames=%llu",
                 line.gaps + ret.gaps, phones_ ? phones_->counts.drops : 0, send_ ? send_->counts.drops : 0,
                 line.skippedFrames + ret.skippedFrames);
}

void CodecGroup::run() noexcept
{
    int startupStatus = primeStreams();
    bool started = false;
    const int frames = format_.periodFrames;
    std::array<const float*, 2 * io::kTdmPairs> logical {};
    for (int c = 0; c < 2 * io::kTdmPairs; ++c)
        logical[static_cast<std::size_t>(c)] = buffers_.output(c);
    auto* dither = options_.dither ? &dither_ : nullptr;
    std::uint64_t index = 0;
    std::int64_t wake = base::os::monotonicNs();
    // A period's length for the load meter, at the device's rate, worked out once.
    const auto rate = static_cast<std::int64_t>(format_.rate > 0.0 ? format_.rate : 44100.0);
    const std::int64_t periodNs = static_cast<std::int64_t>(frames) * 1'000'000'000 / rate;
    while (! quit_.load(std::memory_order_acquire))
    {
        const auto periodStart = options_.diagnostics ? base::os::monotonicNs() : 0;
        // Capture starts after the first playback period is in the ring.
        if (! started)
            buffers_.clearInputs();
        if (started && lineIn_)
            readCapture(*lineIn_, lineBytes_.data(), 0, 1.0f);
        if (started && return_)
            readCapture(*return_, returnBytes_.data(), 2, options_.returnGain);
        // The audio callback fills every output sample.
        const std::int64_t begin = base::os::monotonicNs();
        {
            const base::rt::ScopedRealtimeThread realtime;
            callback_->process(buffers_.io(index, wake));
        }
        const auto packedStart = base::os::monotonicNs();
        const auto spent = packedStart - begin;
        io::packTdm(logical, frames, options_.map, options_.mainGain, tdm_.data(), dither);
        if (phones_)
            io::packS24(buffers_.output(io::kPhonesFirst), buffers_.output(io::kPhonesFirst + 1), frames,
                        options_.phonesGain, phonesBytes_.data(), dither);
        if (send_)
            io::packS24(buffers_.output(io::kSendFirst), buffers_.output(io::kSendFirst + 1), frames,
                        options_.sendGain, sendBytes_.data(), dither);
        if (options_.diagnostics)
        {
            const auto ready = base::os::monotonicNs();
            timing_.capture.add(begin - periodStart);
            timing_.callback.add(spent);
            timing_.packing.add(ready - packedStart);
        }

        const int e = startupStatus < 0 ? startupStatus : writePeriod(! started, periodStart);
        if (e < 0)
        {
            if (quit_.load(std::memory_order_acquire))
                break;
            if (! recoverPeriod(e))
            {
                if (quit_.load(std::memory_order_acquire))
                    break;
                lost_.store(true, std::memory_order_release);
                callback_->stopped();
                return;
            }
        }
        started = true;
        startupStatus = 0;
        const auto now = base::os::monotonicNs();
        if (options_.diagnostics)
            timing_.wholePeriod.add(now - periodStart);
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
    s.outputLatencyFrames = mainBufferFrames_.load(std::memory_order_relaxed);
    s.inputLatencyFrames = lineIn_ ? format_.periodFrames : 0;
    s.load = load_.last();
    return s;
}
} // namespace platform::imx6
