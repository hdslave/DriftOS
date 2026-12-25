// The unit's internal audio device (see CodecGroup.h).
#include "platform/imx6/audio/CodecGroup.h"

#include "base/Log.h"
#include "base/os/Memory.h"
#include "base/os/Time.h"
#include "base/os/WaitWord.h"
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

    // Playback stops (and capture overruns) once this much of the ring is free.
    int stopAt(snd_pcm_uframes_t frames) noexcept
    {
        snd_pcm_sw_params_t* sw = nullptr;
        snd_pcm_sw_params_alloca(&sw);
        int e = snd_pcm_sw_params_current(pcm, sw);
        if (e >= 0)
            e = snd_pcm_sw_params_set_stop_threshold(pcm, sw, frames);
        return e < 0 ? e : snd_pcm_sw_params(pcm, sw);
    }

    // A successful prepare/start can still leave the same handle unable to transfer audio.
    bool recordTransferFault() noexcept { return ++faultsSinceTransfer >= 3; }

    std::string name;
    snd_pcm_stream_t stream;
    snd_pcm_format_t sampleFormat;
    unsigned channels;
    bool requestHeadroom;
    snd_pcm_t* pcm = nullptr;
    snd_pcm_uframes_t bufferFrames = 0, startFrames = 0, boundary = 0;
    CodecRoute route = CodecRoute::Main;
    bool usingHeadroom = false;
    bool restart = false;
    // Audio releases the handle to the repair thread and skips I/O until the worker hands it back.
    std::atomic<bool> repairing{false};
    unsigned faultsSinceTransfer = 0;
    std::int64_t retryAt = 0, retryDelay = 0; // repair thread only while running
    unsigned repairAttempts = 0, reopens = 0;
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
        if (auto c = openPcm(options.loopPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, period, periods,
                             options.filterReturnHeadroom))
        {
            d->return_ = std::move(c.value());
            d->format_.inputChannels += 2;
        }
        else
            d->note_ += "FILTER RETURN unavailable (" + c.error().detail + "); ";
    }
    if (d->phones_)
        d->phones_->route = CodecRoute::Phones;
    if (d->send_)
        d->send_->route = CodecRoute::Send;
    if (d->lineIn_)
        d->lineIn_->route = CodecRoute::Line;
    if (d->return_)
        d->return_->route = CodecRoute::Return;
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
    if (options_.loop != nullptr)
    {
        options_.loop->setRouting(false); // keep the analog send and return connected before streaming
        options_.loop->setLimiter(true);
    }
    callback_ = &callback;
    callback.prepare(format_);
    quit_.store(false, std::memory_order_release);
    lost_.store(false, std::memory_order_release);
    phonesOutput_.reset();
    if (options_.diagnostics || ! options_.pcmTraceDirectory.empty())
        trace_ = std::make_unique<CodecTrace>(format_.periodFrames, ! options_.pcmTraceDirectory.empty());
    if (options_.lockMemory)
        (void) base::os::lockCurrentMemory();
    timing_ = {};
    mainErrors_ = recoveries_ = recoveryAttempts_ = 0;
    lastMainError_ = 0;
    lastRecoveryNs_ = 0;
    for (auto* p : {main_.get(), phones_.get(), send_.get(), lineIn_.get(), return_.get()})
        if (p != nullptr)
        {
            p->counts = {};
            p->repairing.store(false);
            p->faultsSinceTransfer = p->repairAttempts = p->reopens = 0;
            p->retryAt = p->retryDelay = 0;
        }
    sendHealthy_ = returnHealthy_ = loopUsed_ = true;
    loopRests_ = loopRestPeriods_ = 0;
    loopRest_.reset(send_ ? static_cast<int>(send_->bufferFrames) / format_.periodFrames : 0);
    groupWork_.store(Idle);
    using base::threads::Role;
    auto worker = base::threads::spawn(map_, Role::Worker, [this] { repairLoop(); }, "codec-repair");
    if (! worker)
        return base::Result<void>::failure("The codec repair thread cannot start", worker.error().detail);
    repairThread_ = std::move(worker.value());
    const auto role = map_[Role::Audio];
    auto t = base::threads::spawn(
        map_, Role::Audio, [this] { run(); }, "audio",
        [this, role](const base::os::Applied& applied)
        {
            callback_->audioThreadReady(role.cores == (1u << 1) && applied.pinned && applied.realtime &&
                                        applied.priority == role.priority);
        });
    if (! t)
    {
        quit_.store(true, std::memory_order_release);
        wakeRepair();
        repairThread_.join();
        return base::Result<void>::failure("The audio thread cannot start", t.error().detail);
    }
    thread_ = std::move(t.value());
    return {};
}

