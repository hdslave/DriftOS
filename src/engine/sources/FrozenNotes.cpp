#include "engine/sources/FrozenNotes.h"

#include <algorithm>
#include <cmath>

namespace engine::sources
{
namespace
{
constexpr int kFade = model::kFrozenFadeFrames;
}

void FrozenNotes::reset() noexcept
{
    count_ = 0;
    cursor_ = 0;
    separate_ = released_ = false;
    phrase_ = -1;
    hits_ = {};
    buffer_ = nullptr;
    replace_ = expectedChokes_ = 0;
    ghost_ = 0;
    blend_ = 0;
}

void FrozenNotes::choke(int frame) noexcept
{
    if (buffer_ == nullptr)
        return;
    advance(frame);
    for (int i = 0; i < count_; ++i)
        cut(voices_[static_cast<std::size_t>(i)]);
    // The print stops (SampleInstrument) until its next phrase start: the notes until then play from their
    // recordings. From there the mix still holds what this choke ended, for as long as the longest note lasts.
    const double at = position(frame);
    diverge(frame, std::max(static_cast<double>(longest_), at >= 0 ? length_ - at : 0.0));
}

void FrozenNotes::jump(Voice& v, int to) noexcept
{
    if (to < 0 || to >= v.length || to == v.pos)
        return;
    v.from = v.pos;
    v.fadeLength = v.fade = std::min(kFade, v.length - v.pos);
    v.pos = to;
}

void FrozenNotes::cut(Voice& v) noexcept
{
    if (v.stop < 0)
        v.stop = kFade;
}

void FrozenNotes::releaseVoice(Voice& v) noexcept
{
    v.held = false;
    if (v.pos >= v.release - 2)
        return;
    if (v.release < v.length) // a faster tempo, a sustain loop or a STOP: on to the recorded release
        jump(v, v.release);
    else
        cut(v); // recorded without a tail (it ends at its Off): the early Off ends it
}

void FrozenNotes::add(const model::FrozenHit& hit, int pos, std::int32_t id, bool fadeOthers) noexcept
{
    if (hit.length <= 0 || hit.start < 0 || pos < 0 || pos >= hit.length ||
        static_cast<std::int64_t>(hit.start) + hit.length > buffer_->frames)
        return;
    bool replaces = false;
    if (hit.cuts) // a monophonic instrument: the new note replaces whatever was sounding
    {
        if (! fadeOthers)
            count_ = 0;
        for (int i = 0; i < count_; ++i)
            cut(voices_[static_cast<std::size_t>(i)]);
        replaces = count_ > 0;
    }
    if (count_ == static_cast<int>(voices_.size()))
        --count_;
    Voice v;
    v.start = hit.start;
    v.length = hit.length;
    v.pos = pos;
    v.release = std::clamp(hit.release, 0, hit.length);
    v.loop = hit.loop >= kFade && hit.loop <= v.release - kFade ? hit.loop : 0; // the loop lies inside the gate
    v.id = id;
    v.held = id != notes::kNoNote;
    v.in = replaces ? kFade : 0; // as the cut voices fade out: the instrument's one voice keeps its level
    voices_[static_cast<std::size_t>(count_++)] = v;
}

void FrozenNotes::diverge(int frame, double ghost) noexcept
{
    separate_ = true;
    blend_ = 0;
    ghost_ = std::max(ghost_, frame * rate_ + ghost);
}

double FrozenNotes::position(int frame) const noexcept
{
    const double p = phase_ + frame * rate_;
    if (p < -0.5)
        return -1.0; // the previous pattern's frames before a switch
    double at = std::fmod(p, length_);
    return at < 0 ? at + length_ : at;
}

const model::FrozenHit* FrozenNotes::match(double position) const noexcept
{
    if (hits_.empty())
        return nullptr;
    const auto distance = [&](const model::FrozenHit& h)
    {
        const double d = std::abs(h.offset - position);
        return std::min(d, length_ - d); // the loop's end meets its start
    };
    const auto next = std::lower_bound(hits_.begin(), hits_.end(), position,
                                       [](const model::FrozenHit& h, double p) { return h.offset < p; });
    const model::FrozenHit* best = &hits_.front();
    for (const auto* h :
         {next != hits_.end() ? &*next : nullptr, next != hits_.begin() ? &*(next - 1) : nullptr, &hits_.back()})
        if (h != nullptr && distance(*h) < distance(*best))
            best = h;
    // Grid-to-frame rounding at capture and playback differs by a frame, plus one per frame of playback rate.
    return distance(*best) <= std::max(2.0, rate_ + 1.0) ? best : nullptr;
}

void FrozenNotes::begin(std::span<const model::FrozenHit> hits, std::span<const int> chokes,
                        const dsp::SampleBuffer* buffer, int start, int length, double phase, double rate, bool seek,
                        bool stepsMuted) noexcept
{
    // A new print (frozen or refrozen while playing) replaces everything; any other join keeps the voices sounding,
    // as the live instrument keeps its notes across a locate, a pattern switch or a restart after a soft STOP.
    const bool fresh = buffer != buffer_;
    // The phrase position this block continues from the last one's (a loop restart is length_ further back); any other
    // is a jump: a RESTART switch to a pattern that shares this print, a locate the transport did not flag.
    double gap = std::fmod(phase - (phase_ + kBlockFrames * rate_), static_cast<double>(std::max(length, 1)));
    if (gap > 0.5 * length)
        gap -= length;
    else if (gap < -0.5 * length)
        gap += length;
    const bool jumped = std::abs(gap) > 1.0;
    const bool moved = ! fresh && (seek || released_ || jumped || phrase_ != start || length != length_);
    if (fresh)
        reset();
    buffer_ = buffer;
    hits_ = hits;
    phrase_ = start;
    length_ = length;
    phase_ = phase;
    rate_ = rate;
    cursor_ = 0;
    replace_ = expectedChokes_ = 0;
    released_ = false;
    if (! buffer || length <= 0 || rate <= 0)
        return;
    longest_ = 0;
    for (const auto& hit : hits)
        longest_ = std::max(longest_, hit.length);
    // phase < 0: the phrase starts at frame −phase / rate of this block (the previous pattern plays before it).
    const bool inside = phase >= 0;
    double startPhase = inside ? std::fmod(phase, length) : 0.0;
    const double lead = inside ? 0.0 : -phase;
    if (fresh && ! seek && inside && ! stepsMuted && ! hits.empty())
    {
        // Frozen while playing: the live instrument was sounding the notes the looping mix holds here, in this pass
        // or (a gate longer than the pattern) an earlier one. Rebuild them before a later STOP STEPS hit needs them.
        // The recorded chokes repeat with the loop: the last one before this point ended every voice older than it.
        const auto choke = std::lower_bound(chokes.begin(), chokes.end(), startPhase);
        const double lastChoke = choke != chokes.begin() ? *(choke - 1)
                                 : chokes.empty()        ? -1e300
                                                         : static_cast<double>(chokes.back()) - length;
        int passes = 0;
        for (const auto& hit : hits)
            passes = std::max(passes, hit.length / length + 1);
        passes = std::min(passes, base::kStepsPerPattern);
        for (int m = passes; m >= 0; --m) // oldest first, so a monophonic note keeps only the newest
            for (const auto& hit : hits)
            {
                const double onset = hit.offset - static_cast<double>(m) * length;
                if (onset >= startPhase - 0.5)
                    break;
                const auto age = std::lround(startPhase - onset);
                if (onset >= lastChoke && age < hit.length)
                    add(hit, static_cast<int>(age), notes::kNoNote, false);
            }
    }
    else if (fresh || moved)
    {
        // Joined at startPhase: the live instrument sounds only what it already held (foreign to this mix) and the
        // notes from here on. The mix also holds the tails of each note's last onset before this point.
        for (int i = 0; i < count_; ++i)
            voices_[static_cast<std::size_t>(i)].foreign = true;
        double reach = 0;
        for (const auto& hit : hits)
        {
            const double onset = (hit.offset < startPhase - 0.5 ? hit.offset : hit.offset - length) - startPhase;
            reach = std::max(reach, onset + hit.length);
        }
        ghost_ = reach > 0 ? lead + reach : 0;
        separate_ = ghost_ > 0 || count_ > 0;
        blend_ = 0;
    }
    if (separate_ && ghost_ <= 0 &&
        std::none_of(voices_.begin(), voices_.begin() + count_, [](const Voice& v) { return v.foreign; }))
    {
        separate_ = false; // the mix holds what the live instrument would from here: back to it
        blend_ = kFade;
    }
    if (! chokes.empty())
    {
        const auto mark = [&](double from)
        {
            const double end = from + kBlockFrames * rate;
            for (auto it = std::lower_bound(chokes.begin(), chokes.end(), from - 0.5 * rate);
                 it != chokes.end() && *it < end; ++it)
            {
                const auto frame = std::lround((*it - from) / rate);
                if (frame >= 0 && frame < kBlockFrames)
                    expectedChokes_ |= std::uint64_t{1} << frame;
            }
        };
        if (! inside)
            mark(phase); // only the new phrase's frames
        else
        {
            mark(startPhase);
            if (startPhase + kBlockFrames * rate >= length - 1)
                mark(startPhase - length);
        }
    }
}

void FrozenNotes::advance(int frame) noexcept
{
    const int n = frame - cursor_;
    if (n <= 0)
        return;
    const auto range = (~std::uint64_t{0} << cursor_) & (~std::uint64_t{0} >> (kBlockFrames - frame));
    const auto missing = expectedChokes_ & range;
    int first = separate_ ? cursor_ : frame;
    if (missing)
    {
        // A peer that choked the recorded take is now muted: the mix cut these voices, the live instrument keeps them.
        first = std::min(first, __builtin_ctzll(missing));
        for (int i = 0; i < count_; ++i)
            voices_[static_cast<std::size_t>(i)].foreign = true;
        separate_ = true;
        blend_ = 0;
    }
    if (first < frame)
        replace_ |= range & (~std::uint64_t{0} << first);
    std::fill(audio_.l + cursor_, audio_.l + frame, 0.0f);
    std::fill(audio_.r + cursor_, audio_.r + frame, 0.0f);
    // Slower than the print: each gate ends after its recorded Off, so a held note loops its sustain until it comes.
    // (At the recorded tempo the rate differs from 1 by the print's rounding to whole frames, at most half a frame.)
    const bool sustain = rate_ < 1.0 - 1.0 / std::max(length_, 1);
    // The recordings are float (a print is written as 32-bit float); read either format, as every sample reader does.
    dsp::visitChannels(*buffer_, [&](const auto* srcL, const auto* srcR) {
        for (int i = 0; i < count_;)
        {
            auto& v = voices_[static_cast<std::size_t>(i)];
            bool done = false;
            for (int f = cursor_; f < frame && ! done; ++f)
            {
                if (v.held && sustain && v.loop > 0 && v.fade == 0 && v.pos >= v.release - kFade && v.pos < v.release)
                    jump(v, v.pos - v.loop);
                float l = dsp::toFloat(srcL[v.start + v.pos]);
                float r = dsp::toFloat(srcR[v.start + v.pos]);
                if (v.fade > 0)
                {
                    const float g = static_cast<float>(v.fade) / static_cast<float>(v.fadeLength);
                    l += (dsp::toFloat(srcL[v.start + v.from]) - l) * g;
                    r += (dsp::toFloat(srcR[v.start + v.from]) - r) * g;
                    ++v.from;
                    --v.fade;
                }
                if (v.in > 0)
                {
                    const float g = 1.0f - static_cast<float>(v.in--) / static_cast<float>(kFade);
                    l *= g;
                    r *= g;
                }
                if (v.stop >= 0)
                {
                    const float g = static_cast<float>(v.stop) / static_cast<float>(kFade);
                    l *= g;
                    r *= g;
                    if (--v.stop < 0)
                        done = true;
                }
                audio_.l[f] += l;
                audio_.r[f] += r;
                if (++v.pos >= v.length)
                    done = true;
            }
            if (done)
                v = voices_[static_cast<std::size_t>(--count_)];
            else
                ++i;
        }
    });
    cursor_ = frame;
}

void FrozenNotes::event(const notes::NoteEvent& e) noexcept
{
    if (! buffer_ || length_ <= 0)
        return;
    using notes::NoteKind;
    const auto at = std::uint64_t{1} << e.frame;
    const auto matched = e.kind == NoteKind::Choke ? expectedChokes_ & (at | (at << 1) | (at >> 1)) : 0;
    expectedChokes_ &= ~matched;
    advance(e.frame);
    if (e.kind == NoteKind::Choke)
    {
        for (int i = 0; i < count_; ++i)
            cut(voices_[static_cast<std::size_t>(i)]);
        if (! matched) // a choke the recording lacks: the mix still sounds what it cut
            diverge(e.frame, longest_);
    }
    else if (e.kind == NoteKind::AllOff)
    {
        for (int i = 0; i < count_; ++i)
            releaseVoice(voices_[static_cast<std::size_t>(i)]);
        if (count_ > 0) // the mix still holds them
            diverge(e.frame, longest_);
    }
    else if (e.stepSuppressed)
    {
        // The mix sounds the muted step (and, monophonic, cuts what it replaced): the preceding gates and releases
        // keep playing from their recordings.
        for (int i = 0; i < count_; ++i)
            voices_[static_cast<std::size_t>(i)].foreign = true;
        const double here = position(e.frame);
        const auto* hit = here >= 0 ? match(here) : nullptr;
        diverge(e.frame, hit != nullptr ? hit->length : longest_);
    }
    else if (e.kind == NoteKind::On)
    {
        const double here = position(e.frame);
        if (const auto* hit = here >= 0 ? match(here) : nullptr)
            add(*hit, 0, e.noteId, true);
    }
    else if (e.kind == NoteKind::Off)
        for (int i = 0; i < count_; ++i)
        {
            auto& v = voices_[static_cast<std::size_t>(i)];
            if (v.id == e.noteId && v.held)
                releaseVoice(v);
        }
}

bool FrozenNotes::silenceMix(bool cutVoices) noexcept
{
    for (int i = 0; i < count_; ++i)
    {
        auto& v = voices_[static_cast<std::size_t>(i)];
        if (cutVoices)
            cut(v);
        else
            releaseVoice(v);
        v.foreign = true;
    }
    separate_ = released_ = true;
    blend_ = 0;
    hits_ = {};
    expectedChokes_ = 0;
    return count_ > 0;
}

bool FrozenNotes::release() noexcept
{
    if (! buffer_ || count_ == 0)
        return false;
    return silenceMix(false);
}

bool FrozenNotes::cutAll() noexcept
{
    if (! buffer_ || count_ == 0 || ! separate_)
    {
        reset(); // nothing of them is heard: the mix fades out by itself
        return false;
    }
    return silenceMix(true);
}

void FrozenNotes::finish(float* l, float* r) noexcept
{
    if (! buffer_)
        return;
    advance(kBlockFrames);
    for (auto frames = replace_; frames; frames &= frames - 1)
    {
        const auto i = __builtin_ctzll(frames);
        l[i] = audio_.l[i];
        r[i] = audio_.r[i];
    }
    for (int i = 0; i < kBlockFrames && i < blend_; ++i)
        if (! (replace_ >> i & 1u))
        {
            const float g = static_cast<float>(blend_ - i) / static_cast<float>(kFade);
            l[i] += (audio_.l[i] - l[i]) * g;
            r[i] += (audio_.r[i] - r[i]) * g;
        }
    blend_ = std::max(0, blend_ - kBlockFrames);
    ghost_ -= kBlockFrames * rate_;
    hits_ = {}; // immutable pattern storage is borrowed only for this block
    cursor_ = 0;
    replace_ = expectedChokes_ = 0;
}
} // namespace engine::sources
