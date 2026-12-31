#include "engine/sources/SampleInstrument.h"
#include "engine/notes/Strum.h"

#include "base/simd/Gain.h"
#include "base/simd/Stream.h"
#include "dsp/BlockOps.h"
#include "model/Mode2000.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace engine::sources
{
namespace
{
using notes::NoteKind;
using notes::NoteSource;
constexpr float kFadeMs = voice::TrackVoice::kFadeMs; // TRK-002 / TRK-020: 2 ms
constexpr std::uint64_t kRegionLocks = (std::uint64_t {1} << voice::lockslot::Start) |
                                       (std::uint64_t {1} << voice::lockslot::LoopStart) |
                                       (std::uint64_t {1} << voice::lockslot::Length);

std::uint8_t clampFrame(int f) noexcept
{
    return static_cast<std::uint8_t>(f < 0 ? 0 : (f > kBlockFrames - 1 ? kBlockFrames - 1 : f));
}

// Silences one block. In place: the call to memset would take as long as the stores.
void clearBlock(float (&block)[kBlockFrames]) noexcept
{
    static_assert(kBlockFrames % 8 == 0);
    const auto silence = base::simd::F32x8::splat(0.0f);
    float* to = block;
    for (int i = 0; i < kBlockFrames; i += 8)
        base::simd::storeNext(to, silence);
}

// A new note gets its envelope before the previous note's tails are added.
// Both channels use the same gains. Keep the multiply and add in their original order.
void mixStart(float* l, float* r, const float* gain, const float* tailL, const float* tailR) noexcept
{
    using base::simd::loadNext;
    static_assert(kBlockFrames % 8 == 0);
    const float *fromL = l, *fromR = r;
    for (int i = 0; i < kBlockFrames; i += 8)
    {
        const auto g = loadNext(gain);
        const auto channel = [&g](float*& to, const float*& from, const float*& tail)
        {
            const auto x = loadNext(from), t = loadNext(tail);
            base::simd::storeNext(to, x.lo() * g.lo() + t.lo());
            base::simd::storeNext(to, x.hi() * g.hi() + t.hi());
        };
        channel(l, fromL, tailL);
        channel(r, fromR, tailR);
    }
}

// The addition still matters for signed zero and subnormals. Use a register
// of positive zeros instead of clearing and reading two unused tail buffers.
void addSilentTail(float* l, float* r, float gain) noexcept
{
    using base::simd::F32x4;
    static_assert(kBlockFrames % 4 == 0);
    if (gain == 0.0f)
    {
        std::fill_n(l, kBlockFrames, 0.0f);
        std::fill_n(r, kBlockFrames, 0.0f);
        return;
    }
    if (gain != 1.0f)
    {
        const auto g = F32x4::splat(gain);
        base::simd::gainWithSilentTailBlock<kBlockFrames>(l, g);
        base::simd::gainWithSilentTailBlock<kBlockFrames>(r, g);
        return;
    }
    for (int i = 0; i < kBlockFrames; i += 4)
    {
        (F32x4::load(l + i) + F32x4::zero()).store(l + i);
        (F32x4::load(r + i) + F32x4::zero()).store(r + i);
    }
}
} // namespace

SampleInstrument::SampleInstrument() noexcept = default;
SampleInstrument::~SampleInstrument()
{
    if (carrySample_ != nullptr)
        dsp::release(carrySample_);
}

void SampleInstrument::prepare(double sampleRate, int maxBlock)
{
    voice_.prepare(sampleRate, maxBlock);
    locks_.reset();
    numStarts_ = 0;
    envelopeStarts_ = 0;
    regionMod_ = noteRegionMod_ = {};
    pending_.frame = -1;
    onsetFrames_ = static_cast<int>(std::lround((sampleRate > 0.0 ? sampleRate : base::kEngineRate) * 0.001));
    if (carrySample_ != nullptr)
        dsp::release(carrySample_);
    carrySample_ = nullptr;
    carrying_ = closing_ = carryHasSample_ = carryHasPlayback_ = false;
}

void SampleInstrument::attach(mod::AmpEnvelopeBank* bank, int lane) noexcept
{
    bank_ = bank;
    lane_ = lane;
}

void SampleInstrument::fadeBeforeZeroLock(int frame, const notes::LockSet* locks) noexcept
{
    // A frozen track's print already holds what its steps do: the fade is for the sample a step would start.
    if (base_.printed || bank_ == nullptr || bank_->mode2000() || ! bank_->stockZeroLock(lane_) || base_.bypass ||
        (! voice_.mainActive() && ! hasPendingStarts()))
        return;
    float value = 0.0f;
    int slice = heldSlice_;
    if (locks != nullptr && locks->get(voice::kLockSlotSlice, value))
        slice = value < 0.0f ? -1 : static_cast<int>(value + 0.5f);
    auto params = base_;
    if (applySlice(params, slice, {}))
        voice_.stop(frame, mod::kStockZeroLockFadeMs);
}

void SampleInstrument::leavePrint() noexcept
{
    printFading_ = printFading_ || playingPrint_;
    playingPrint_ = false;
}

bool SampleInstrument::beginCarry() noexcept
{
    // A frozen track's print, sounding or not (its loop ended; a pad's one-shot of it plays): the plug-in still takes
    // over on the top.
    if (! base_.printed || ! hasSample() || waits())
        return false;
    carrying_ = true;
    return true;
}

void SampleInstrument::restartCarry(int frame, double bpm) noexcept
{
    // Its own playback waits (setPlayback), so it is still the print's: startPrint plays it from its top as a frozen
    // track's downbeat of the same run does (a pass's: SourceBank::handOver ends it at a switch).
    if (carrying_ && printLength_ > 0)
        startPrint(printStart_, printLength_, 0, frame, false, printTempo_, bpm, true);
}

void SampleInstrument::chaseCarryTempo(double bpm) noexcept
{
    if (! carrying_ || ! needsPrintStretch(bpm))
        return;
    const std::int64_t at = voice_.position() - printStart_; // a raw read: one frame a frame
    if (at < 0 || at >= printLength_)
        return; // its loop has ended: the top starts it again (restartCarry), stretched
    startPrint(printStart_, printLength_, static_cast<int>(at), 0, false, printTempo_, bpm, false);
}

void SampleInstrument::endCarry(int frame) noexcept
{
    if (! carrying_)
        return;
    carrying_ = false;
    closing_ = true; // until it is silent (render)
    numStarts_ = 0;  // a start queued this block (a tempo chase): it would start after the stop on its frame
    voice_.stop(frame, kFadeMs);
    leavePrint(); // at its own level as it fades (what plays before `frame` is the print still)
}

void SampleInstrument::cancelCarry() noexcept
{
    if (! carrying_)
        return;
    carrying_ = false;
    stop();
    closing_ = true; // what waited: once it is silent (render), or as the track plays again (startPrint, push)
}

void SampleInstrument::applyCarried() noexcept
{
    carrying_ = closing_ = false;
    printMuteFrames_ = 0;
    printClosing_ = 0;
    if (carryHasSample_)
    {
        carryHasSample_ = false;
        setSample(carrySample_, carryKeepVoice_);
        if (carrySample_ != nullptr)
            dsp::release(carrySample_);
        carrySample_ = nullptr;
    }
    if (carryHasPlayback_)
    {
        carryHasPlayback_ = false;
        setPlayback(carryPlayback_);
    }
}

void SampleInstrument::stop() noexcept
{
    // A print heard muted stops at once (its gate would open as it leaves the print); any other sounding note fades out
    // (its envelope, a print's level). A frozen track's STOP has no release tails to play: they are not in the print.
    const bool muted = playingPrint_ && (printMuteFrames_ & 1u) != 0;
    leavePrint();
    printMuteFrames_ = 0;
    voice_.stop(0, muted ? 0.0f : (voice_.stockProfile() && ! base_.printed ? 1.0f : kFadeMs));
    numStarts_ = 0;
    pending_.frame = -1;
    if (bank_ != nullptr)
        bank_->dropHits(lane_, kBlockFrames - 1);
}

void SampleInstrument::setSample(const voice::SampleBuffer* sample, bool keepVoice) noexcept
{
    if (waits())
    {
        if (! carryHasSample_ || sample != carrySample_)
        {
            if (sample != nullptr)
                dsp::retain(sample);
            if (carrySample_ != nullptr)
                dsp::release(carrySample_);
            carrySample_ = sample;
        }
        carryHasSample_ = true;
        carryKeepVoice_ = keepVoice;
        return;
    }
    if (sample != voice_.sample())
        pending_.frame = -1;
    voice_.setSample(sample, keepVoice);
}

bool SampleInstrument::stopPlayback(bool loopsOnly) noexcept
{
    bool stopped = false;
    if (pending_.frame >= 0 && (! loopsOnly || pending_.start.params.region.loop))
    {
        pending_.frame = -1;
        stopped = true;
    }
    return voice_.stopPlayback(loopsOnly) || stopped;
}

void SampleInstrument::exchange(SampleInstrument& o) noexcept
{
    using std::swap;
    voice_.exchange(o.voice_);
    swap(locks_, o.locks_);
    swap(base_, o.base_);
    swap(basePitch_, o.basePitch_);
    swap(starts_, o.starts_);
    swap(numStarts_, o.numStarts_);
    swap(envelopeStarts_, o.envelopeStarts_);
    swap(pending_, o.pending_);
    swap(onsetFrames_, o.onsetFrames_);
    swap(printStart_, o.printStart_);
    swap(printLength_, o.printLength_);
    swap(stretchedPrint_, o.stretchedPrint_);
    swap(printTempo_, o.printTempo_);
    swap(playingPrint_, o.playingPrint_);
    swap(printFading_, o.printFading_);
    swap(rising_, o.rising_);
    swap(printMuteFrames_, o.printMuteFrames_);
    swap(printClosing_, o.printClosing_);
    swap(sliceMap_, o.sliceMap_);
    swap(heldSlice_, o.heldSlice_);
    swap(liveSlice_, o.liveSlice_);
    swap(noteSlice_, o.noteSlice_);
    swap(noteSound_, o.noteSound_);
    swap(sliceEdited_, o.sliceEdited_);
    swap(noteRegion_, o.noteRegion_);
    swap(noteRegionLocks_, o.noteRegionLocks_);
    swap(regionMod_, o.regionMod_);
    swap(noteRegionMod_, o.noteRegionMod_);
    swap(carrying_, o.carrying_);
    swap(closing_, o.closing_);
    swap(carryHasSample_, o.carryHasSample_);
    swap(carryKeepVoice_, o.carryKeepVoice_);
    swap(carryHasPlayback_, o.carryHasPlayback_);
    swap(carrySample_, o.carrySample_);
    swap(carryPlayback_, o.carryPlayback_);
    // gain_, tailL_, tailR_: per-render scratch
}

// Quantise the resolved track value, so locks, HALF hits, live edits and the envelope hear the same TUNE.
// The stored track value stays intact when switching back to Drift or SP16.
void SampleInstrument::applyTune(voice::PlaybackParams& p) const noexcept
{
    if (! p.printed && bank_ != nullptr && bank_->mode2000())
        p.pitchCents = static_cast<float>(model::mode2000::tune(p.pitchCents) * 10);
}

void SampleInstrument::setPlayback(const voice::PlaybackParams& p) noexcept
{
    if (waits())
    {
        carryPlayback_ = p;
        carryHasPlayback_ = true;
        return;
    }
    const bool keepHead = playingPrint_ && p.printed;
    if (base_.printed && ! p.printed)
    {
        // An empty region has already stopped its head but still holds the print gate closed.
        stop();
        printClosing_ = 0;
        rising_ = 0;
    }
    const bool changeDirection = base_.region.reverse != p.region.reverse;
    base_ = p;
    if (keepHead)
        return; // pad defaults can change while the transport owns the sounding region
    auto resolved = locks_.resolve(base_, 0, nullptr, nullptr); // held locks stay on the sounding note
    applyTune(resolved);
    basePitch_ = resolved.pitchCents;
    voice_.update(withNoteRegion(resolved, 0), changeDirection);
}

void SampleInstrument::setRegionModulation(bool start, const mod::ModValue& value) noexcept
{
    (start ? regionMod_.start : regionMod_.length) = value;
}

// The slice an On plays (−1 = the track's region). A slice lock with change Hold / Glide stays for the following
// notes (SEQ-021); a REPEAT hit replays the last pad's slice (REPEAT in SLICE pad mode; our choice).
int SampleInstrument::resolveSlice(const notes::NoteEvent& e, std::uint64_t mask, const float* values,
                                   const std::uint8_t* change) noexcept
{
    constexpr std::uint64_t bit = std::uint64_t {1} << voice::kLockSlotSlice;
    int slice = heldSlice_;
    if (values != nullptr && (mask & bit) != 0)
    {
        const float v = values[voice::kLockSlotSlice];
        slice = v < 0.0f ? -1 : static_cast<int>(v + 0.5f);
        const bool hold = change != nullptr && change[voice::kLockSlotSlice] != 0;
        heldSlice_ = hold ? slice : -1;
    }
    if (e.source == NoteSource::Pad)
        liveSlice_ = (mask & bit) != 0 ? slice : -1;
    else if (e.source == NoteSource::Repeat && (mask & bit) == 0)
        slice = liveSlice_;
    return slice;
}

bool SampleInstrument::applySlice(voice::PlaybackParams& p, int slice, const voice::SliceSound& sound) const noexcept
{
    if (slice < 0)
        return true;
    voice::SliceRegion r;
    if (! voice::sliceRegion(sliceMap_, sampleFrames(), slice, r))
        return false;
    p.region.start = r.start;
    p.region.loopStart = r.start; // the loop runs inside the slice (SLC-004), from the slice start (our choice)
    p.region.length = r.end - r.start;
    p.region.reverse = p.region.reverse != sound.reverse;
    return true;
}

// The slice table was edited: a sounding slice takes on its new PITCH, LEVEL and REVERSE where it is.
void SampleInstrument::followSliceEdit() noexcept
{
    if (! voice_.mainActive() || voice_.deferred() || hasPendingStarts())
        return; // a start that waits may carry the old sound: once it plays
    sliceEdited_ = false;
    voice::SliceRegion r;
    if (noteSlice_ < 0 || sliceMap_ == nullptr || sliceMap_->frames != sampleFrames() ||
        ! voice::sliceRegion(sliceMap_, sampleFrames(), noteSlice_, r))
        return;
    // A cut added or taken away before it gives its number to another slice. Its own cuts may have moved: one of them
    // anywhere, or all of them a little.
    const auto middle = noteRegion_.start + noteRegion_.length / 2;
    if (r.start != noteRegion_.start && r.end != noteRegion_.end() && (middle < r.start || middle >= r.end))
        return;
    noteRegion_.start = r.start;
    noteRegion_.length = r.end - r.start;
    auto sound = voice::sliceSound(sliceMap_, sampleFrames(), noteSlice_);
    constexpr int note = static_cast<int>(voice::ModSource::Note);
    if (sound.cents != noteSound_.cents)
        voice_.setModCents(note, voice_.modCents(note) - noteSound_.cents + sound.cents);
    if (sound.gain != noteSound_.gain)
        voice_.setLevel(sound.gain);
    if (model::usesMasterTempo(voice_.playMode()))
        sound.reverse = noteSound_.reverse; // from its next hit, as the track's REVERSE
    else if (sound.reverse != noteSound_.reverse)
        voice_.turnAround();
    noteSound_ = sound;
}

voice::PlaybackParams SampleInstrument::withNoteRegion(voice::PlaybackParams p, std::uint64_t mask) const noexcept
{
    if (! voice_.mainActive())
        return p;
    if (noteSlice_ >= 0)
        applySlice(p, noteSlice_, noteSound_);
    // Explicit locks on this step and held locks already supplied their values through resolve().
    // Only fall back to the fields explicitly locked at onset, so unlocked track edits still reach the head.
    const std::uint64_t keep = noteRegionLocks_ & ~(mask | locks_.heldMask());
    if (keep & (std::uint64_t {1} << voice::lockslot::Start))
        p.region.start = noteRegion_.start;
    if (keep & (std::uint64_t {1} << voice::lockslot::LoopStart))
        p.region.loopStart = noteRegion_.loopStart;
    if (keep & (std::uint64_t {1} << voice::lockslot::Length))
        p.region.length = noteRegion_.length;
    p.region = modulatedRegion(p.region, noteSlice_, noteRegionMod_);
    return p;
}

voice::Region SampleInstrument::modulatedRegion(voice::Region region, int slice,
                                                 const RegionModulation& modulation) const noexcept
{
    const auto* sample = voice_.sample();
    if (! modulation.active() || sample == nullptr || sample->frames <= 0)
        return region;

    const auto audible = region.clamp(sample->frames); // resolve the whole-sample LENGTH sentinel before scaling
    const auto first = slice >= 0 ? audible.start : 0;
    const auto end = slice >= 0 ? audible.end() : sample->frames;
    const float span = static_cast<float>(end - first);
    const auto modulatedFrame = [span](std::int64_t frame, const mod::ModValue& value) {
        const float position = value.apply(static_cast<float>(frame) / span);
        return static_cast<std::int64_t>(position * span + 0.5f);
    };
    if (RegionModulation::active(modulation.start))
        region.start = first + modulatedFrame(audible.start - first, modulation.start);
    if (RegionModulation::active(modulation.length))
        region.length = modulatedFrame(audible.length, modulation.length);
    return region.clamp(end);
}

void SampleInstrument::beginScalePadHits(std::span<const std::int8_t> pads) noexcept
{
    scalePads_ = hasSample() && ! base_.bypass ? pads : std::span<const std::int8_t> {};
    scalePadHits_ = 0;
}

std::uint16_t SampleInstrument::endScalePadHits() noexcept
{
    scalePads_ = {};
    return scalePadHits_;
}

void SampleInstrument::recordScaleHit(const notes::NoteEvent& e, float relativeCents) noexcept
{
    if (scalePads_.empty() || (e.source != NoteSource::Sequencer && e.source != NoteSource::Retrigger))
        return;
    for (std::size_t pad = 0; pad < scalePads_.size(); ++pad)
    {
        const float padCents = static_cast<float>(scalePads_[pad]) * voice::kPitchCentsPerUnit;
        if (std::abs(relativeCents - padCents) < 0.5f) // same pitch to the nearest cent
            scalePadHits_ = static_cast<std::uint16_t>(scalePadHits_ | (1u << pad));
    }
}

mod::Mode2000Note SampleInstrument::mode2000Note(const voice::PlaybackParams& params) const noexcept
{
    namespace m2k = model::ampenv2000; // the law the AMP ENVELOPE screen draws with: the same note, the same numbers
    mod::Mode2000Note note; // no end known: played as a loop (LOOP on, a stretch mode, no sample)
    const auto* sample = voice_.sample();
    if (sample == nullptr || params.stretch != voice::StretchMode::Off || params.region.loop)
        return note;
    // The region's length in 44.1 kHz frames (the 2000's own rate) at unity pitch; the note's pitch is pitchStep.
    note.frames44 = m2k::frames44(params.region.clamp(sample->frames).length, sample->sampleRate);
    return note;
}

void SampleInstrument::queueStart(notes::NoteEvent e, const Start& start) noexcept
{
    e.track = static_cast<std::uint8_t>(lane_);
    e.frame = start.frame;
    auto envelopeStart = start.envelopeStart;
    if (bank_->mode2000())
    {
        const auto note = mode2000Note(start.params);
        envelopeStart = ++envelopeStarts_;
        bank_->trigger(e, e.gate, &note, {start.params.pitchCents, start.cents, start.params.stretch, envelopeStart});
    }
    else
        bank_->trigger(e, e.gate);
    if (numStarts_ == kMaxStarts)
        --numStarts_; // TrackVoice also keeps eight events per block
    auto& queued = starts_[static_cast<std::size_t>(numStarts_++)];
    if (&queued != &start)
        queued = start;
    queued.noteId = e.noteId;
    queued.envelopeStart = envelopeStart;
}

void SampleInstrument::startPendingThrough(int frame) noexcept
{
    if (pending_.frame < 0 || pending_.frame > frame)
        return;
    // The event may cross a block boundary. Its lock view must use our own values.
    const notes::LockSet locks{pending_.lockMask, pending_.lockValues.data(), nullptr, pending_.lockMaskHi};
    auto event = pending_.event;
    event.locks = locks.any() ? &locks : nullptr;
    pending_.start.frame = static_cast<std::uint8_t>(pending_.frame);
    queueStart(event, pending_.start);
    pending_.frame = -1;
}

void SampleInstrument::releasePending(std::int32_t noteId) noexcept
{
    if (pending_.frame >= 0 && pending_.event.gate && (noteId == notes::kNoNote || pending_.event.noteId == noteId))
        pending_.frame = -1;
}

void SampleInstrument::mutePrint(int frame, bool mute) noexcept
{
    static_assert(kBlockFrames == 64);
    const auto rest = ~std::uint64_t{0} << clampFrame(frame);
    if (mute)
        printMuteFrames_ |= rest;
    else
        printMuteFrames_ &= ~rest;
}

bool SampleInstrument::needsPrintStretch(double bpm) const noexcept
{
    return playingPrint_ && ! stretchedPrint_ && printTempo_ > 0 &&
           std::abs(bpm - static_cast<double>(printTempo_)) >= 0.001;
}

void SampleInstrument::startPrint(int start, int length, int offset, int frame, bool stepsMuted, float recordedBpm,
                                  double transportBpm, bool wrap) noexcept
{
    if (closing_)
        applyCarried(); // the track plays again: what waited for the carried print first
    if (! base_.printed || ! bank_ || ! hasSample())
        return;
    if (length <= 0)
    {
        voice_.stop(frame, 0.0f);
        mutePrint(frame, true);
        leavePrint(); // (what it played before `frame`, at its own level)
        return;
    }
    const bool stretch = std::abs(transportBpm - static_cast<double>(recordedBpm)) >= 0.001;
    const bool samePrint = playingPrint_ && printStart_ == start && printLength_ == length;
    // A raw head that reaches its loop's end on this frame (to the rounding frame) is at the loop's own downbeat,
    // whatever brought it there: a RESTART switch at the pass end to a pattern that shares the print is a new run to
    // the sequencer, but the same sound to the print.
    const bool atEnd = samePrint && ! stretchedPrint_ && offset == 0 && numStarts_ == 0 && voice_.mainActive() &&
                       std::llabs(voice_.position() + frame - (static_cast<std::int64_t>(start) + length)) <= 1;
    const bool same = (wrap || atEnd) && samePrint;
    if (same && stretch && stretchedPrint_ && voice_.mainActive() && voice_.stretching())
        return; // keep the stretcher history and its continuous input across this downbeat
    // Only a raw read of the same loop ends exactly where the new one starts (its end pad bridges the two). A stretched
    // head is somewhere inside its looped stretch, so it fades out under the new one, as a retrigger's does.
    const bool continues = same && ! stretch && ! stretchedPrint_;
    // Back at the recorded tempo, the raw loop takes over from the stretched head on the same downbeat: two reads of
    // one sound at unrelated places, so it fades in as that head fades out (with the stretcher's own fade-in, the way
    // back to a stretch crossfades too). A stretched print playing without a stretcher (none to be had, or the
    // governor's hold) does not skip its downbeat either: it starts again on it, the same way, so it takes a stretcher
    // once there is one. Resampled, its loop is at that downbeat too, so the two reads of one place sum to one. Away
    // from its downbeat (a tempo change chases it) the print starts again where it already is: it fades in there too.
    const bool rise = samePrint && ! continues && (stretchedPrint_ || ! wrap);
    stretchedPrint_ = stretch;
    printStart_ = start;
    printLength_ = length;
    voice::PlaybackParams params;
    params.region.start = start;
    params.region.loopStart = start;
    params.region.loop = stretch;
    params.region.initialOffset = offset;
    params.region.length = length;
    params.printed = true;
    params.region.printedPhrase = true;
    printTempo_ = recordedBpm;
    params.stretch = stretch ? voice::StretchMode::MasterTempo : voice::StretchMode::Resample;
    if (numStarts_ == kMaxStarts)
        --numStarts_;
    // Its own downbeat continues the print's last frame; anything else sounding (a pad's one-shot of it) fades out.
    starts_[numStarts_++] = {clampFrame(frame), 0.0f, params, -1, ! continues, rise};
    if (! playingPrint_)
        mutePrint(frame, stepsMuted);
    playingPrint_ = true;
    printFading_ = false;
}

void SampleInstrument::pushChord(const notes::NoteEvent& e, const notes::PluginPlay* play) noexcept
{
    if (closing_)
        applyCarried();
    if (bank_ == nullptr)
        return;
    const int frame = clampFrame(e.frame);
    startPendingThrough(frame);
    if (base_.printed && (e.source == NoteSource::Sequencer || e.source == NoteSource::Retrigger) &&
        (e.kind == NoteKind::On || e.kind == NoteKind::Half || e.kind == NoteKind::LockOnly))
    {
        if (e.stepSuppressed)
            mutePrint(frame, true);
        else if (e.kind == NoteKind::On || e.kind == NoteKind::Half)
            mutePrint(frame, false);
        return; // the router still handles real notes, mixer locks, sidechains and outgoing chokes
    }
    if (base_.printed && e.kind == NoteKind::On)
    {
        // A live pad auditions the selected region as an ordinary sample. The print it replaces fades out under it;
        // a muted one stops at once (its gate opens here).
        if (playingPrint_ && (printMuteFrames_ >> frame & 1u) != 0)
            voice_.stop(frame, 0.0f);
        leavePrint();
        mutePrint(frame, false);
    }
    const std::uint64_t mask = e.locks != nullptr ? e.locks->mask : 0;
    const std::uint64_t maskHi = e.locks != nullptr ? e.locks->maskHi : 0; // the GRAIN knobs past slot 63
    const float* values = e.locks != nullptr ? e.locks->values : nullptr;
    const std::uint8_t* change = e.locks != nullptr ? e.locks->change : nullptr;
    // A SCALE flash follows the sounding interval, without the slice's own PITCH: every note of the slice has that.
    // Both the root and any locked pitch use TUNE, including when the saved root is between two 2000 settings.
    const auto flashPad = [&](float cents, const voice::SliceSound& sound)
    {
        if (scalePads_.empty())
            return;
        auto root = base_;
        applyTune(root);
        recordScaleHit(e, cents - sound.cents - root.pitchCents);
    };
    switch (e.kind)
    {
        case NoteKind::On:
        {
            // The start carries the resolved parameters from here on: a row of notes copies each set only once.
            // It is filled in where queueStart keeps it.
            Start& start = starts_[static_cast<std::size_t>(numStarts_)];
            start.frame = static_cast<std::uint8_t>(frame);
            start.rejoin = start.rise = false;
            start.noteId = 0;
            start.regionLocks = 0;
            start.envelopeStart = 0;
            auto& params = start.params;
            locks_.resolveInto(params, base_, mask, values, change, maskHi);
            applyTune(params);
            basePitch_ = params.pitchCents;
            const int slice = resolveSlice(e, mask, values, change);
            const auto sound = voice::sliceSound(sliceMap_, sampleFrames(), slice);
            if (! applySlice(params, slice, sound))
                return; // the slice does not exist on this grid: no note
            int transpose = e.semitones;
            if (play && slice < 0 && params.stretch == model::StretchMode::Off && ! base_.printed)
            {
                auto keys = play->keys;
                const auto end = notes::orderedKeys(keys);
                if (end != keys.begin())
                {
                    transpose += keys.front() - 60;
                    params.chord.strum = play->strum;
                    for (auto it = keys.begin() + 1; it != end; ++it)
                        params.chord.intervals[params.chord.count++] = static_cast<std::int8_t>(*it - keys.front());
                }
            }
            start.cents = static_cast<float>(transpose) * voice::kPitchCentsPerUnit + sound.cents;
            start.slice = static_cast<std::int8_t>(slice);
            start.sound = sound;
            if (slice < 0 && values != nullptr)
                start.regionLocks = mask & kRegionLocks & ~locks_.heldMask();
            const bool idle =
                (! voice_.mainActive() || bank_->stage(lane_) == mod::AmpEnvStage::Idle) && ! voice_.deferred() && numStarts_ == 0;
            const bool canStart = voice_.hasSampleForStarts() && ! params.bypass && ! base_.printed;
            const bool stockRetrigger = voice_.stockProfile() && canStart && ! idle;
            // A frozen track's pad starts at once: a print start (a downbeat) just after it must not come first.
            if (pending_.frame >= 0 || stockRetrigger || (! bank_->mode2000() && bank_->stockTiming(lane_) && idle && canStart))
            {
                if (stockRetrigger && pending_.frame < 0)
                    voice_.stop(frame, 1.0f); // the old head runs to silence, carrying its final pitch state
                // During the close, the most recent hit replaces the waiting hit without overlapping the old head.
                if (! stockRetrigger || pending_.frame < 0)
                    pending_.frame = frame + onsetFrames_;
                pending_.start = start;
                pending_.event = e;
                pending_.event.locks = nullptr;
                pending_.lockMask = mask;
                pending_.lockMaskHi = maskHi;
                if (e.locks != nullptr)
                    for (int slot = 0; slot < model::kLockSlotCount; ++slot)
                        e.locks->get(slot, pending_.lockValues[static_cast<std::size_t>(slot)]);
            }
            else
                queueStart(e, start);
            flashPad(basePitch_ + start.cents, sound);
            return;
        }
        case NoteKind::Half: // SEQ-011: the envelope restarts on the sounding voice, the sample continues
            if (! voice_.mainActive() && numStarts_ == 0)
                return;
            if ((mask | maskHi) != 0)
            {
                auto resolved = locks_.resolve(base_, mask, values, change, maskHi);
                applyTune(resolved);
                basePitch_ = resolved.pitchCents;
                voice_.update(withNoteRegion(resolved, values != nullptr ? mask : 0));
            }
            {
                const auto* next = numStarts_ > 0 ? &starts_[static_cast<std::size_t>(numStarts_ - 1)] : nullptr;
                const float offset = next != nullptr ? next->cents
                                                     : voice_.modCents(static_cast<int>(voice::ModSource::Note));
                if (bank_->mode2000())
                {
                    // The sample goes on from where it is at the note's pitch (with this step's locks): its end is
                    // not known here, so it plays as a loop.
                    mod::Mode2000Note note;
                    const auto mode = next != nullptr ? next->params.stretch : voice_.playMode();
                    bank_->trigger(e, e.gate, &note, {basePitch_, offset, mode});
                }
                else
                    bank_->trigger(e, e.gate);
                flashPad(basePitch_ + offset, next != nullptr ? next->sound : noteSound_);
            }
            return;
        case NoteKind::LockOnly:
            bank_->trigger(e, false);
            if ((mask | maskHi) != 0)
            {
                auto resolved = locks_.resolve(base_, mask, values, change, maskHi);
                applyTune(resolved);
                basePitch_ = resolved.pitchCents;
                voice_.update(withNoteRegion(resolved, values != nullptr ? mask : 0));
            }
            return;
        case NoteKind::Off:
        case NoteKind::AllOff:
        {
            const auto id = e.kind == NoteKind::Off ? e.noteId : notes::kNoNote;
            releasePending(id);
            const auto end = starts_.begin() + numStarts_;
            if (voice_.hasChord(id) || std::any_of(starts_.begin(), end, [id](const Start& start) {
                    return start.params.chord.count && (! id || start.noteId == id);
                }))
                voice_.releaseChord(id, frame);
            bank_->trigger(e, false); // ignored unless that note was started gated
            return;
        }
        case NoteKind::Choke:
            // The print is one recording of the whole track: a choke (sequenced, a pad's or MIDI's) silences all of it
            // until the track's next note. Its read head keeps its place.
            if (playingPrint_)
                mutePrint(frame, true);
            else
                choke(frame);
            return;
        case NoteKind::Bend:
        case NoteKind::Pressure:
        case NoteKind::Cc:
        case NoteKind::Program:
        case NoteKind::PolyPressure:
        case NoteKind::Expr: return; // the sample voice has no per-note expression
    }
}

void SampleInstrument::allNotesOff(int frame) noexcept
{
    if (bank_ != nullptr)
    {
        const int f = clampFrame(frame);
        startPendingThrough(f);
        releasePending(notes::kNoNote);
        bank_->release(lane_, f);
    }
}

void SampleInstrument::choke(int frame) noexcept
{
    const int f = clampFrame(frame);
    startPendingThrough(f);
    pending_.frame = -1;
    int kept = 0; // starts at or before the choke frame never sound; later ones (a re-hit) still do
    for (int i = 0; i < numStarts_; ++i)
        if (starts_[static_cast<std::size_t>(i)].frame > f)
            starts_[static_cast<std::size_t>(kept++)] = starts_[static_cast<std::size_t>(i)];
    numStarts_ = kept;
    if (bank_ != nullptr)
        bank_->dropHits(lane_, f);
    if (voice_.active() || kept != 0)
        voice_.stop(f, voice_.stockProfile() && ! base_.printed ? 1.0f : kFadeMs);
}

int SampleInstrument::masterTempoStarts() const noexcept
{
    const bool starting = numStarts_ != 0 || (pending_.frame >= 0 && pending_.frame < kBlockFrames);
    int n = voice_.masterTempoStarts(starting);
    if (! voice_.hasSampleForStarts())
        return n;
    const auto needsPrime = [&](const voice::PlaybackParams& p) {
        return ! p.bypass && model::usesMasterTempo(p.stretch) &&
               (! voice_.stockProfile() || p.stretch != voice::StretchMode::MasterTempo || p.printed);
    };
    if (pending_.frame >= 0 && pending_.frame < kBlockFrames && needsPrime(pending_.start.params))
        ++n;
    for (int i = 0; i < numStarts_; ++i)
    {
        const auto& p = starts_[static_cast<std::size_t>(i)].params;
        if (needsPrime(p))
            ++n;
    }
    return n;
}

bool SampleInstrument::render(float* l, float* r, voice::LayerRead* layer) noexcept
{
    if (closing_ && ! voice_.mainActive())
        applyCarried(); // the carried print has faded out
    startPendingThrough(kBlockFrames - 1);
    envelopeStarts_ = 0; // starts already queued carry their IDs until this block renders
    if (pending_.frame >= 0)
        pending_.frame -= kBlockFrames;
    const auto muted = printMuteFrames_;
    printMuteFrames_ = (muted >> (kBlockFrames - 1)) ? ~std::uint64_t{0} : 0;
    if (numStarts_ != 0 && voice_.sample() == nullptr && ! voice_.active())
        numStarts_ = 0; // nothing to play (no sample): the track stays silent (and inactive) this block
    // A deferred MASTER TEMPO start (the priming budget was spent) plays at frame 0 of this block: the track is voiced.
    const bool voiced = voice_.active() || voice_.deferred() || numStarts_ != 0;
    if (! voiced || bank_ == nullptr)
    {
        if (bank_ != nullptr && ! bank_->finished(lane_))
            bank_->reset(lane_); // events for a silent track (a release, a lock) must not reach the next note
        rising_ = 0;
        printFading_ = false;
        return false;
    }
    if (sliceEdited_)
        followSliceEdit();
    const auto playbackAtStart = [&](const Start& s) {
        auto p = s.params;
        if (! p.printed)
            p.region = modulatedRegion(p.region, s.slice, regionMod_);
        return p;
    };
    if (bank_->mode2000())
        bank_->resolve2000Notes(lane_, [&](mod::Mode2000Note& note, const mod::AmpEnvelopeBank::TriggerPitch& p) {
            if (p.sampleStart != 0 && regionMod_.active())
            {
                const auto end = starts_.begin() + numStarts_;
                const auto start = std::find_if(starts_.begin(), end,
                                                [&](const Start& s) { return s.envelopeStart == p.sampleStart; });
                if (start != end)
                    note.frames44 = mode2000Note(playbackAtStart(*start)).frames44;
            }
            if (p.stretch == voice::StretchMode::Resample)
                note.pitchStep = model::ampenv2000::pitchStepForRate(voice_.resampleRate());
            else
            {
                const float cents = voice_.pitchForNote(p.track, p.note, base_.printed);
                constexpr float limit = voice::stretch::kMasterTempoMaxCents;
                const float at = model::usesMasterTempo(p.stretch) ? std::clamp(cents, -limit, limit) : cents;
                if (at != pitchStepCents_) // the last note's pitch again: no 2^x
                {
                    pitchStep_ = model::ampenv2000::pitchStep(at);
                    pitchStepCents_ = at;
                }
                note.pitchStep = pitchStep_;
            }
        });
    // New starts, queued events and deferred starts can hand a voice off to a tail in this block.
    const bool starting = numStarts_ != 0;
    bool mixTails = starting || voice_.hasPendingEvents() || voice_.tailsActive();
    if (mixTails)
    {
        clearBlock(tailL_);
        clearBlock(tailR_);
    }
    if (starting)
    {
        // The envelope first: the gain just before each start frame is the old note's tail gain (PLY-042). A print the
        // track stopped playing sounds at its own level until the first start.
        const float before = printFading_ ? 1.0f : bank_->currentGain(lane_);
        if (! playingPrint_)
        {
            bank_->renderGain(lane_, gain_);
            int first = kBlockFrames;
            for (int i = 0; i < numStarts_ && printFading_; ++i)
                first = std::min(first, static_cast<int>(starts_[static_cast<std::size_t>(i)].frame));
            std::fill_n(gain_, printFading_ ? first : 0, 1.0f);
            printFading_ = false; // from the first start its head is that note's tail
        }
        int riseAt = rising_ > 0 ? 0 : -1; // the fade-in in this block: from riseAt to the next start after it
        for (int i = 0; i < numStarts_; ++i)
        {
            const Start& s = starts_[static_cast<std::size_t>(i)];
            // A printed loop's own downbeat continues its last frame; any other printed start fades the old head.
            const float tail = s.frame > 0 ? gain_[s.frame - 1] : before;
            auto& params = voice_.start(s.params, s.cents, s.frame,
                                        s.params.region.printedPhrase ? (s.rejoin ? 1.0f : 0.0f) : tail, s.noteId,
                                        s.sound.gain);
            if (! params.printed && regionMod_.active())
                params.region = modulatedRegion(params.region, s.slice, regionMod_);
            noteSlice_ = s.slice; // later knob changes keep the sounding slice's region
            noteSound_ = s.sound;
            noteRegion_ = s.params.region;
            noteRegionLocks_ = s.regionLocks;
            noteRegionMod_ = params.printed ? RegionModulation {} : regionMod_;
            if (s.rise)
            {
                riseAt = s.frame;
                rising_ = voice_.fadeFrames();
            }
        }
        int riseEnd = kBlockFrames;
        for (int i = 0; i < numStarts_ && riseAt >= 0; ++i)
            if (const Start& s = starts_[static_cast<std::size_t>(i)]; ! s.rise && s.frame >= riseAt)
                riseEnd = std::min(riseEnd, static_cast<int>(s.frame));
        numStarts_ = 0;
        voice_.render(l, r, tailL_, tailR_, layer);
        if (! playingPrint_ && riseAt < 0)
        {
            mixStart(l, r, gain_, tailL_, tailR_);
            mixTails = false; // already mixed both channels
        }
        else
        {
            // Only the incoming head fades in. Add the outgoing tail at its own gain afterwards.
            if (! playingPrint_)
            {
                dsp::multiply(l, gain_, kBlockFrames);
                dsp::multiply(r, gain_, kBlockFrames);
            }
            if (riseAt >= 0)
            {
                fadeIn(l, r, riseAt, riseEnd);
                if (riseEnd < kBlockFrames)
                    rising_ = 0; // another note started: it is not the loop's
            }
        }
    }
    else
    {
        voice_.render(l, r, tailL_, tailR_, layer);
        // Combine the held gain and the silent tail only when no fade lies between them.
        float gain = 1.0f;
        if (! playingPrint_ && ! printFading_ &&
            (mixTails || rising_ > 0 || ! bank_->takeConstantGain(lane_, gain)))
            bank_->process(lane_, l, r);
        fadeIn(l, r, 0, kBlockFrames);
        if (! mixTails)
            addSilentTail(l, r, gain);
    }
    if (mixTails)
    {
        dsp::add(l, tailL_, kBlockFrames);
        dsp::add(r, tailR_, kBlockFrames);
    }
    if (muted != 0 || printClosing_ != 0)
        gatePrint(l, r, muted);
    if (! voice_.active() && ! voice_.deferred())
    {
        if (pending_.frame < 0) // (a hit that waits for the old one's close starts from that note's envelope)
            bank_->reset(lane_); // the note is over (sample end, choke, stop, no sample): nothing left to shape
        printFading_ = false;
    }
    else if (! playingPrint_ && ! printFading_ && voice_.mainActive() && bank_->finished(lane_))
        voice_.stop(0, 0.1f); // the envelope ended (silent from here): free the voice next block
    return true;
}

// The print's gate: a muted frame moves it one frame further into the choke fade (TrackVoice's linear 2 ms law), to
// silence; an open one plays it at full level (a hit opens the gate at once, on its own attack).
void SampleInstrument::gatePrint(float* l, float* r, std::uint64_t muted) noexcept
{
    const int fade = voice_.fadeFrames();
    for (int i = 0; i < kBlockFrames; ++i)
    {
        printClosing_ = (muted >> i & 1u) != 0 ? std::min(printClosing_ + 1, fade) : 0;
        const float g = 1.0f - static_cast<float>(printClosing_) / static_cast<float>(fade);
        l[i] *= g;
        r[i] *= g;
    }
}

// As the stretched head fades out under it (TrackVoice's linear 2 ms law), so the two sum to one.
void SampleInstrument::fadeIn(float* l, float* r, int from, int to) noexcept
{
    const int n = voice_.fadeFrames();
    for (int i = from; i < to && rising_ > 0; ++i, --rising_)
    {
        const float g = static_cast<float>(n - rising_ + 1) / static_cast<float>(n);
        l[i] *= g;
        r[i] *= g;
    }
}

float SampleInstrument::heardPitchCents() const noexcept
{
    const auto& m = voice_.pitchModulation();
    if (! m.hasOverride && m.offset01 == 0.0f)
        return basePitch_;
    // The voice's law (TrackVoice::matrixPitchOffset) on the track's base rather than the sounding note's.
    constexpr float span = 2.0f * voice::kMaxPitchCents;
    const float position = std::clamp((basePitch_ + voice::kMaxPitchCents) / span, 0.0f, 1.0f);
    const float heard = m.apply(position) * span - voice::kMaxPitchCents;
    if (m.hasOverride && ! base_.printed && bank_ != nullptr && bank_->mode2000())
        return static_cast<float>(model::mode2000::tune(heard) * 10);
    return heard;
}
} // namespace engine::sources
