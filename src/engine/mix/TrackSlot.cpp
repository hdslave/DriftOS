#include "engine/mix/TrackSlot.h"

#include "base/os/Time.h"
#include "base/rt/TimingHistogram.h"
#include "engine/fx/FxPlugin.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/mix/Xfader.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/sources/SourceBank.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace engine::mix
{
namespace
{
constexpr int kKeysPerTrack = 1 + sources::SourceBank::kFading + fxbank::kInsertUnits;
constexpr unsigned kMinimumWorkUs = 70; // adaptive: less busy work than this, with no plug-in: no fork
constexpr unsigned kNewTrackUs = 20;    // adaptive: a track not timed yet

constexpr unsigned knownCostUs(unsigned costUs) noexcept { return costUs == 0 ? kNewTrackUs : costUs; }
}

// The track's source into its block; true = the block holds audio for the strip.
bool TrackSlots::renderSource(std::size_t t, voice::LayerRead* layer) noexcept
{
    auto& blk = b_->track[t];
    bool on = sources_ != nullptr && sources_->render(static_cast<int>(t), b_->inputs.data(),
                                                     static_cast<int>(b_->inputs.size()), blk.l, blk.r, layer);
    if (! on)
    {
        // fillHooks has already visited all six slots. A null hook rules out a tail for this block.
        const bool insert = fx_ != nullptr && hooks_->insert[t] != nullptr;
        if (((keepAlive_ >> t) & 1u) != 0 || (insert && fx_->insertRings(static_cast<int>(t))))
        {
            blk.clear(); // an insert tail or the analog filter's return needs silence at the input
            on = true;
        }
        else if (insert)
            fx_->skipSilentInserts(static_cast<int>(t));
    }
    track_[t].active = on;
    return on;
}

void TrackSlots::renderTrack(int track, voice::LayerRead* layer) noexcept
{
    const auto t = static_cast<std::size_t>(track & (kTracks - 1));
    const auto bit = 1u << t;
    const bool timed = (measured_ & bit) != 0;
    const auto start = timed ? base::os::monotonicNs() : 0;
    const bool on = renderSource(t, layer);
    if (mixer_ != nullptr)
        mixer_->stripTrack(static_cast<int>(t), *b_, *hooks_, on);
    if (timed)
    {
        const auto ns = base::os::monotonicNs() - start;
        // The microseconds, held to 1 … 5000, without a 64-bit division on the audio thread.
        const auto sample =
            static_cast<unsigned>(std::clamp<std::uint64_t>(base::rt::TimingHistogram::microseconds(ns), 1, 5000));
        auto& s = track_[t];
        s.costUs = s.costUs == 0 ? sample : (3 * s.costUs + sample + 3) / 4;
        if ((hosted_ & bit) != 0)
            s.peakNs = heldPeak(s.peakNs, ns);
    }
}

int TrackSlots::heaviestFirst(std::uint32_t tracks, const unsigned* weight, std::uint8_t* out) noexcept
{
    // Visit low tracks first and only move strictly lighter items. Many sample voices
    // have the same cost, so they append with one comparison and keep their tie order.
    int n = 0;
    for (std::uint32_t left = tracks & kAllTracks; left != 0; left &= left - 1)
    {
        const int t = __builtin_ctz(left);
        const auto cost = weight[t];
        int i = n++;
        while (i > 0 && weight[out[i - 1]] < cost)
        {
            out[i] = out[i - 1];
            --i;
        }
        out[i] = static_cast<std::uint8_t>(t);
    }
    return n;
}

std::uint32_t TrackSlots::heldPeak(std::uint32_t peak, std::int64_t ns) noexcept
{
    // The block's time, or the last peak less 1/4096 (at least 1 ns): a half-life of about 2,840 timed blocks, about
    // 4 s at 64 frames when the plug-in is timed every block (two units or more); with one unit, timed one block in
    // 16, about a minute.
    const auto block = static_cast<std::uint32_t>(std::clamp<std::int64_t>(ns, 1, 5'000'000));
    return std::max(block, peak - ((peak + 4095u) >> 12));
}

void TrackSlots::job(void* self, std::uint32_t mask) noexcept
{
    auto* s = static_cast<TrackSlots*>(self);
    // A single track has no layer or crossfader partner.
    if (mask != 0 && (mask & (mask - 1)) == 0)
    {
        s->renderTrack(__builtin_ctz(mask));
        return;
    }
    if (s->pairTracks_ && s->mixer_ != nullptr && s->hooks_->xfader != nullptr && s->hooks_->xfader->filters())
    {
        s->renderPaired(mask);
        return;
    }
    // Only look ahead inside our own mask. Adjacent layers can share a read
    // without writing a scratch block for unrelated samples or sharing state
    // between workers. A one-track job never needs the scratch.
    voice::LayerRead layer;
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
    {
        const int t = __builtin_ctz(m);
        const auto rest = m & (m - 1);
        bool shared = false;
        if (s->sources_ != nullptr && (rest != 0 || layer.buffer != nullptr))
        {
            const auto& voice = std::as_const(*s->sources_).sample(t).voice();
            const auto* buf = voice.sample();
            shared = buf != nullptr &&
                     (buf == layer.buffer ||
                      (rest != 0 && voice.mayShareRead(std::as_const(*s->sources_).sample(__builtin_ctz(rest)).voice())));
        }
        s->renderTrack(t, shared ? &layer : nullptr);
    }
}

void TrackSlots::itemJob(void* self, std::uint32_t items) noexcept
{
    auto* s = static_cast<TrackSlots*>(self);
    if (items != 0 && (items & (items - 1)) == 0)
    {
        s->renderTrack(s->itemTrack_[static_cast<std::size_t>(__builtin_ctz(items))]);
        return;
    }
    std::uint32_t tracks = 0;
    for (std::uint32_t m = items; m != 0; m &= m - 1)
        tracks |= 1u << s->itemTrack_[static_cast<std::size_t>(__builtin_ctz(m))];
    job(self, tracks);
}

// The crossfader's high-pass is a recursive filter, so its cost is one sample waiting for the last; two tracks'
// filters side by side wait once for both (Xfader::processPair). A track whose high-pass runs is therefore held
// after its insert until the next such track of this thread's set is there, and the two go through the crossfader
// together. Each track still gets Mixer::stripTrack's steps in their order on its own block and state, so the
// result is the same bits. The tracks being timed are rendered on their own. Pairs form among the tracks of one call:
// a fixed or alternating split's caller part (its helper takes its tracks one at a time), and under the adaptive
// split a thread's plug-in units and each two shared tracks a thread takes (ForkJoin::share's width).
void TrackSlots::renderPaired(std::uint32_t mask) noexcept
{
    Xfader& xf = *hooks_->xfader;
    Mixer::StripPass heldPass, pass;
    int held = -1;
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
    {
        const int track = __builtin_ctz(m);
        if (((measured_ >> track) & 1u) != 0 || ! xf.filters(track))
        {
            renderTrack(track);
            continue;
        }
        const auto t = static_cast<std::size_t>(track);
        if (! mixer_->beginStrip(track, *b_, *hooks_, renderSource(t, nullptr), pass))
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
    if (split_ != HelperSplit::Fixed && forkJoin_ != nullptr && (previousHelper_ != 0 || startsNeedHelper()))
        forkJoin_->wake();
}

void TrackSlots::wakeForNotes(std::span<const notes::NoteEvent> pending) noexcept
{
    if (split_ == HelperSplit::Adaptive && forkJoin_ != nullptr && sources_ != nullptr && notesNeedHelper(pending))
        forkJoin_->expect();
}

bool TrackSlots::notesNeedHelper(std::span<const notes::NoteEvent> pending) const noexcept
{
    std::uint32_t starting = 0;
    for (const auto& e : pending)
        if (e.kind == notes::NoteKind::On)
            starting |= 1u << (e.track & (kTracks - 1));
    if (mixer_ != nullptr)
        starting &= ~static_cast<std::uint32_t>(mixer_->stepsMutedMask()); // the router drops their steps
    for (auto m = starting; m != 0; m &= m - 1)
        if (const int t = std::countr_zero(m); sources_->type(t) != notes::TrackType::Sample)
            starting &= ~(1u << t);
    return worthFork(starting);
}

bool TrackSlots::startsNeedHelper() const noexcept
{
    if (split_ != HelperSplit::Adaptive || sources_ == nullptr)
        return false;
    std::uint32_t starting = 0;
    for (int t = 0; t < kTracks; ++t)
        if (std::as_const(*sources_).sample(t).hasPendingStarts())
            starting |= 1u << t;
    return worthFork(starting);
}

// planAdaptive's rule for the least work worth a fork, before the block's tracks are weighed.
bool TrackSlots::worthFork(std::uint32_t starting) const noexcept
{
    unsigned notesUs = 0;
    for (auto m = starting; m != 0; m &= m - 1)
    {
        const int t = std::countr_zero(m);
        notesUs += kNoteStartUs;
        if (((weighed_ >> t) & 1u) == 0) // from silence: its render is not in the last block's work either
            notesUs += knownCostUs(track_[static_cast<std::size_t>(t)].costUs);
    }
    return notesUs != 0 && steadyUs_ + notesUs >= kMinimumWorkUs;
}

std::uint32_t TrackSlots::hostedTracks() const noexcept
{
    std::uint32_t mask = fx_ != nullptr ? fx_->hostedInserts() : 0;
    if (sources_ != nullptr)
        for (int t = 0; t < kTracks; ++t)
            if (sources_->instrument(t) != nullptr || sources_->fadingInstruments(t) != 0 ||
                sources_->type(t) == notes::TrackType::Plugin)
                mask |= 1u << t;
    return mask;
}

int TrackSlots::pluginKeys(int track, bool& hosted, const void** keys, std::uintptr_t& plugins) noexcept
{
    int n = 0;
    hosted = false;
    plugins = 0;
    // The instances themselves (not the fading ones, which leave on their own): a new instance is a new cost.
    const auto mix = [&plugins](const void* p)
    { plugins = (plugins ^ reinterpret_cast<std::uintptr_t>(p)) * std::uintptr_t {0x9E3779B1u} + 1u; };
    if (sources_ != nullptr)
    {
        if (const auto* inst = sources_->instrument(track); inst != nullptr)
        {
            keys[n++] = inst->library();
            mix(inst);
        }
        for (int i = 0; i < sources::SourceBank::kFading; ++i)
            if (const auto* fading = sources_->fading(track, i); fading != nullptr)
                keys[n++] = fading->library();
        hosted = n != 0 || sources_->type(track) == notes::TrackType::Plugin;
    }
    if (fx_ != nullptr && (fx_->hostedInserts() & (1u << track)) != 0)
        for (int slot = 0; slot < fxbank::kInsertUnits; ++slot)
            if (const auto* plugin = fx_->plugin(fxbank::insertSlot(track, slot)); plugin != nullptr)
            {
                keys[n++] = plugin->library();
                mix(plugin);
                hosted = true;
            }
    return n;
}

TrackSlots::Homes TrackSlots::chooseHomes(const UnitCost* units, int count, unsigned serialUs,
                                          unsigned poolUs) noexcept
{
    count = std::clamp(count, 0, kTracks);
    // Price each placement from the two running costs. A shared track can fill either thread once it is free.
    const auto blockUs = [poolUs](unsigned total, unsigned helper)
    {
        const unsigned start = helper != 0 ? kHelperStartUs : kHandoffUs;
        unsigned span = std::max(total - helper, helper != 0 ? start + helper : 0u);
        if (poolUs != 0)
            span = std::max(span, (total + start + poolUs + 1) / 2);
        return span;
    };
    if (count == 0)
        return {0, blockUs(serialUs, 0)};

    std::array<int, kTracks> order;
    for (int u = 0; u < count; ++u)
        order[static_cast<std::size_t>(u)] = u;
    if (count > 1)
        std::sort(order.begin(), order.begin() + count, [units](int a, int b)
                  { return units[a].us > units[b].us || (units[a].us == units[b].us && a < b); });

    std::uint32_t previous = 0, balanced = 0, fixed = 0;
    unsigned caller = serialUs, helper = 0, previousUs = 0, fixedUs = serialUs;
    for (int k = 0; k < count; ++k)
    {
        const int u = order[static_cast<std::size_t>(k)];
        const auto& unit = units[u];
        if (unit.callerOnly)
        {
            fixed |= 1u << u;
            fixedUs += unit.us;
            caller += unit.us;
            continue;
        }
        if (unit.onHelper)
        {
            previous |= 1u << u;
            previousUs += unit.us;
        }
        // Heaviest first. The helper's start counts once, with ties staying on the audio thread.
        if (helper + kHelperStartUs < caller)
        {
            balanced |= 1u << u;
            helper += unit.us;
        }
        else
            caller += unit.us;
    }

    const unsigned total = caller + helper;
    Homes best {balanced, blockUs(total, helper)};
    // A lighter serial unit may have arrived after the heaviest instrument. Only movable costs can swap sides.
    if (fixed != 0)
        if (const unsigned swapped = blockUs(total, caller - fixedUs); swapped < best.spanUs)
            best = {((1u << count) - 1u) & ~(fixed | balanced), swapped};

    // Putting everything on the caller could save at most the helper's start, less than the migration threshold.
    static_assert(kHelperStartUs <= kPluginMoveUs && kHandoffUs <= kHelperStartUs);
    const Homes homes {previous, blockUs(total, previousUs)};
    if (best.spanUs + kPluginMoveUs < homes.spanUs)
        return best;
    return homes;
}

TrackSlots::Plan TrackSlots::planAdaptive() noexcept
{
    constexpr unsigned kRebalanceUs = 10; // a fork must shorten the block by more than this

    // 1. Busy tracks: plug-in hosts joined per binary (union-find, the lowest track the root), the others weighed.
    // Scan in track order. Only visited tracks can be parents, and only pool tracks need weights.
    std::array<std::uint8_t, kTracks> parent;
    std::array<unsigned, kTracks> weight;
    struct Key
    {
        const void* key;
        int track;
    };
    // Only the prefix written in this block is searched. Avoid clearing the full rack on each audio period.
    std::array<Key, kTracks * kKeysPerTrack> keys;
    int numKeys = 0;
    const auto find = [&parent](int t)
    {
        while (parent[static_cast<std::size_t>(t)] != t)
        {
            const auto up = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(t)])];
            parent[static_cast<std::size_t>(t)] = up;
            t = up;
        }
        return t;
    };
    std::uint32_t busy = 0, hosted = 0, pool = 0, starting = 0;
    unsigned serialUs = 0, poolUs = 0, notesUs = 0;
    for (int track = 0; track < kTracks; ++track)
    {
        const auto i = static_cast<std::size_t>(track);
        const auto bit = 1u << track;
        parent[i] = static_cast<std::uint8_t>(track);
        bool host = false;
        const void* own[kKeysPerTrack];
        std::uintptr_t plugins = 0;
        const int n = pluginKeys(track, host, own, plugins);
        // pluginKeys already counted the current instrument and every fading one.
        const bool isBusy = host || (keepAlive_ & bit) != 0 ||
                            (sources_ != nullptr && (std::as_const(*sources_).sample(track).sounding() ||
                                                     std::as_const(*sources_).thru(track).sounding() ||
                                                     std::as_const(*sources_).sample(track).voice().hasPendingEvents() ||
                                                     std::as_const(*sources_).sample(track).hasPendingStarts())) ||
                            (fx_ != nullptr && hooks_->insert[i] != nullptr && fx_->insertRings(track));
        if (! isBusy)
            continue;
        busy |= bit;
        if (host)
        {
            hosted |= bit;
            // A plug-in new on this track, or another instance in place of one: the old peak was another's.
            if ((hosted_ & bit) == 0 || track_[i].plugins != plugins)
                track_[i].peakNs = 0;
            track_[i].plugins = plugins;
            for (int k = 0; k < n; ++k)
            {
                int j = 0;
                while (j < numKeys && keys[static_cast<std::size_t>(j)].key != own[k])
                    ++j;
                if (j == numKeys)
                    keys[static_cast<std::size_t>(numKeys++)] = {own[k], track};
                else if (const int a = find(keys[static_cast<std::size_t>(j)].track), b = find(track); a != b)
                    parent[static_cast<std::size_t>(std::max(a, b))] = static_cast<std::uint8_t>(std::min(a, b));
            }
            continue;
        }
        unsigned noteUs = (started_ & bit) != 0 ? kNoteFadeUs : 0u;
        if (sources_ != nullptr && std::as_const(*sources_).sample(track).hasPendingStarts())
        {
            starting |= bit;
            noteUs += kNoteStartUs;
        }
        notesUs += noteUs;
        const auto w = knownCostUs(track_[i].costUs) + noteUs;
        weight[i] = w;
        if ((serial_ & bit) != 0)
            serialUs += w;
        else
        {
            pool |= bit;
            poolUs += w;
        }
    }
    hosted_ = hosted;
    started_ = starting;
    weighed_ = busy & ~hosted;

    // 2. The units: their tracks and cost (the sum of their tracks' peaks), and where they rendered in the last block.
    std::array<UnitCost, kTracks> units {};
    std::array<std::uint32_t, kTracks> unitTracks {};
    std::array<int, kTracks> unitOf; // Only roots are read, after their own iteration sets the unit.
    int numUnits = 0;
    for (std::uint32_t m = hosted; m != 0; m &= m - 1)
    {
        const int t = __builtin_ctz(m);
        const int root = find(t); // the unit's lowest track, met first
        if (root == t)
            unitOf[static_cast<std::size_t>(t)] = numUnits++;
        const auto u = static_cast<std::size_t>(unitOf[static_cast<std::size_t>(root)]);
        unitTracks[u] |= 1u << t;
        const auto peak = track_[static_cast<std::size_t>(t)].peakNs;
        units[u].us += peak == 0 ? kNewTrackUs
                                 : static_cast<unsigned>(
                                       std::max<std::uint64_t>(base::rt::TimingHistogram::microseconds(peak), 1));
        units[u].callerOnly = units[u].callerOnly || ((serial_ >> t) & 1u) != 0;
    }
    for (int u = 0; u < numUnits; ++u)
    {
        const auto i = static_cast<std::size_t>(u);
        units[i].onHelper = (unitTracks[i] & ~helperHome_) == 0;
    }

    // Timed this block: one busy track in turn, and with two units or more every plug-in host, whose peaks place the
    // units. With one unit its tracks are timed only in the turn (one block in 16), so its peak is refreshed and decays
    // about 16 times more slowly; the choice for one unit (it or the serial tracks on the helper) is coarser anyway.
    measured_ = (numUnits >= 2 ? hosted : 0) | (busy & (1u << nextMeasurement_));
    nextMeasurement_ = (nextMeasurement_ + 1) % kTracks;

    // 3. The homes (bit u: unit u on the helper).
    const auto homes = chooseHomes(units.data(), numUnits, serialUs, poolUs);
    const auto chosen = homes.onHelper;
    const auto span = homes.spanUs;
    std::uint32_t pinned = 0;
    unsigned hostedUs = 0;
    for (int u = 0; u < numUnits; ++u)
    {
        hostedUs += units[static_cast<std::size_t>(u)].us;
        if (((chosen >> u) & 1u) != 0)
            pinned |= unitTracks[static_cast<std::size_t>(u)];
    }

    // 4. Fork when the helper has units, or when sharing the tracks shortens the block (always worth a try beside a
    // plug-in: its first loud block after a quiet spell is weighed at its quiet peak).
    const unsigned total = serialUs + hostedUs + poolUs;
    steadyUs_ = total - notesUs;
    Plan plan;
    plan.fork = pinned != 0 || (pool != 0 && (total >= kMinimumWorkUs || hosted != 0) && span + kRebalanceUs < total);
    helperHome_ = plan.fork ? pinned : 0;
    if (! plan.fork)
        return plan;

    // ForkJoin::share's bits: the shared tracks heaviest first (the lowest bits, taken first), then the helper's
    // units, then the rest (the audio thread's units, the serial tracks and the idle tracks).
    int n = heaviestFirst(pool, weight.data(), itemTrack_.data());
    plan.shared = (1u << n) - 1u;
    for (std::uint32_t m = pinned; m != 0; m &= m - 1)
        itemTrack_[static_cast<std::size_t>(n++)] = static_cast<std::uint8_t>(__builtin_ctz(m));
    plan.pinned = ((1u << n) - 1u) & ~plan.shared;
    for (std::uint32_t m = kAllTracks & ~(pool | pinned); m != 0; m &= m - 1)
        itemTrack_[static_cast<std::size_t>(n++)] = static_cast<std::uint8_t>(__builtin_ctz(m));
    plan.mine = ((1u << n) - 1u) & ~(plan.shared | plan.pinned);
    return plan;
}

