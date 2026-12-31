#include "engine/seq/Retrigger.h"

#include "engine/ExchangeBits.h"

#include <algorithm>
#include <utility>

namespace engine::seq
{
void RetriggerScheduler::setRate(Pending& p, int speedIndex, double stepSamples, double swing) noexcept
{
    p.divisor = retrigDivisor(speedIndex);
    p.step = stepSamples >= p.divisor ? stepSamples : p.divisor; // at most one repeat per frame (only reachable far
                                                                 // beyond 300 BPM)
    p.swing = swing > 0.0 && p.rollShape == 0 ? base::retrig::swingForRate(speedIndex, swing) : 0.0;
    // Leave at least a frame before the next hit, even at synthetic test tempos.
    if (p.swing > 0.0 && (1.0 - p.swing) * p.step < p.divisor)
        p.swing = 1.0 - p.divisor / p.step;
}

// The step's locks, copied (its LockSet lives in a pattern object that may be retired before the last repeat).
void RetriggerScheduler::copyLocks(int track, const notes::NoteEvent& step) noexcept
{
    Pending& p = pending_[static_cast<std::size_t>(track)];
    p.hasLocks = false;
    if (step.locks == nullptr || step.locks->values == nullptr || ! step.locks->any())
        return;
    p.copy ^= 1u;
    Locks& l = locksOf(track);
    constexpr int kWord = notes::LockSet::kWordSlots;
    static_assert(kRetrigLockSlots > kWord && kRetrigLockSlots < 2 * kWord, "the copy below takes both words");
    const std::uint64_t mask = step.locks->mask;
    const std::uint64_t maskHi = step.locks->maskHi & ((std::uint64_t {1} << (kRetrigLockSlots - kWord)) - 1);
    for (int word = 0; word < 2; ++word)
        for (std::uint64_t m = word == 0 ? mask : maskHi; m != 0; m &= m - 1)
        {
            const int s = __builtin_ctzll(m) + word * kWord;
            l.values[static_cast<std::size_t>(s)] = step.locks->values[s];
            l.change[static_cast<std::size_t>(s)] = step.locks->change != nullptr ? step.locks->change[s] : 0;
        }
    l.set = notes::LockSet {mask, l.values.data(), l.change.data(), maskHi};
    p.hasLocks = true;
}

std::int64_t RetriggerScheduler::onStep(const notes::NoteEvent& step, RetrigSpec spec, double stepSamples,
                                        std::int64_t gateFrames, double swing) noexcept
{
    const int t = step.track & kTrackMask;
    cancel(t); // the next own step cancels the previous step's repeats
    const int count = spec.count > kMaxRetrigCount ? kMaxRetrigCount : spec.count;
    if (count < 2 || (step.kind != notes::NoteKind::On && step.kind != notes::NoteKind::Half))
        return -1;
    Pending& p = pending_[static_cast<std::size_t>(t)];
    p.origin = p.stepAt = blockStart_ + (step.frame > kBlockFrames - 1 ? kBlockFrames - 1 : step.frame);
    p.lastAt = kNever;
    p.next = 1;
    p.count = count;
    p.velocity = step.velocity;
    p.rollShape = base::retrig::strokes(step.rollShape) == count ? step.rollShape : 0;
    setRate(p, spec.speedIndex, stepSamples, swing);
    p.semitones = step.semitones;
    p.key = step.key;
    p.rests = step.restNotes;
    p.kind = step.kind;
    p.dry = step.dry;
    p.gate = gateFrames > 0 ? gateFrames : 0;
    p.swung = step.swung;
    p.nextAt = p.origin + offsetOf(p, 1);
    p.unlatchAt = p.origin < unlatchAt_ ? unlatchAt_ : kNever; // a step of the old pattern in the switch's block
    copyLocks(t, step);
    active_ = static_cast<std::uint16_t>(active_ | (1u << t));
    return p.nextAt;
}

bool RetriggerScheduler::carryOn(const notes::NoteEvent& step, RetrigSpec spec, double stepSamples,
                                 double swing) noexcept
{
    const int t = step.track & kTrackMask;
    Pending& p = pending_[static_cast<std::size_t>(t)];
    const std::int64_t at = blockStart_ + step.frame;
    if (p.lastAt <= at && at - p.lastAt <= onStepFrames(t)) // it came a moment early, with the old settings: once more
    {
        --p.next;
        p.nextAt = at;
        p.lastAt = kNever;
    }
    else if (! pending(t))
        return false;
    p.nextAt = std::max(p.nextAt, at);

    const Pending before = p;
    setRate(p, spec.speedIndex, stepSamples, swing);
    if (p.divisor != before.divisor || p.step != before.step || p.swing != before.swing)
    {
        p.origin = p.nextAt; // the new spacing counts from the next repeat; an unchanged one keeps its exact grid
        p.next = 0;
    }
    p.count = p.next + std::clamp<int>(spec.count, 1, kMaxRetrigCount);
    if (step.kind == notes::NoteKind::Half)
    {
        p.velocity = step.velocity;
        p.semitones = step.semitones;
        p.key = step.key;
    }
    p.rests = step.restNotes;
    p.dry = step.dry;
    p.stepAt = at;
    p.unlatchAt = at < unlatchAt_ ? unlatchAt_ : kNever;
    copyLocks(t, step);
    active_ = static_cast<std::uint16_t>(active_ | (1u << t));
    ended_ = static_cast<std::uint16_t>(ended_ & ~(1u << t));
    return true;
}

void RetriggerScheduler::exchangeTracks(int a, int b) noexcept
{
    a &= kTrackMask;
    b &= kTrackMask;
    if (a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    std::swap(pending_[i], pending_[j]);
    std::swap(locks_[i], locks_[j]);
    for (auto* copies : {&locks_[i], &locks_[j]}) // each set points into its own copy
        for (auto& l : *copies)
            l.set = notes::LockSet {l.set.mask, l.values.data(), l.change.data(), l.set.maskHi};
    active_ = exchangeBits(active_, a, b);
    ended_ = exchangeBits(ended_, a, b);
}
} // namespace engine::seq