void CodecGroup::stop()
{
    if (! thread_.joinable())
        return;
    quit_.store(true, std::memory_order_release);
    wakeRepair();
    thread_.join();
    repairThread_.join();
    // Stop DMA before diagnostics can block on the log or USB storage.
    for (auto* p : {return_.get(), send_.get(), lineIn_.get(), phones_.get(), main_.get()})
        if (p != nullptr && p->pcm != nullptr)
        {
            if (p->repairing.load(std::memory_order_relaxed))
                p->close();
            else
            {
                snd_pcm_drop(p->pcm);
                // A stream that rested ignores its underruns. The same handle may start again, so take that back.
                if (loopRest_.resting() && (p == send_.get() || p == return_.get()) && p->stopAt(p->bufferFrames) < 0)
                    p->close();
            }
        }
    if (options_.diagnostics)
    {
        reportTiming();
        trace_->report();
    }
    if (trace_ && ! options_.pcmTraceDirectory.empty() && ! trace_->save(options_.pcmTraceDirectory, options_.map))
        APP_LOG_WARN("audio", "Could not finish PCM trace in %s", options_.pcmTraceDirectory.c_str());
    trace_.reset();
    if (options_.diagnostics || mainErrors_ > 0 || auxOpenErrors_ > 0)
        APP_LOG_INFO("audio", "MAIN recovery: errors=%llu attempts=%llu resumed=%llu last_error=%d aux_open_errors=%llu",
                     static_cast<unsigned long long>(mainErrors_), static_cast<unsigned long long>(recoveryAttempts_),
                     static_cast<unsigned long long>(recoveries_), lastMainError_,
                     static_cast<unsigned long long>(auxOpenErrors_));
}

void CodecGroup::wakeRepair() noexcept
{
    repairEpoch_.fetch_add(1, std::memory_order_release);
    base::os::wakeOne(repairEpoch_);
}

void CodecGroup::requestRepair(Pcm& p) noexcept
{
    p.faultsSinceTransfer = 0;
    p.repairing.store(true, std::memory_order_release);
    wakeRepair();
}

int CodecGroup::serviceGroup(GroupWork work) noexcept
{
    // MAIN is already stopped. The same worker that owns a lost auxiliary serializes group close/open.
    const auto deadline = base::os::monotonicNs() + 2'000'000'000;
    groupWork_.store(work, std::memory_order_release);
    wakeRepair();
    while (groupWork_.load(std::memory_order_acquire) != Idle)
    {
        if (quit_.load(std::memory_order_acquire))
            return -ECANCELED;
        if (base::os::monotonicNs() >= deadline)
            return -ETIMEDOUT; // worker still owns the handles; only stop/join may take them back
        base::os::waitWhileEqual(groupWork_, work, 5'000'000);
    }
    return groupResult_;
}