std::uint32_t TrackSlots::helperPart(std::uint32_t busy, std::uint32_t allowed) noexcept
{
    // At each eligible bit, the parity of all eligible bits through it is odd for
    // the caller's tracks and even for the helper's. Count only after exclusions.
    const auto eligible = busy & allowed;
    auto odd = eligible;
    odd ^= odd << 1;
    odd ^= odd << 2;
    odd ^= odd << 4;
    odd ^= odd << 8;
    odd ^= odd << 16;
    return eligible & ~odd;
}

std::uint32_t TrackSlots::busyTracks() const noexcept
{
    std::uint32_t busy = keepAlive_;
    for (int t = 0; t < kTracks; ++t)
        if ((sources_ != nullptr && sources_->sounding(t)) ||
            (fx_ != nullptr && hooks_->insert[static_cast<std::size_t>(t)] != nullptr && fx_->insertRings(t)))
            busy |= 1u << t;
    return busy;
}

void TrackSlots::exchangeTracks(int a, int b) noexcept
{
    if (a < 0 || a >= kTracks || b < 0 || b >= kTracks || a == b)
        return;
    std::swap(track_[static_cast<std::size_t>(a)], track_[static_cast<std::size_t>(b)]);
    for (auto* m : {&hosted_, &helperHome_, &started_, &weighed_})
    {
        const auto differ = ((*m >> a) ^ (*m >> b)) & 1u;
        *m ^= (differ << a) | (differ << b);
    }
}

