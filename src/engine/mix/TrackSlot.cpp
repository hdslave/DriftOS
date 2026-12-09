#include "engine/mix/TrackSlot.h"

#include "base/os/Time.h"
#include "base/rt/TimingHistogram.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/mix/Xfader.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/sources/SourceBank.h"

#include <algorithm>

namespace engine::mix
{
// The track's source into its block; true = the block holds audio for the strip.
bool TrackSlots::renderSource(std::size_t t) noexcept
{
    auto& blk = b_->track[t];
    bool on = sources_ != nullptr &&
              sources_->render(static_cast<int>(t), b_->inputs.data(), static_cast<int>(b_->inputs.size()), blk.l, blk.r);
    if (! on && ((fx_ != nullptr && fx_->insertRings(static_cast<int>(t))) || ((keepAlive_ >> t) & 1u) != 0))
    {
        blk.clear(); // the inserts still ring, or the analog filter's return sounds: they run on silence
        on = true;
    }
    track_[t].active = on;
    return on;
}

void TrackSlots::renderTrack(int track) noexcept
{
    const auto t = static_cast<std::size_t>(track & (kTracks - 1));
    const auto start = track == measureTrack_ ? base::os::monotonicNs() : 0;
    const bool on = renderSource(t);
    if (mixer_ != nullptr)
        mixer_->stripTrack(static_cast<int>(t), *b_, *hooks_, on);
    if (track == measureTrack_)
    {
        // The microseconds, held to 1 … 5000, without a 64-bit division on the audio thread.
        const auto sample = static_cast<unsigned>(std::clamp<std::uint64_t>(
            base::rt::TimingHistogram::microseconds(base::os::monotonicNs() - start), 1, 5000));
        auto& cost = track_[t].costUs;
        cost = cost == 0 ? sample : (3 * cost + sample + 3) / 4;
    }
}

void TrackSlots::job(void* self, std::uint32_t mask) noexcept
{
    auto* s = static_cast<TrackSlots*>(self);
    if (s->pairTracks_ && s->mixer_ != nullptr && s->hooks_->xfader != nullptr && s->hooks_->xfader->filters())
    {
        s->renderPaired(mask);
        return;
    }
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
        s->renderTrack(__builtin_ctz(m));
}

// The crossfader's high-pass is a recursive filter, so its cost is one sample waiting for the last; two tracks'
// filters side by side wait once for both (Xfader::processPair). A track whose high-pass runs is therefore held
// after its insert until the next such track of this thread's set is there, and the two go through the crossfader
// together. Each track still gets Mixer::stripTrack's steps in their order on its own block and state, so the
// result is the same bits. The track being timed is rendered on its own, and so is every track of the core 3
// helper, which takes its tracks one at a time (ForkJoin): pairs form among the calling thread's tracks.
void TrackSlots::renderPaired(std::uint32_t mask) noexcept
{
    Xfader& xf = *hooks_->xfader;
    Mixer::StripPass heldPass, pass;
    int held = -1;
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
    {
        const int track = __builtin_ctz(m);
        if (track == measureTrack_ || ! xf.filters(track))
        {
            renderTrack(track);
            continue;
        }
        const auto t = static_cast<std::size_t>(track);
        if (! mixer_->beginStrip(track, *b_, *hooks_, renderSource(t), pass))
            continue;
        if (held < 0)
        {
            held = track;
            heldPass = pass;
            continue;
        }
        auto& first = b_->track[static_cast<std::size_t>(held)];
        auto& second = b_->track[t];
        xf.processPair(held, first.l, first.r, track, second.l, second.r);
        mixer_->endStrip(held, *b_, heldPass);
        mixer_->endStrip(track, *b_, pass);
        held = -1;
    }
    if (held >= 0)
    {
        auto& blk = b_->track[static_cast<std::size_t>(held)];
        xf.process(held, blk.l, blk.r);
        mixer_->endStrip(held, *b_, heldPass);
    }
}

void TrackSlots::wakeHelper() noexcept
{
    if (split_ == HelperSplit::Adaptive && forkJoin_ != nullptr && previousHelper_ != 0)
        forkJoin_->wake();
}

bool TrackSlots::hostsPlugin(int track) noexcept
{
    if (sources_ != nullptr && (sources_->instrument(track) != nullptr || sources_->fadingInstruments(track) != 0 ||
                                sources_->type(track) == notes::TrackType::Plugin))
        return true;
    if (fx_ != nullptr)
        for (int slot = 0; slot < fxbank::kInsertUnits; ++slot)
            if (fx_->plugin(fxbank::insertSlot(track, slot)) != nullptr)
                return true;
    return false;
}

std::uint32_t TrackSlots::hostedTracks() noexcept
{
    std::uint32_t mask = 0;
    for (int track = 0; track < kTracks; ++track)
        mask |= hostsPlugin(track) ? 1u << track : 0u;
    return mask;
}

std::uint32_t TrackSlots::chooseHelperTracks() noexcept
{
    constexpr unsigned kNewTrackUs = 20;
    constexpr unsigned kMinimumWorkUs = 70;
    constexpr unsigned kHandoffUs = 15;
    constexpr unsigned kRebalanceUs = 10;
    std::array<unsigned, kTracks> weights {};
    std::array<int, kTracks> order {};
    unsigned total = 0, caller = 0, helper = kHandoffUs, oldHelper = kHandoffUs;
    std::uint32_t eligible = 0;
    int count = 0;
    for (int track = 0; track < kTracks; ++track)
    {
        const auto i = static_cast<std::size_t>(track);
        const auto bit = 1u << track;
        const bool hosted = hostsPlugin(track);
        const bool busy = hosted || (keepAlive_ & bit) != 0 ||
                          (sources_ != nullptr && (sources_->sounding(track) ||
                                                   sources_->sample(track).voice().hasPendingEvents() ||
                                                   sources_->sample(track).hasPendingStarts())) ||
                          (fx_ != nullptr && fx_->insertRings(track));
        if (! busy)
            continue;
        const auto weight = track_[i].costUs == 0 ? kNewTrackUs : track_[i].costUs;
        total += weight;
        weights[i] = weight;
        if ((serial_ & bit) != 0 || hosted)
        {
            caller += weight;
            continue;
        }
        eligible |= bit;
        order[static_cast<std::size_t>(count++)] = track;
        if ((previousHelper_ & bit) != 0)
            oldHelper += weight;
    }
    measureTrack_ = weights[static_cast<std::size_t>(nextMeasurement_)] == 0 ? -1 : nextMeasurement_;
    nextMeasurement_ = (nextMeasurement_ + 1) % kTracks;
    if (total < kMinimumWorkUs || eligible == 0)
        return 0;

    std::sort(order.begin(), order.begin() + count, [&weights](int a, int b)
              {
                  return weights[static_cast<std::size_t>(a)] > weights[static_cast<std::size_t>(b)];
              });
    std::uint32_t chosen = 0;
    for (int i = 0; i < count; ++i)
    {
        const int track = order[static_cast<std::size_t>(i)];
        const auto weight = weights[static_cast<std::size_t>(track)];
        if (helper < caller || (helper == caller && chosen == 0))
        {
            helper += weight;
            chosen |= 1u << track;
        }
        else
            caller += weight;
    }
    const auto best = std::max(caller, helper);
    if (best + kRebalanceUs >= total)
        return 0;
    const auto old = previousHelper_ & eligible;
    if (old != 0 && std::max(oldHelper, total - (oldHelper - kHandoffUs)) <= best + kRebalanceUs)
        return old;
    return chosen;
}

std::uint32_t TrackSlots::helperPart(std::uint32_t busy, std::uint32_t allowed) noexcept
{
    std::uint32_t part = 0;
    bool helperTurn = false; // the caller takes the first busy track: it would otherwise wait for the helper
    for (std::uint32_t m = busy & allowed; m != 0; m &= m - 1)
    {
        if (helperTurn)
            part |= m & (~m + 1u);
        helperTurn = ! helperTurn;
    }
    return part;
}

std::uint32_t TrackSlots::busyTracks() const noexcept
{
    std::uint32_t busy = keepAlive_;
    for (int t = 0; t < kTracks; ++t)
        if ((sources_ != nullptr && sources_->sounding(t)) || (fx_ != nullptr && fx_->insertRings(t)))
            busy |= 1u << t;
    return busy;
}

void TrackSlots::process(BlockBuffers& b, const Hooks& hooks) noexcept
{
    b_ = &b;
    hooks_ = &hooks;
    if (mixer_ != nullptr)
        mixer_->beginTracks(b);
    if (forkJoin_ != nullptr && forkJoin_->hasWorker())
    {
        std::uint32_t mask;
        if (split_ == HelperSplit::Adaptive)
            mask = chooseHelperTracks();
        else
        {
            const auto allowed = ~serial_ & ~hostedTracks();
            mask = split_ == HelperSplit::Alternating ? helperPart(busyTracks(), allowed) : helper_ & allowed;
        }
        previousHelper_ = mask;
        forkJoin_->run(&TrackSlots::job, this, kAllTracks & ~mask, mask);
    }
    else
        job(this, kAllTracks);
    measureTrack_ = -1;
    std::uint32_t active = 0;
    for (int t = 0; t < kTracks; ++t)
        active |= track_[static_cast<std::size_t>(t)].active ? 1u << t : 0u;
    b.activeTracks = active;
    if (mixer_ != nullptr)
        mixer_->endTracks(b);
}
} // namespace engine::mix