void CodecGroup::repairLoop() noexcept
{
    while (! quit_.load(std::memory_order_acquire))
    {
        const auto epoch = repairEpoch_.load(std::memory_order_acquire);
        if (quit_.load(std::memory_order_acquire))
            break;
        const auto group = groupWork_.load(std::memory_order_acquire);
        if (group != Idle)
        {
            closeStreams();
            groupResult_ = group == Reopen ? openStreams() : 0;
            for (auto* p : {phones_.get(), lineIn_.get(), send_.get(), return_.get()})
                if (p)
                {
                    p->faultsSinceTransfer = 0;
                    p->repairing.store(false, std::memory_order_release);
                }
            groupWork_.store(Idle, std::memory_order_release);
            base::os::wakeOne(groupWork_);
            continue;
        }
        std::int64_t next = 0;
        for (auto* p : {phones_.get(), lineIn_.get(), send_.get(), return_.get()})
        {
            if (! p || ! p->repairing.load(std::memory_order_acquire))
                continue;
            const auto now = base::os::monotonicNs();
            if (now >= p->retryAt)
            {
                p->close();
                ++p->repairAttempts;
                const int err =
                    p->open(static_cast<unsigned long>(format_.periodFrames), static_cast<unsigned>(format_.periods));
                // Keep the backoff through short-lived successful opens.
                if (now - p->retryAt > 10'000'000'000LL || p->retryDelay == 0)
                    p->retryDelay = 100'000'000;
                else
                    p->retryDelay = std::min<std::int64_t>(5'000'000'000LL, 2 * p->retryDelay);
                p->retryAt = base::os::monotonicNs() + p->retryDelay;
                if (err >= 0)
                {
                    ++p->reopens;
                    p->restart = true; // prime/start on the next service of this route
                    p->repairing.store(false, std::memory_order_release);
                    continue;
                }
                p->close();
            }
            if (next == 0 || p->retryAt < next)
                next = p->retryAt;
        }
        const auto wait = next ? std::max<std::int64_t>(0, next - base::os::monotonicNs()) : -1;
        base::os::waitWhileEqual(repairEpoch_, epoch, wait);
    }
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
    // silence or its output drops until the route worker can reattach it.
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
        {
            if (trace_)
                trace_->accepted(p.route, silence_.data(), static_cast<unsigned>(n), true);
            remaining -= static_cast<snd_pcm_uframes_t>(n);
        }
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
    for (auto* p : {phones_.get(), send_.get(), lineIn_.get(), return_.get()})
        if (p != nullptr)
        {
            if (! p->restart)
                p->restart = p->start() < 0;
            if (p->restart && trace_)
                trace_->fault(p->route);
        }
    if (send_ && send_->restart)
        sendHealthy_ = false;
    return 0;
}

// early: the ring filled so recently that it cannot have room yet, so wait before the first try.
int CodecGroup::writeMain(bool early) noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    snd_pcm_uframes_t done = 0;
    std::int64_t stallDeadline = 0;
    bool wokeReady = false;
    while (done < period)
    {
        if (quit_.load(std::memory_order_acquire))
            return -ECANCELED;
        snd_pcm_sframes_t n = -EAGAIN;
        if (! early)
            n = snd_pcm_writei(main_->pcm, tdm_.data() + done * boards::kMainPcmChannels, period - done);
        early = false;
        if (n > 0)
        {
            if (trace_)
                trace_->accepted(CodecRoute::Main, tdm_.data() + done * boards::kMainPcmChannels,
                                 static_cast<unsigned>(n));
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
    if (p.repairing.load(std::memory_order_acquire))
        return false;
    if (p.pcm == nullptr || (p.restart && (starting || primePlayback(p) < 0)))
    {
        if (! starting && (p.pcm == nullptr || p.recordTransferFault()))
            requestRepair(p);
        return false;
    }
    auto n = snd_pcm_writei(p.pcm, bytes, period);
    if (n > 0 && trace_)
        trace_->accepted(p.route, bytes, static_cast<unsigned>(n));
    if (n > 0 && static_cast<snd_pcm_uframes_t>(n) < period)
    {
        // Try the tail once without waiting or queuing audio ahead of the next MAIN period.
        const auto written = static_cast<snd_pcm_uframes_t>(n);
        const auto tail = snd_pcm_writei(p.pcm, bytes + 2 * written, period - written);
        const auto accepted = static_cast<snd_pcm_uframes_t>(std::max<snd_pcm_sframes_t>(0, tail));
        if (accepted && trace_)
            trace_->accepted(p.route, bytes + 2 * written, static_cast<unsigned>(accepted));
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
        if (! p.restart)
            p.faultsSinceTransfer = 0;
        else if (! starting && p.recordTransferFault())
        {
            requestRepair(p);
            return false;
        }
        return ! p.restart;
    }
    // Auxiliary outputs never wait. An underrun is re-primed on the following period.
    p.counts.wouldBlock += n == -EAGAIN || n == 0;
    p.counts.xruns += n == -EPIPE;
    p.counts.suspends += n == -ESTRPIPE;
    const bool xrun = n == -EPIPE || n == -ESTRPIPE;
    const bool fault = n < 0 && n != -EAGAIN && n != -EINTR;
    p.counts.otherWriteErrors += fault && ! xrun;
    p.restart = p.restart || starting || xrun;
    if (! starting && fault && p.recordTransferFault())
        requestRepair(p);
    return false;
}

// Let both filter streams run on over the silence in their rings, with no underrun or overrun in the meantime.
void CodecGroup::beginLoopRest() noexcept
{
    // A failed write may have handed the stream to the repair thread: leave both alone and count again.
    const bool failed =
        sendHealthy_ && (send_->stopAt(send_->boundary) < 0 || return_->stopAt(return_->boundary) < 0);
    if (failed)
        endLoopRest();
    if (failed || ! sendHealthy_)
    {
        loopRest_.reset(static_cast<int>(send_->bufferFrames) / format_.periodFrames);
        return;
    }
    ++loopRests_;
    // The engine reads silence from the return until it is served again.
    for (int side = 2; side < 4; ++side)
    {
        std::fill_n(buffers_.input(side), format_.periodFrames, 0.0f);
        lastCap_[static_cast<std::size_t>(side)] = 0.0f;
    }
    return_->fadeIn = true;
}

// Move each stream past the periods it missed, then watch for underruns again. A stream that cannot do either is
// restarted like any other fault.
void CodecGroup::endLoopRest() noexcept
{
    const auto resume = [this](Pcm& p, int missed)
    {
        const auto frames = static_cast<snd_pcm_sframes_t>(missed) * format_.periodFrames;
        if ((frames != 0 && snd_pcm_forward(p.pcm, static_cast<snd_pcm_uframes_t>(frames)) != frames) ||
            p.stopAt(p.bufferFrames) < 0)
        {
            snd_pcm_drop(p.pcm); // it still runs, and a running stream cannot be prepared again
            p.restart = true;
            ++p.counts.xruns;
        }
    };
    resume(*send_, loopRest_.missedWrites());
    resume(*return_, loopRest_.missedReads());
}

void CodecGroup::writeLoop(bool starting) noexcept
{
    using Step = io::LoopRest::Step;
    auto step = Step::Serve;
    if (options_.loopRest && ! starting && return_)
    {
        const bool silent = ! loopUsed_ && (loopRest_.resting() ||
                                            std::all_of(sendBytes_.begin(), sendBytes_.end(),
                                                        [](std::int32_t word) { return word == 0; }));
        step = loopRest_.next(silent, sendHealthy_ && returnHealthy_);
    }
    if (step == Step::Rest)
    {
        ++loopRestPeriods_;
        return;
    }
    if (step == Step::Leave)
        endLoopRest();
    sendHealthy_ = writeAux(*send_, sendBytes_.data(), starting);
    send_->counts.drops += ! sendHealthy_;
    if (! sendHealthy_ && trace_)
        trace_->fault(CodecRoute::Send);
    if (step == Step::Enter)
        beginLoopRest();
}

int CodecGroup::writePeriod(bool starting, std::int64_t periodStart, bool early) noexcept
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
    const int e = writeMain(early && ! starting);
    const auto auxStart = options_.diagnostics ? base::os::monotonicNs() : 0;
    if (options_.diagnostics)
    {
        timing_.mainWrite.add(auxStart - writeStart);
        trace_->current.mainNs += auxStart - writeStart;
    }
    if (e < 0)
        return e;
    if (phones_)
    {
        if (! writeAux(*phones_, phonesBytes_.data(), starting))
        {
            ++phones_->counts.drops;
            if (trace_)
                trace_->fault(CodecRoute::Phones);
        }
    }
    if (send_)
        writeLoop(starting);
    if (options_.diagnostics)
    {
        const auto ns = base::os::monotonicNs() - auxStart;
        timing_.auxWrite.add(ns);
        trace_->current.auxNs += ns;
    }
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

    // The filter loop starts again with the group, whether it rested or not.
    if (send_)
        loopRest_.reset(static_cast<int>(send_->bufferFrames) / format_.periodFrames);
    // Reopen the codec group after a MAIN fault. Preparing the same handle can leave DMA
    // at the position where it stopped, causing another underrun as soon as MAIN starts.
    // Restart behind a silence prefill and retry the whole packed period on the new handles.
    for (int attempt = 0; attempt < 3 && ! quit_.load(std::memory_order_acquire); ++attempt)
    {
        if (attempt > 0 || (lastRecoveryNs_ != 0 && base::os::monotonicNs() - lastRecoveryNs_ < 100'000'000))
        {
            if (const int closed = serviceGroup(Close); closed < 0)
            {
                lastMainError_ = closed;
                return false;
            }
            base::os::sleepForNs(20'000'000);
        }
        if (quit_.load(std::memory_order_acquire))
            break;
        ++recoveryAttempts_;
        int e = serviceGroup(Reopen);
        if (e == -ETIMEDOUT || e == -ECANCELED)
        {
            lastMainError_ = e;
            return false;
        }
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
    (void)serviceGroup(Close);
    return false;
}

bool CodecGroup::readCapture(Pcm& p, std::int32_t* bytes, int firstInput, float gain) noexcept
{
    const auto period = static_cast<snd_pcm_sframes_t>(format_.periodFrames);
    const bool owned = ! p.repairing.load(std::memory_order_acquire);
    snd_pcm_t* pcm = owned ? p.pcm : nullptr;
    if (pcm != nullptr && p.restart)
        p.restartCapture();
    auto avail = pcm != nullptr && ! p.restart ? snd_pcm_avail_update(pcm) : 0;
    snd_pcm_sframes_t skipped = 0;
    if (avail > 2 * period)
    {
        skipped = snd_pcm_forward(pcm, static_cast<snd_pcm_uframes_t>(avail - 2 * period));
        // Some ALSA plugins cannot forward. Still try the normal read in that case.
        if (skipped > 0)
        {
            p.counts.skippedFrames += static_cast<std::uint64_t>(skipped);
            if (trace_)
                trace_->fault(p.route);
        }
    }
    auto n = avail >= period ? snd_pcm_readi(pcm, bytes, static_cast<snd_pcm_uframes_t>(period))
                             : std::min<snd_pcm_sframes_t>(avail, 0);
    if (n > 0 && trace_)
        trace_->accepted(p.route, bytes, static_cast<unsigned>(n));
    auto error = std::min<snd_pcm_sframes_t>(n, 0);
    if (n > 0 && n < period)
    {
        // One nonblocking retry can complete the block. Keep any samples already captured.
        const auto tail = snd_pcm_readi(pcm, bytes + 2 * n, static_cast<snd_pcm_uframes_t>(period - n));
        if (tail > 0 && trace_)
            trace_->accepted(p.route, bytes + 2 * n, static_cast<unsigned>(tail));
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
        p.faultsSinceTransfer = 0;
        return skipped <= 0;
    }

    if (owned)
    {
        const bool xrun = error == -EPIPE || error == -ESTRPIPE;
        p.counts.xruns += error == -EPIPE;
        p.counts.suspends += error == -ESTRPIPE;
        const bool fault = error < 0 && error != -EAGAIN && error != -EINTR;
        if (pcm == nullptr || ((fault || p.restart) && p.recordTransferFault()))
            requestRepair(p);
        else if (xrun)
            p.restartCapture();
    }
    if (trace_)
        trace_->fault(p.route);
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
    return false;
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
    trace_->current.queued = static_cast<long>(queued);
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
    char faults[512]; // nine 20-digit counts and their names fit
    describePageFaults(timing_.pageFaults, faults, sizeof faults);
    APP_LOG_INFO("audio", "audio thread page faults: %s", faults);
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
                              "gaps=%llu overruns=%llu suspends=%llu skipped_frames=%llu fallback_starts=%llu",
                     route, p->pcm != nullptr, p->bufferFrames, c.starts, c.localRestarts, c.startErrors,
                     c.gaps, c.xruns, c.suspends, c.skippedFrames, c.fallbackStarts);
    };
    capture("LINE IN", lineIn_.get());
    capture("FILTER RETURN", return_.get());
    if (options_.loopRest)
        APP_LOG_INFO("audio", "FILTER loop rests=%llu periods=%llu", static_cast<unsigned long long>(loopRests_),
                     static_cast<unsigned long long>(loopRestPeriods_));
    for (auto* p : {phones_.get(), send_.get(), lineIn_.get(), return_.get()})
        if (p && p->repairAttempts)
            APP_LOG_INFO("audio", "%s %s repair attempts=%u reopens=%u", p->name.c_str(),
                         p->stream == SND_PCM_STREAM_PLAYBACK ? "playback" : "capture", p->repairAttempts, p->reopens);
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
    if (options_.diagnostics) // the start: the thread's own start-up and the priming come before it
    {
        const auto faults = base::os::threadPageFaults();
        timing_.pageFaults.sample(faults.minor, faults.major);
    }
    bool started = false;
    const int frames = format_.periodFrames;
    std::array<const float*, 2 * io::kTdmPairs> logical {};
    for (int c = 0; c < 2 * io::kTdmPairs; ++c)
        logical[static_cast<std::size_t>(c)] = buffers_.output(c);
    auto* dither = options_.dither ? &dither_ : nullptr;
    std::uint64_t index = 0;
    std::int64_t wake = base::os::monotonicNs();
    bool recovered = false; // the last period's write failed and the group was reopened: time was lost
    // A period's length for the load meter, at the device's rate, worked out once.
    const auto rate = static_cast<std::int64_t>(format_.rate > 0.0 ? format_.rate : 44100.0);
    const std::int64_t periodNs = static_cast<std::int64_t>(frames) * 1'000'000'000 / rate;
    while (! quit_.load(std::memory_order_acquire))
    {
        const auto periodStart = options_.diagnostics ? base::os::monotonicNs() : 0;
        const auto cpuStart = options_.diagnostics ? base::os::threadCpuNs() : -1;
        // Capture starts after the first playback period is in the ring.
        if (! started)
            buffers_.clearInputs();
        if (started && lineIn_)
            readCapture(*lineIn_, lineBytes_.data(), 0, 1.0f);
        auto periodIo = buffers_.io(index, wake);
        periodIo.discontinuity = recovered;
        recovered = false;
        if (started && return_ && ! loopRest_.resting())
        {
            returnHealthy_ = readCapture(*return_, returnBytes_.data(), 2, options_.returnGain);
            periodIo.filterTransportHealthy = returnHealthy_ && sendHealthy_;
        }
        // The audio callback fills every output sample.
        const std::int64_t begin = base::os::monotonicNs();
        {
            const base::rt::ScopedRealtimeThread realtime;
            callback_->process(periodIo);
        }
        const auto packedStart = base::os::monotonicNs();
        const auto spent = packedStart - begin;
        // The DAC outputs use negative sample polarity. The filter send keeps the engine polarity.
        io::packTdm(logical, frames, options_.map, -options_.mainGain, tdm_.data(), dither);
        if (phones_)
            phonesOutput_.pack(buffers_.output(io::kPhonesFirst), buffers_.output(io::kPhonesFirst + 1), frames,
                               -options_.phonesGain, phonesBytes_.data(), dither);
        loopUsed_ = ! options_.loopRest || callback_->filterLoopInUse();
        if (send_ && (loopUsed_ || ! loopRest_.resting()))
            io::packS24(buffers_.output(io::kSendFirst), buffers_.output(io::kSendFirst + 1), frames,
                        options_.sendGain, sendBytes_.data(), dither);
        if (options_.diagnostics)
        {
            const auto ready = base::os::monotonicNs();
            trace_->current.captureNs = begin - periodStart;
            trace_->current.renderNs = spent;
            trace_->current.packNs = ready - packedStart;
            timing_.capture.add(begin - periodStart);
            timing_.callback.add(spent);
            timing_.packing.add(ready - packedStart);
        }

        // The last write filled MAIN's ring. Half a period later there is no room yet.
        const bool early = packedStart - wake < periodNs / 2;
        const int e = startupStatus < 0 ? startupStatus : writePeriod(! started, periodStart, early);
        bool lost = false;
        if (e < 0)
        {
            if (quit_.load(std::memory_order_acquire))
                break;
            if (trace_)
            {
                trace_->fault(CodecRoute::Main);
                trace_->retry = true;
            }
            if (! recoverPeriod(e))
            {
                if (quit_.load(std::memory_order_acquire))
                    break;
                lost = true;
            }
            else
                recovered = true;
        }
        if (trace_)
        {
            if (options_.diagnostics)
            {
                const auto cpuEnd = base::os::threadCpuNs();
                trace_->current.cpuNs = cpuStart >= 0 && cpuEnd >= cpuStart ? cpuEnd - cpuStart : -1;
                const auto faults = base::os::threadPageFaults();
                const bool counting = timing_.pageFaults.started(); // else this reading is the start
                const auto period = timing_.pageFaults.sample(faults.minor, faults.major);
                const bool measured = counting && faults.minor >= 0 && faults.major >= 0;
                trace_->current.pageMinor = measured ? static_cast<std::int64_t>(period.minor) : -1;
                trace_->current.pageMajor = measured ? static_cast<std::int64_t>(period.major) : -1;
                trace_->current.elapsedNs = base::os::monotonicNs() - periodStart;
            }
            trace_->retry = false;
            trace_->finishPeriod();
        }
        if (lost)
        {
            lost_.store(true, std::memory_order_release);
            callback_->stopped();
            return;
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
