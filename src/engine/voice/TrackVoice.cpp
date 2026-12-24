#include "engine/voice/TrackVoice.h"

#include "base/IntMath.h"
#include "base/NearMath.h"
#include "base/SmallObject.h"
#include "engine/notes/Strum.h"
#include "model/Mode2000.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::voice
{
namespace
{
constexpr int kScratchFadeFrames = 32; // short de-click when switching between read heads

int msToFrames(float ms, double rate) noexcept
{
    const long n = base::lroundExact(static_cast<double>(ms) * 0.001 * rate);
    return n < 1 ? 1 : static_cast<int>(n);
}

std::uint8_t clampFrame(int frame) noexcept
{
    return static_cast<std::uint8_t>(frame < 0 ? 0 : (frame > kBlockFrames - 1 ? kBlockFrames - 1 : frame));
}

void zero(float* const out[2], int n) noexcept
{
    std::memset(out[0], 0, static_cast<std::size_t>(n) * sizeof(float));
    std::memset(out[1], 0, static_cast<std::size_t>(n) * sizeof(float));
}
} // namespace

TrackVoice::~TrackVoice()
{
    endHarmony();
    endHead(main_);
    endHead(tail_.head);
    endHead(cut_.head);
    if (sample_ != nullptr)
        dsp::release(sample_);
}

void TrackVoice::prepare(double sampleRate, int maxBlock)
{
    if (! window_)
        window_ = std::make_unique<ReplayWindow>(); // rt-ok: prepare, before audio starts
    window_->invalidate();
    (void) maxBlock; // the engine block is fixed at 64 frames
    engineRate_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    fadeFrames_ = msToFrames(kFadeMs, engineRate_);
    lastStep_ = {};
    endHarmony();
    endHead(main_);
    endHead(tail_.head);
    endHead(cut_.head);
    numEvents_ = 0;
    stockCarry_ = {};
    ended_ = false;
    mod_.fill(0.0f);
    pitchModulation_ = {};
    checkPitch_ = true;
    stretch_.prepare();
    resynth_.prepare(engineRate_);
    scrubber_.prepare(engineRate_);
    scratchInput_ = {};
    lastMainSample_ = {};
    scratchFade_ = {};
    resumeStretch_ = false;
    stockTempo_ = false;
    playMode_ = StretchMode::Off;
    deferred_ = false;
}

void TrackVoice::setSample(const SampleBuffer* buffer, bool keepVoice) noexcept
{
    if (buffer == sample_)
        return;
    if (window_)
        window_->invalidate();
    if (! keepVoice)
        fadeHead(main_, stockProfile() && ! note_.printed ? msToFrames(1.0f, engineRate_) : fadeFrames_);
    stockCarry_.resetFilters();
    if (buffer != nullptr)
        dsp::retain(buffer);
    if (sample_ != nullptr)
        dsp::release(sample_);
    sample_ = buffer;
}

void TrackVoice::exchange(TrackVoice& o) noexcept
{
    using std::swap;
    swap(engineRate_, o.engineRate_);
    swap(lastStep_, o.lastStep_);
    swap(fadeFrames_, o.fadeFrames_);
    swap(quality_, o.quality_);
    swap(stockPlayback_, o.stockPlayback_);
    swap(stockCarry_, o.stockCarry_);
    swap(sample_, o.sample_);
    swap(main_, o.main_);
    swap(window_, o.window_);
    swap(harmony_, o.harmony_);
    swap(tail_, o.tail_);
    swap(cut_, o.cut_);
    swap(note_, o.note_);
    swap(mod_, o.mod_);
    swap(pitchModulation_, o.pitchModulation_);
    swap(appliedCents_, o.appliedCents_);
    swap(bypass_, o.bypass_);
    swap(ended_, o.ended_);
    swap(events_, o.events_);
    swap(numEvents_, o.numEvents_);
    stretch_.exchange(o.stretch_);
    resynth_.exchange(o.resynth_);
    swap(scrubber_, o.scrubber_);
    swap(scratchInput_, o.scratchInput_);
    swap(lastMainSample_, o.lastMainSample_);
    swap(scratchFade_, o.scratchFade_);
    swap(resumeStretch_, o.resumeStretch_);
    swap(stockTempo_, o.stockTempo_);
    swap(playMode_, o.playMode_);
    swap(appliedRate_, o.appliedRate_);
    swap(checkPitch_, o.checkPitch_);
    swap(checkRate_, o.checkRate_);
    swap(deferred_, o.deferred_);
    swap(deferredEvent_, o.deferredEvent_);
    // scratchA_ / scratchB_: per-render scratch, nothing carries over
}

PlaybackParams& TrackVoice::start(const PlaybackParams& params, float modCents, int frame, float tailGain,
                                  std::int32_t noteId, float level) noexcept
{
    const auto at = clampFrame(frame);
    auto& e = place(at); // filled in place: a full set of parameters is a long copy to make twice
    e.kind = Event::Start;
    e.frame = at;
    e.fadeFrames = 0;
    e.tailGain = tailGain;
    e.modCents = modCents;
    base::copySmall(e.params, params);
    e.late = 0;
    e.noteId = noteId;
    e.level = level;
    return e.params;
}

void TrackVoice::turnAround() noexcept
{
    note_.region.reverse = ! note_.region.reverse;
    setHeadRegion(main_, note_.region);
}

void TrackVoice::stop(int frame, float fadeMs) noexcept
{
    queue({Event::Stop, clampFrame(frame), msToFrames(fadeMs, engineRate_), 0.0f, 0.0f, {}, 0});
}

void TrackVoice::releaseChord(std::int32_t noteId, int frame) noexcept
{
    queue({Event::ReleaseChord, clampFrame(frame), 0, 0.0f, 0.0f, {}, 0, noteId});
}

bool TrackVoice::stopPlayback(bool loopsOnly) noexcept
{
    bool stopped = false;
    if (main_.active && (! loopsOnly || main_.loop))
    {
        cancelChordAttacks();
        fadeHead(main_, fadeFrames_);
        stopped = true;
    }
    if (deferred_ && (! loopsOnly || deferredEvent_.params.region.loop))
    {
        deferred_ = false;
        stopped = true;
    }
    return stopped;
}

TrackVoice::Event& TrackVoice::place(std::uint8_t frame) noexcept
{
    if (numEvents_ == kMaxEventsPerBlock)
        --numEvents_; // the last one is replaced
    int i = numEvents_++;
    while (i > 0 && events_[static_cast<std::size_t>(i - 1)].frame > frame)
    {
        events_[static_cast<std::size_t>(i)] = events_[static_cast<std::size_t>(i - 1)];
        --i;
    }
    return events_[static_cast<std::size_t>(i)];
}

int TrackVoice::masterTempoStarts(bool upcomingStart) const noexcept
{
    // Never reserve the incoming note's prime for the loop it is about to replace.
    const bool resuming = (resumeStretch_ && ! stockTempo_ && ! scratchInput_.active && main_.active) ||
                          (! upcomingStart && rejoinStretch());
    if (bypass_ || sample_ == nullptr)
        return resuming;
    int n = (deferred_ ? 1 : 0) + resuming;
    for (int i = 0; i < numEvents_; ++i)
    {
        const auto& e = events_[static_cast<std::size_t>(i)];
        if (e.kind == Event::Start && ! e.params.bypass && model::usesMasterTempo(e.params.stretch) &&
            (e.params.printed || ! usesStockTempo(e.params.stretch)))
            ++n;
    }
    return n;
}

void TrackVoice::setModCents(int source, float cents) noexcept
{
    if (source >= 0 && source < static_cast<int>(ModSource::Count))
    {
        mod_[static_cast<std::size_t>(source)] = cents;
        checkPitch_ = true;
    }
}

void TrackVoice::update(const PlaybackParams& params, bool changeDirection) noexcept
{
    if (params.bypass && ! bypass_)
        fadeHead(main_, fadeFrames_);
    bypass_ = params.bypass;
    const bool reverse = note_.region.reverse;
    // A source correction can enable MASTER TEMPO while a loop is already playing. Reuse the
    // scratch-release path to prime at this position within the block budget, including on redo.
    const bool switchLoop = main_.active && main_.loop && ! main_.fading() && ! params.printed &&
                            params.stretch != note_.stretch && (params.sourceBpm > 0 || note_.sourceBpm > 0);
    note_ = params;
    checkPitch_ = true;
    if (switchLoop)
    {
        scratchFade_.start(lastMainSample_);
        endHarmony();
        stretch_.end();
        resynth_.end();
        playMode_ = params.stretch;
        stockTempo_ = usesStockTempo(playMode_);
        // Returning from a stretcher keeps the audible cursor. Only a stock reader which
        // was already running has a previous advance to undo on a rate change.
        const bool wasStock = main_.stock;
        main_.stock = usesStockPlayback(playMode_);
        main_.stockLoop = main_.stock && playMode_ == StretchMode::Off;
        if (main_.stock && ! wasStock)
            main_.stockState = stockCarry_;
        resumeStretch_ = model::usesMasterTempo(playMode_);
        appliedCents_ = totalCents();
        appliedRate_ = 0;
        const auto cents = main_.stock ? std::clamp(appliedCents_, -stretch::kOffMaxCents, stretch::kOffMaxCents)
                                       : appliedCents_;
        Fixed step = resumeStretch_ ? stepForRate(1.0) : stepFor(cents);
        if (playMode_ == StretchMode::Resample)
        {
            appliedRate_ = stretch_.plan(playMode_, 0.0f, main_.buf, main_.stock).rate;
            step = stepForRate(appliedRate_);
        }
        if (wasStock && main_.stock)
            setHeadStep(step);
        else
            main_.step = step;
        if (playMode_ == StretchMode::Grain || playMode_ == StretchMode::Wave)
            resynth_.begin(playMode_, main_);
    }
    if (! changeDirection || model::usesMasterTempo(playMode_))
        note_.region.reverse = reverse;
    setHeadRegion(main_, note_.region);
    for (std::size_t i = 0; i < harmony_.count; ++i)
        setHeadRegion(harmony_.heads[i], note_.region);
    if (scrubber_.active())
    {
        const Region r = note_.region.clamp(main_.buf->frames);
        scrubber_.setRegion(static_cast<double>(r.start), static_cast<double>(r.end()), main_.loop);
    }
}

void TrackVoice::setQuality(InterpolatorKind kind) noexcept
{
    quality_ = kind;
    checkPitch_ = true; // a matrix override uses the new tuning grid
}

float TrackVoice::modCents(int source) const noexcept
{
    if (source < 0 || source >= static_cast<int>(ModSource::Count))
        return 0.0f;
    const float cents = mod_[static_cast<std::size_t>(source)];
    return source == static_cast<int>(ModSource::Lfo) ? cents + matrixPitchOffset(note_.pitchCents, note_.printed) : cents;
}

float TrackVoice::matrixPitchOffset(float base, bool printed) const noexcept
{
    if (! pitchModulation_.hasOverride && pitchModulation_.offset01 == 0.0f)
        return 0.0f;
    // The offset belongs to the note's own stored or locked pitch, before its scale or MIDI transposition.
    constexpr float span = 2.0f * kMaxPitchCents;
    const float position = std::clamp((base + kMaxPitchCents) / span, 0.0f, 1.0f);
    const float pitch = pitchModulation_.apply(position) * span - kMaxPitchCents;
    if (quality_ == InterpolatorKind::Linear && ! printed && pitchModulation_.hasOverride)
        return static_cast<float>(model::mode2000::tune(pitch) * 10) - base;
    return pitch - base;
}

float TrackVoice::totalCents() const noexcept
{
    if (note_.region.printedPhrase)
        return 0.0f; // transport plays the printed pitch at the recording rate
    return pitchForNote(note_.pitchCents, mod_[static_cast<std::size_t>(ModSource::Note)], note_.printed);
}

float TrackVoice::pitchForNote(float base, float transposition, bool printed) const noexcept
{
    float c = base + transposition;
    for (std::size_t i = 1; i < mod_.size(); ++i)
        c += mod_[i];
    c += matrixPitchOffset(base, printed);
    return c < -kMaxTotalCents ? -kMaxTotalCents : (c > kMaxTotalCents ? kMaxTotalCents : c);
}

Fixed TrackVoice::stepFor(float cents) noexcept
{
    const SampleBuffer* b = main_.active ? main_.buf : sample_;
    const double bufferRate = b != nullptr && b->sampleRate > 0.0 ? b->sampleRate : 0.0;
    if (cents == lastStep_.cents && bufferRate == lastStep_.bufferRate) // the last note's pitch again: no 2^x
        return lastStep_.step;
    const double ratio = bufferRate > 0.0 ? bufferRate / engineRate_ : 1.0;
    const double rate = static_cast<double>(std::exp2(cents * (1.0f / 1200.0f))) * ratio;
    const Fixed s = kernels::toFixed(rate);
    lastStep_ = {cents, bufferRate, s < 1 ? 1 : s};
    return lastStep_.step;
}

Fixed TrackVoice::stepForRate(double rate) const noexcept
{
    const SampleBuffer* b = main_.active ? main_.buf : sample_;
    const double ratio = b != nullptr && b->sampleRate > 0.0 ? b->sampleRate / engineRate_ : 1.0;
    const Fixed s = kernels::toFixed(rate * ratio);
    return s < 1 ? 1 : s;
}

bool TrackVoice::usesStockPlayback(StretchMode mode) const noexcept
{
    return stockProfile() && (mode == StretchMode::Off || mode == StretchMode::Resample);
}

bool TrackVoice::usesStockTempo(StretchMode mode) const noexcept
{
    return stockProfile() && mode == StretchMode::MasterTempo;
}

void TrackVoice::setHeadStep(Fixed step) noexcept
{
    if (main_.stock)
        main_.d += step - main_.step; // the next read advances from the last phase at the new rate
    main_.step = step;
}

void TrackVoice::updateRate() noexcept
{
    // OFF retains its step between edits. Other modes may need to service a backend each block.
    if (playMode_ == StretchMode::Off)
    {
        if (! checkPitch_)
            return;
        checkPitch_ = false;
    }
    // RESAMPLE derives its step entirely from the tempo pair.
    const float c = playMode_ == StretchMode::Resample ? 0.0f : totalCents();
    switch (playMode_)
    {
        case StretchMode::Off:
        case StretchMode::Grain: // the note's rate moves the play position and sets the grains' speed
        case StretchMode::Wave:  // … or the oscillator's pitch
            if (c != appliedCents_)
            {
                appliedCents_ = c;
                for (std::size_t i = 0; i < harmony_.count; ++i)
                {
                    const float pitch = c + kPitchCentsPerUnit * harmony_.intervals[i];
                    harmony_.heads[i].step = stepFor(std::clamp(pitch, -kMaxPitchCents, kMaxPitchCents));
                }
                setHeadStep(stepFor(main_.stock ? std::clamp(c, -stretch::kOffMaxCents, stretch::kOffMaxCents) : c));
            }
            break;
        case StretchMode::TwoBand:
        case StretchMode::MasterTempo:
            stretch_.blockStart(stretch_.plan(playMode_, c, main_.buf, stockTempo_));
            if (stretch_.active())
                break;
            playMode_ = StretchMode::Resample; // the backend became "none": the note continues resampled
            appliedRate_ = 0.0;
            checkRate_ = true;
            [[fallthrough]];
        case StretchMode::Resample:
        {
            // New notes and live mode switches set their own step. A held head with a known
            // source tempo keeps that step until the tempo pair changes.
            if (! checkRate_)
                break;
            checkRate_ = false;
            const double rate = stretch_.plan(StretchMode::Resample, 0.0f, main_.buf, main_.stock).rate;
            if (rate != appliedRate_)
            {
                appliedRate_ = rate;
                setHeadStep(stepForRate(rate));
            }
            break;
        }
    }
}

void TrackVoice::handOffToTail(float gainScale) noexcept
{
    if (! main_.active)
        return;
    const bool scratched = scrubber_.active();
    if (scratched)
    {
        // The outgoing scratch keeps its position, rate and mute envelope through the retrigger fade.
        stretch_.end();
        resynth_.end();
    }
    if (stretch_.active()) // the stretcher stays with the voice; its next 2 ms go to the stretch tail
    {
        const int left = main_.fadeLeft;
        float* scratch[2] = {scratchB_[0], scratchB_[1]};
        stretch_.handOff(main_, main_.gain * (gainScale > 0.0f ? gainScale : 0.0f),
                         left > 0 && left < fadeFrames_ ? left : fadeFrames_, scratch);
        endHead(main_);
        return;
    }
    if (resynth_.active()) // GRAIN: the cloud's next 2 ms go to the stage's tail
    {
        const int left = main_.fadeLeft;
        resynth_.handOff(main_, note_, main_.gain * (gainScale > 0.0f ? gainScale : 0.0f),
                         left > 0 && left < fadeFrames_ ? left : fadeFrames_);
        endHead(main_);
        return;
    }
    if (tail_.head.active) // a retrigger inside the previous tail's 2 ms: cut that tail with a 64-frame fade
    {
        endHead(cut_.head);
        cut_ = tail_;
        fadeHead(cut_.head, kSeamFrames);
    }
    const int left = main_.fadeLeft;
    tail_.head.take(main_); // the buffer reference moves with the head
    main_.clear();
    tail_.head.padLastFrame = false; // only the playing head bridges a print to its next downbeat
    tail_.head.gain *= gainScale > 0.0f ? gainScale : 0.0f;
    tail_.head.fadeLeft = 0;
    if (scratched)
    {
        tail_.scrubber = scrubber_;
        scrubber_.deactivate();
    }
    else
        tail_.scrubber.deactivate();
    tail_.scratchFade.remaining = 0;
    if (scratched || scratchFade_.remaining > 0 || harmony_.count)
        tail_.scratchFade.start(lastMainSample_); // blend from the old summed chord to the fading root
    if (tail_.head.gain <= 0.0f)
    {
        endHead(tail_.head);
        return;
    }
    fadeHead(tail_.head, left > 0 && left < fadeFrames_ ? left : fadeFrames_);
}

void TrackVoice::apply(const Event& e) noexcept
{
    if (e.kind == Event::ReleaseChord)
    {
        if (hasChord(e.noteId))
            cancelChordAttacks();
        return;
    }
    if (e.kind == Event::Stop)
    {
        cancelChordAttacks();
        fadeHead(main_, e.fadeFrames);
        deferred_ = false;
        return;
    }
    handOffToTail(e.tailGain);
    endHarmony();
    resynth_.end();
    lastMainSample_ = {};
    scratchFade_ = {};
    resumeStretch_ = false;
    base::copySmall(note_, e.params);
    mod_[static_cast<std::size_t>(ModSource::Note)] = e.modCents;
    ended_ = false;
    if (bypass_ || e.params.bypass || sample_ == nullptr)
        return;
    appliedCents_ = totalCents();
    checkPitch_ = false;
    playMode_ = note_.stretch;
    stockTempo_ = ! note_.printed && usesStockTempo(playMode_);
    const bool stock = ! note_.printed && usesStockPlayback(playMode_);
    const auto cents = stock ? std::clamp(appliedCents_, -stretch::kOffMaxCents, stretch::kOffMaxCents) : appliedCents_;
    Fixed step = stepFor(cents); // main_ is idle here: the step of the track's buffer
    deferred_ = false;
    double inPerOut = 1.0; // buffer frames the note moves through per output frame, before the buffer's rate
    if (model::usesMasterTempo(playMode_))
    {
        const auto plan = stretch_.plan(playMode_, appliedCents_, sample_, stockTempo_);
        switch (stretch_.begin(plan, stockTempo_))
        {
            case stretch::VoiceStretch::Start::Stretched:
                step = stepForRate(1.0);
                inPerOut = plan.timeRatio > 0.0 ? 1.0 / plan.timeRatio : 1.0;
                break;
            case stretch::VoiceStretch::Start::Deferred: // the priming budget is spent: frame 0 of the next block
                deferred_ = true;
                deferredEvent_ = e;
                deferredEvent_.frame = 0;
                deferredEvent_.late = e.late + (kBlockFrames - e.frame);
                return;
            case stretch::VoiceStretch::Start::Resample: playMode_ = StretchMode::Resample; break;
        }
    }
    if (playMode_ == StretchMode::Resample)
    {
        appliedRate_ = stretch_.plan(StretchMode::Resample, 0.0f, sample_, stock).rate;
        step = stepForRate(appliedRate_);
        inPerOut = appliedRate_;
    }
    if (e.late > 0 && note_.region.printedPhrase && note_.region.length > 0)
    {
        // A printed phrase follows the transport: started late, it begins where its own frame would have put it by
        // now (the region loops when stretched; beginHead clamps a raw one).
        auto& r = note_.region;
        const double ratio = sample_->sampleRate > 0.0 ? sample_->sampleRate / engineRate_ : 1.0;
        const auto at = r.initialOffset + std::llround(static_cast<double>(e.late) * inPerOut * ratio);
        r.initialOffset = static_cast<int>(r.loop ? at % r.length : std::min<std::int64_t>(at, r.length - 1));
    }
    // 2000 MODE reads SAMPLE notes linearly; a frozen PLUGIN track's print reads as it does without it.
    const auto kind = note_.printed && quality_ == InterpolatorKind::Linear ? InterpolatorKind::Hermite4 : quality_;
    beginHead(main_, sample_, note_.region, step, kind, stock ? &stockCarry_ : nullptr, stock && playMode_ == StretchMode::Off);
    main_.gain = e.level;
    if (playMode_ == StretchMode::Off && main_.active && note_.chord.count)
    {
        auto& h = harmony_;
        h.count = std::min(note_.chord.count, h.heads.size());
        h.intervals = note_.chord.intervals;
        h.owner = e.noteId;
        h.gain = 1.0f / std::sqrt(static_cast<float>(h.count + 1));
        for (std::size_t i = 0; i <= h.count; ++i)
        {
            const auto pos = note_.chord.strum < 0 ? h.count - i : i;
            h.wait[i] = notes::attackDelay(note_.chord.strum, static_cast<int>(pos),
                                            static_cast<int>(h.count + 1), engineRate_);
            if (i)
            {
                const auto pitch = cents + kPitchCentsPerUnit * note_.chord.intervals[i - 1];
                beginHead(h.heads[i - 1], sample_, note_.region,
                          stepFor(std::clamp(pitch, -kMaxPitchCents, kMaxPitchCents)), kind);
            }
        }
    }
    if (playMode_ == StretchMode::Grain || playMode_ == StretchMode::Wave)
        resynth_.begin(playMode_, main_);
    if (scratchInput_.active)
        updateScratch(); // a note triggered while the strip is already touched
}

void TrackVoice::setScratch(bool active, float pos01, bool contact, bool hold, bool direct) noexcept
{
    if (! active && ! scratchInput_.active)
        return;
    scratchInput_ = {pos01, active, contact, hold, direct};
    if (active)
        updateScratch();
    else if (scrubber_.active())
    {
        scrubber_.deactivate();
        scratchFade_.start(lastMainSample_);
        // Restart MASTER TEMPO from the scrubbed head using the same per-block priming budget as a new note.
        resumeStretch_ = resumeStretch_ || stretch_.active();
        stretch_.end();
        if (resynth_.active())
            resynth_.begin(playMode_, main_);
        main_.finished = false;
    }
}

void TrackVoice::updateScratch() noexcept
{
    if (! main_.active || main_.buf == nullptr)
        return;
    if (! scrubber_.active())
    {
        const Region r = note_.region.clamp(main_.buf->frames);
        const Fixed position = main_.dir > 0 ? main_.d : -main_.d;
        scrubber_.reset(kernels::fromFixed(position), base::toDouble(r.start), base::toDouble(r.end()), main_.loop);
        scratchFade_.start(lastMainSample_);
    }
    const auto law = scratchInput_.direct ? dsp::stretch::ScrubLaw::Direct : dsp::stretch::ScrubLaw::Velocity;
    scrubber_.updateStrip(scratchInput_.position, scratchInput_.contact, scratchInput_.hold, law);
}

void TrackVoice::ScratchFade::start(const std::array<float, 2>& sample) noexcept
{
    from = sample;
    remaining = kScratchFadeFrames;
}

void TrackVoice::ScratchFade::apply(float* const out[2], int frames) noexcept
{
    const int count = std::min(frames, remaining);
    for (int i = 0; i < count; ++i, --remaining)
    {
        constexpr float step = 1.0f / static_cast<float>(kScratchFadeFrames);
        const float old = static_cast<float>(remaining) * step;
        for (std::size_t c = 0; c < from.size(); ++c)
            out[c][i] += (from[c] - out[c][i]) * old;
    }
}

void TrackVoice::endHarmony() noexcept
{
    for (std::size_t i = 0; i < harmony_.count; ++i)
        endHead(harmony_.heads[i]);
    harmony_.count = 0;
}

void TrackVoice::cancelChordAttacks() noexcept
{
    if (! harmony_.count)
        return;
    if (harmony_.wait[0] > 0)
    {
        main_.finished = true; // the low root of a descending strum may still be pending
        harmony_.wait[0] = 0;
    }
    for (std::size_t i = 0; i < harmony_.count; ++i)
        if (harmony_.wait[i + 1] > 0)
            endHead(harmony_.heads[i]);
}

void TrackVoice::renderHarmony(float* const out[2], int frames, float* const scratch[2]) noexcept
{
    auto& h = harmony_;
    for (int c = 0; c < 2; ++c)
        std::fill_n(out[c], frames, 0.0f);
    for (std::size_t i = 0; i <= h.count; ++i)
    {
        auto& head = i ? h.heads[i - 1] : main_;
        const int skip = std::min(frames, h.wait[i]);
        h.wait[i] -= skip;
        if (skip == frames || ! head.active || head.finished)
            continue;
        float* tmp[2] = {scratchA_[0], scratchA_[1]};
        renderHead(head, tmp, frames - skip, scratch);
        for (int c = 0; c < 2; ++c)
            for (int j = skip; j < frames; ++j)
                out[c][j] += h.gain * tmp[c][j - skip];
    }
}

void TrackVoice::renderRange(float* const dst[2], float* const tail[2], int from, int to, LayerRead* layer) noexcept
{
    const int n = to - from;
    if (n <= 0)
        return;
    float* d[2] = {dst[0] + from, dst[1] + from};
    float* scratchB[2] = {scratchB_[0], scratchB_[1]};
    if (main_.active)
    {
        const int m = main_.fadeLeft > 0 && main_.fadeLeft < n ? main_.fadeLeft : n;
        const bool scratching = scrubber_.active() && main_.buf != nullptr;
        const bool stretched = ! scratching && stretch_.active();
        const bool resynth = ! scratching && resynth_.active();
        bool drained = false;
        if (scratching)
        {
            scrubber_.render(*main_.buf, d[0], d[1], m);
            const Fixed posFx = kernels::toFixed(scrubber_.positionFrames());
            main_.d = main_.dir > 0 ? posFx : -posFx;
            main_.finished = false;
        }
        else if (stretched) // the head feeds the stretcher; the region ends when its output has played out
            drained = stretch_.render(main_, d, m, scratchB);
        else if (resynth) // GRAIN: the head only moves, the cloud is the sound; WAVE: the oscillator
            drained = resynth_.render(main_, note_, d, m);
        else
        {
            if (harmony_.count)
                renderHarmony(d, m, scratchB);
            else if (layer != nullptr || main_.stock || main_.buf != sample_ || ! window_ ||
                     ! readReplayRange(main_, d, m, *window_))
                renderHead(main_, d, m, scratchB, layer); // a fade ending inside the range: applyGain zeroes the rest
            if (main_.stock && main_.buf == sample_)
                stockCarry_ = main_.stockState;
        }
        scratchFade_.apply(d, m);
        lastMainSample_ = {d[0][m - 1], d[1][m - 1]};
        applyGain(main_, d, n);
        if (! main_.active && scratching)
        {
            scrubber_.deactivate();
            stretch_.end();
            resynth_.end();
        }
        bool playingHarmony = false;
        if (main_.finished)
            for (std::size_t i = 0; i < harmony_.count; ++i)
                playingHarmony |= harmony_.heads[i].active && ! harmony_.heads[i].finished;
        if (main_.active && ! scratching && (stretched || resynth ? drained : main_.finished && ! playingHarmony))
        {
            ended_ = true;
            endHead(main_);
        }
        if (! main_.active)
            endHarmony();
        if (stretched && ! main_.active)
            stretch_.end();
        if (resynth && ! main_.active)
            resynth_.end();
    }
    else
        zero(d, n);

    if (! tailsActive())
        return;
    float* t[2] = {tail[0] + from, tail[1] + from};
    float* s[2] = {scratchA_[0], scratchA_[1]};
    for (Tail* outgoing : {&tail_, &cut_})
    {
        auto& h = outgoing->head;
        if (! h.active)
            continue;
        const int m = h.fadeLeft > 0 && h.fadeLeft < n ? h.fadeLeft : n;
        const bool scratched = outgoing->scrubber.active();
        const float* read[2] = {s[0], s[1]};
        if (scratched)
            outgoing->scrubber.render(*h.buf, s[0], s[1], m);
        else if (h.stock || ! window_ ||
                 ! (outgoing->scratchFade.remaining > 0 ? copyReplayRange(h, s, m, *window_)
                                                        : findReplayRange(h, read, m, *window_)))
            renderHead(h, s, m, scratchB);
        outgoing->scratchFade.apply(s, m); // changes only a copy: with nothing left to blend it does nothing
        const bool finished = ! scratched && h.finished;
        addWithGain(h, t, read, m);
        if (h.active && finished)
            endHead(h);
    }
    stretch_.addTail(t, n);
    resynth_.addTail(t, n);
}

void TrackVoice::render(float* dstL, float* dstR, float* tailL, float* tailR, LayerRead* layer) noexcept
{
    float* dst[2] = {dstL, dstR};
    float* tail[2] = {tailL, tailR};
    if (deferred_) // a MASTER TEMPO start the previous block's priming budget could not take
    {
        const Event e = deferredEvent_;
        deferred_ = false;
        apply(e);
    }
    if (main_.active)
    {
        // A loop started with NONE still has a resampling head. Keep that head running
        // at its current rate until a priming slot is available, then use its audible cursor.
        if (rejoinStretch())
        {
            const auto plan = stretch_.plan(StretchMode::MasterTempo, totalCents(), main_.buf);
            if (stretch_.begin(plan) == stretch::VoiceStretch::Start::Stretched)
            {
                scratchFade_.start(lastMainSample_);
                main_.step = stepForRate(1.0);
                playMode_ = StretchMode::MasterTempo;
            }
        }
        if (resumeStretch_ && ! scratchInput_.active)
        {
            const auto result = stretch_.begin(stretch_.plan(playMode_, totalCents(), main_.buf, stockTempo_), stockTempo_);
            resumeStretch_ = result == stretch::VoiceStretch::Start::Deferred;
        }
        if (! resumeStretch_)
            updateRate(); // while waiting for a grant, the raw head keeps playing
        // A continuing, unshared single head can write straight to the main pair. Preserve the pre-envelope
        // sample for a scratch transition. Events, tails and unsupported boundaries go through renderRange.
        if (numEvents_ == 0 && harmony_.count == 0 && layer == nullptr &&
            main_.interp == InterpolatorKind::Hermite4 &&
            ! main_.stock && ! main_.fading() && ! scrubber_.active() &&
            scratchFade_.remaining == 0 && ! stretch_.active() && ! resynth_.active() && ! tailsActive() &&
            readHermiteBlock(main_, dst, playMode_ == StretchMode::Resample ? &cycle_ : nullptr,
                             main_.buf == sample_ ? window_.get() : nullptr))
        {
            lastMainSample_ = {dstL[kBlockFrames - 1], dstR[kBlockFrames - 1]};
            if (main_.gain != 1.0f || main_.glideLeft > 0)
                applyGain(main_, dst, kBlockFrames); // a slice's LEVEL
            return;
        }
    }
    int from = 0;
    for (int i = 0; i < numEvents_; ++i)
    {
        const Event& e = events_[static_cast<std::size_t>(i)];
        renderRange(dst, tail, from, e.frame, layer);
        apply(e);
        from = e.frame;
    }
    numEvents_ = 0;
    renderRange(dst, tail, from, kBlockFrames, layer);
}

std::int64_t TrackVoice::position() const noexcept
{
    if (! main_.active)
        return -1;
    const std::int64_t p = main_.position();
    return p < 0 ? 0 : p;
}

float TrackVoice::playPosition() const noexcept
{
    if (! main_.active || main_.buf == nullptr || main_.buf->frames <= 0)
        return -1.0f;
    // The cursor's whole frames are the signed upper word of a Q32.32 value.
    const auto frame = static_cast<std::int32_t>(position());
    return static_cast<float>(static_cast<double>(frame) / base::toDouble(main_.buf->frames));
}
} // namespace engine::voice
