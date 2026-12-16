#include "platform/imx6/io/CodecTrace.h"

#include "base/Log.h"
#include "base/rt/TimingHistogram.h"
#include "platform/shared/audio/WavWriter.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace platform::imx6
{
void describePageFaults(const base::rt::FaultTally& faults, char* out, std::size_t size) noexcept
{
    if (size == 0)
        return;
    if (! faults.started())
    {
        std::snprintf(out, size, "unavailable");
        return;
    }
    std::snprintf(out, size,
                  "before_loop_minor=%llu before_loop_major=%llu periods=%llu minor=%llu major=%llu "
                  "periods_with_minor=%llu periods_with_major=%llu max_minor_per_period=%llu max_major_per_period=%llu",
                  static_cast<unsigned long long>(faults.before().minor),
                  static_cast<unsigned long long>(faults.before().major),
                  static_cast<unsigned long long>(faults.periods()),
                  static_cast<unsigned long long>(faults.total().minor),
                  static_cast<unsigned long long>(faults.total().major),
                  static_cast<unsigned long long>(faults.periodsWithMinor()),
                  static_cast<unsigned long long>(faults.periodsWithMajor()),
                  static_cast<unsigned long long>(faults.mostInOnePeriod().minor),
                  static_cast<unsigned long long>(faults.mostInOnePeriod().major));
}

namespace
{
constexpr std::array<const char*, 5> names{"MAIN", "PHONES", "FILTER-SEND", "LINE-IN", "FILTER-RETURN"};
}

CodecTrace::CodecTrace(int frames, bool capturePcm) : stride_(static_cast<unsigned>(frames) * 8)
{
    if (capturePcm)
    {
        const auto slots = std::clamp(65536 / frames, 32, 1024);
        chunks_.resize(static_cast<unsigned>(slots));
        words_.resize(chunks_.size() * stride_);
    }
}

void CodecTrace::fault(CodecRoute route) noexcept
{
    current.faults |= 1u << static_cast<unsigned>(route);
    if (! chunks_.empty() && stopAfter_ == 0)
    {
        stopAfter_ = current.index + 8;
        // Reserve at least half the ring for the lead-in even if ALSA accepts tiny fragments.
        roomAfterFault_ =
            static_cast<unsigned>(chunks_.size()) - std::min(used_, static_cast<unsigned>(chunks_.size() / 2));
    }
}

void CodecTrace::finishPeriod() noexcept
{
    recent_[cursor_] = current;
    cursor_ = (cursor_ + 1) % kHistory;
    count_ = std::min(count_ + 1, kHistory);
    for (unsigned r = 0; current.faults && r < kRoutes; ++r)
    {
        if ((current.faults & (1u << r)) == 0)
            continue;
        auto& log = incidents_[r];
        if (log.count && current.index - log.lastPeriod < kHistory)
        {
            ++log.suppressed; // no overlapping windows for the same route
            continue;
        }
        auto& snapshot = log.windows[log.count == 0 ? 0 : log.next];
        if (log.count != 0)
            log.next = 1 + log.next % (RouteIncidents::kCapacity - 1);
        if (log.count < RouteIncidents::kCapacity)
            ++log.count;
        else
            ++log.overwritten;
        log.lastPeriod = current.index;
        snapshot.count = count_;
        for (unsigned i = 0; i < count_; ++i)
            snapshot.periods[i] = recent_[(cursor_ + kHistory - count_ + i) % kHistory];
    }
    const auto nextPeriod = current.index + 1;
    current = {};
    current.index = nextPeriod;
}

void CodecTrace::accepted(CodecRoute route, const void* bytes, unsigned frames, bool prime) noexcept
{
    if (chunks_.empty() || (stopAfter_ && current.index > stopAfter_))
        return;
    if (stopAfter_ && roomAfterFault_ == 0)
    {
        overflowFrames_ += frames;
        return;
    }
    if (stopAfter_)
        --roomAfterFault_;
    const unsigned width = route == CodecRoute::Main ? 32 : 8;
    std::memcpy(words_.data() + next_ * stride_, bytes, frames * width);
    chunks_[next_] = {current.index, route, frames, prime, retry};
    if (++next_ == chunks_.size())
        next_ = 0;
    if (used_ < chunks_.size())
        ++used_;
    else
        ++overwritten_;
}

void CodecTrace::report() const
{
    const auto us = base::rt::TimingHistogram::microseconds;
    for (unsigned r = 0; r < kRoutes; ++r)
    {
        const auto& log = incidents_[r];
        if (log.count == 0)
            continue;
        APP_LOG_INFO("audio", "glitch %s windows=%u suppressed=%llu overwritten=%llu", names[r], log.count,
                     static_cast<unsigned long long>(log.suppressed), static_cast<unsigned long long>(log.overwritten));
        for (unsigned w = 0; w < log.count; ++w)
        {
            const auto& incident = log.chronological(w);
            for (unsigned i = 0; i < incident.count; ++i)
            {
                const auto& p = incident.periods[i];
                APP_LOG_INFO(
                    "audio",
                    "glitch %s period=%llu capture_us=%llu render_us=%llu pack_us=%llu "
                    "main_us=%llu aux_us=%llu queued=%ld fault_mask=%u wall_us=%llu cpu_us=%lld page_minor=%lld "
                    "page_major=%lld",
                    names[r], static_cast<unsigned long long>(p.index),
                    static_cast<unsigned long long>(us(p.captureNs)), static_cast<unsigned long long>(us(p.renderNs)),
                    static_cast<unsigned long long>(us(p.packNs)), static_cast<unsigned long long>(us(p.mainNs)),
                    static_cast<unsigned long long>(us(p.auxNs)), p.queued, p.faults,
                    static_cast<unsigned long long>(us(p.elapsedNs)),
                    p.cpuNs < 0 ? -1LL : static_cast<long long>(us(p.cpuNs)),
                    static_cast<long long>(p.pageMinor), static_cast<long long>(p.pageMajor));
            }
        }
    }
}

bool CodecTrace::save(const std::string& parent, const boards::TdmMap& map) const
{
    std::string dir = parent + "/codec-trace-XXXXXX";
    if (! ::mkdtemp(dir.data()))
        return false;
    std::ofstream index(dir + "/periods.tsv");
    index << "period\troute\tfirst_wav_frame\taccepted_frames\tprime\tmain_retry\n";
    std::array<shared::WavWriter, kRoutes> wav;
    std::vector<std::int32_t> main(stride_ / 4);
    std::vector<float> aux(stride_ / 4);
    for (unsigned i = 0; i < used_; ++i)
    {
        const auto slot = (next_ + chunks_.size() - used_ + i) % chunks_.size();
        const auto& c = chunks_[slot];
        const auto route = static_cast<unsigned>(c.route);
        auto& w = wav[route];
        const bool isMain = c.route == CodecRoute::Main;
        if (! w.isOpen() && ! w.open(dir + "/" + names[route] + ".wav", 44100, 2,
                                     isMain ? shared::WavSampleFormat::Pcm32 : shared::WavSampleFormat::Pcm24))
            return false;
        index << c.period << '\t' << names[route] << '\t' << w.frames() << '\t' << c.frames << '\t' << c.prime << '\t'
              << c.retry << '\n';
        const auto* src = words_.data() + slot * stride_;
        if (isMain)
        {
            // Copy just the mapped MAIN pair from the accepted sixteen-slot hardware frame.
            const auto* data = reinterpret_cast<const unsigned char*>(src);
            for (unsigned f = 0; f < c.frames; ++f)
            {
                const auto channel = [&](int s)
                {
                    if (s < 0 || s >= boards::kMainPcmChannels)
                        return std::int32_t{0};
                    const auto* at = data + 32 * f + 2 * static_cast<unsigned>(s);
                    std::uint16_t hi, lo = 0;
                    std::memcpy(&hi, at, sizeof hi);
                    // Even slots start physical DAC words. An explicit odd-slot channel has just its upper half.
                    if (s % 2 == 0)
                        std::memcpy(&lo, at + sizeof hi, sizeof lo);
                    return std::bit_cast<std::int32_t>((static_cast<std::uint32_t>(hi) << 16) | lo);
                };
                main[2 * f] = channel(map[0].left);
                main[2 * f + 1] = channel(map[0].right);
            }
            if (! w.write(std::span(main).first(2 * c.frames)))
                return false;
        }
        else
        {
            for (unsigned j = 0; j < 2 * c.frames; ++j)
            {
                const int raw = src[j] & 0xffffff;
                aux[j] = static_cast<float>((raw ^ 0x800000) - 0x800000) / 8388608.0f;
            }
            if (! w.write(std::span(aux).first(2 * c.frames)))
                return false;
        }
    }
    for (auto& w : wav)
        if (! w.close())
            return false;
    index << "# trigger_period=" << (stopAfter_ ? static_cast<long long>(stopAfter_ - 8) : -1LL)
          << " history_chunks_evicted=" << overwritten_ << " recorder_overflow_frames=" << overflowFrames_ << '\n';
    for (unsigned r = 0; r < kRoutes; ++r)
    {
        const auto& log = incidents_[r];
        for (unsigned w = 0; w < log.count; ++w)
        {
            const auto& incident = log.chronological(w);
            index << (w == 0 ? "# first_fault " : "# repeat_fault ") << names[r] << ' '
                  << incident.periods[incident.count - 1].index << '\n';
        }
        if (log.count)
            index << "# fault_windows " << names[r] << " suppressed=" << log.suppressed
                  << " overwritten=" << log.overwritten << '\n';
    }
    index.close();
    if (! index)
        return false;
    APP_LOG_INFO("audio", "PCM trace %s trigger_period=%lld history_chunks_evicted=%llu recorder_overflow_frames=%llu",
                 dir.c_str(), stopAfter_ ? static_cast<long long>(stopAfter_ - 8) : -1LL,
                 static_cast<unsigned long long>(overwritten_), static_cast<unsigned long long>(overflowFrames_));
    return true;
}
} // namespace platform::imx6
