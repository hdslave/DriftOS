#include "engine/seq/Retrigger.h"

#include "engine/ExchangeBits.h"

#include <utility>

namespace engine::seq
{
std::int64_t RetriggerScheduler::onStep(const notes::NoteEvent& step, RetrigSpec spec, double stepSamples,
                                        std::int64_t gateFrames, double swing) noexcept
{
    const int t = step.track & kTrackMask;
    cancel(t); // the next own step cancels the previous step's repeats
    const int count = spec.count > kMaxRetrigCount ? kMaxRetrigCount : spec.count;
    if (count < 2 || (step.kind != notes::NoteKind::On && step.kind != notes::NoteKind::Half))
        return -1;
    const double divisor = retrigDivisor(spec.speedIndex);
    double len = stepSamples;
    if (! (len >= divisor))
        len = divisor; // at most one repeat per frame (only reachable far beyond 300 BPM)

    Pending& p = pending_[static_cast<std::size_t>(t)];
    p.origin = blockStart_ + (step.frame > kBlockFrames - 1 ? kBlockFrames - 1 : step.frame);
    p.step = len;
    p.divisor = divisor;
    p.next = 1;
    p.count = static_cast<std::uint8_t>(count);
    p.velocity = step.velocity;
    p.rollShape = base::retrig::strokes(step.rollShape) == count ? step.rollShape : 0;
    p.swing = swing > 0.0 && p.rollShape == 0 ? base::retrig::swingForRate(spec.speedIndex, swing) : 0.0;
    // Leave at least a frame before the next hit, even at synthetic test tempos.
    if (p.swing > 0.0 && (1.0 - p.swing) * len < divisor)
        p.swing = 1.0 - divisor / len;
    p.semitones = step.semitones;
    p.key = step.key;
    p.rests = step.restNotes;
    p.kind = step.kind;
    p.dry = step.dry;
    p.gate = gateFrames > 0 ? gateFrames : 0;
    p.nextAt = p.origin + offsetOf(p, 1);
    p.unlatchAt = p.origin < unlatchAt_ ? unlatchAt_ : kNever; // a step of the old pattern in the switch's block

    // The step's locks, copied (its LockSet lives in a pattern object that may be retired before the last repeat).
    p.hasLocks = false;
    if (step.locks != nullptr && step.locks->values != nullptr && step.locks->any())
    {
        Locks& l = locks_[static_cast<std::size_t>(t)];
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
    active_ = static_cast<std::uint16_t>(active_ | (1u << t));
    return p.nextAt;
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
    for (auto* l : {&locks_[i], &locks_[j]}) // each set points into its own copy
        l->set = notes::LockSet {l->set.mask, l->values.data(), l->change.data(), l->set.maskHi};
    active_ = exchangeBits(active_, a, b);
}
} // namespace engine::seq
