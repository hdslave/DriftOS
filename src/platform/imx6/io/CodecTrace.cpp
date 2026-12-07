#include "platform/imx6/io/CodecTrace.h"

#include "base/Log.h"
#include "base/rt/TimingHistogram.h"
#include "platform/shared/audio/WavWriter.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace platform::imx6
{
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
        if ((current.faults & (1u << r)) && first_[r].count == 0)
        {
            auto& snapshot = first_[r];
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
        for (unsigned i = 0; i < first_[r].count; ++i)
        {
            const auto& p = first_[r].periods[i];
            APP_LOG_INFO("audio",
                         "glitch %s period=%llu capture_us=%llu render_us=%llu pack_us=%llu "
                         "main_us=%llu aux_us=%llu queued=%ld fault_mask=%u",
                         names[r], static_cast<unsigned long long>(p.index),
                         static_cast<unsigned long long>(us(p.captureNs)),
                         static_cast<unsigned long long>(us(p.renderNs)), static_cast<unsigned long long>(us(p.packNs)),
                         static_cast<unsigned long long>(us(p.mainNs)), static_cast<unsigned long long>(us(p.auxNs)),
                         p.queued, p.faults);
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
    std::vector<std::int16_t> main(stride_ / 4);
    std::vector<float> aux(stride_ / 4);
    for (unsigned i = 0; i < used_; ++i)
    {
        const auto slot = (next_ + chunks_.size() - used_ + i) % chunks_.size();
        const auto& c = chunks_[slot];
        const auto route = static_cast<unsigned>(c.route);
        auto& w = wav[route];
        const bool isMain = c.route == CodecRoute::Main;
        if (! w.isOpen() && ! w.open(dir + "/" + names[route] + ".wav", 44100, 2,
                                     isMain ? shared::WavSampleFormat::Pcm16 : shared::WavSampleFormat::Pcm24))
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
                    std::int16_t value = 0;
                    if (s >= 0 && s < boards::kMainPcmChannels)
                        std::memcpy(&value, data + 32 * f + 2 * static_cast<unsigned>(s), sizeof value);
                    return value;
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
        if (first_[r].count)
            index << "# first_fault " << names[r] << ' ' << first_[r].periods[first_[r].count - 1].index << '\n';
    index.close();
    if (! index)
        return false;
    APP_LOG_INFO("audio", "PCM trace %s trigger_period=%lld history_chunks_evicted=%llu recorder_overflow_frames=%llu",
                 dir.c_str(), stopAfter_ ? static_cast<long long>(stopAfter_ - 8) : -1LL,
                 static_cast<unsigned long long>(overwritten_), static_cast<unsigned long long>(overflowFrames_));
    return true;
}
} // namespace platform::imx6