void TrackSlots::process(BlockBuffers& b, const Hooks& hooks, bool idle) noexcept
{
    b_ = &b;
    hooks_ = &hooks;
    if (mixer_ != nullptr)
        mixer_->beginTracks(b);
    const bool worker = forkJoin_ != nullptr && forkJoin_->hasWorker();
    if (idle && keepAlive_ == 0 && serial_ == 0 && mixer_ != nullptr &&
        (! worker || split_ != HelperSplit::Fixed) && mixer_->finishSilentTracks())
    {
        b.activeTracks = 0;
        previousHelper_ = 0;
        if (worker)
            forkJoin_->release();
        if (worker && split_ == HelperSplit::Adaptive)
        {
            hosted_ = helperHome_ = started_ = weighed_ = 0;
            steadyUs_ = 0;
            nextMeasurement_ = (nextMeasurement_ + 1) % kTracks;
        }
        return;
    }
    if (worker)
    {
        if (split_ == HelperSplit::Adaptive)
        {
            const auto plan = planAdaptive();
            previousHelper_ = plan.fork ? 1u : 0u;
            const bool pairs = pairTracks_ && mixer_ != nullptr && hooks.xfader != nullptr && hooks.xfader->filters();
            if (plan.fork)
                forkJoin_->share(&TrackSlots::itemJob, this, plan.mine, plan.pinned, plan.shared, pairs ? 2 : 1);
            else
            {
                forkJoin_->release();
                job(this, kAllTracks);
            }
        }
        else
        {
            const auto allowed = ~serial_ & ~hostedTracks();
            const auto mask =
                split_ == HelperSplit::Alternating ? helperPart(busyTracks(), allowed) : helper_ & allowed;
            previousHelper_ = mask;
            forkJoin_->run(&TrackSlots::job, this, kAllTracks & ~mask, mask);
        }
    }
    else
        job(this, kAllTracks);
    measured_ = 0;
    std::uint32_t active = 0;
    for (int t = 0; t < kTracks; ++t)
        active |= track_[static_cast<std::size_t>(t)].active ? 1u << t : 0u;
    b.activeTracks = active;
    if (mixer_ != nullptr)
        mixer_->endTracks(b);
}
} // namespace engine::mix
