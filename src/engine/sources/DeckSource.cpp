#include "engine/sources/DeckSource.h"

#include "dsp/stretch/WsolaStretcher.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/XyFx.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace engine::sources
{
namespace kernels = voice::kernels;

namespace
{
constexpr float kSlope = 1.0f / DeckSource::kFadeFrames;
constexpr double kFixedOne = static_cast<double>(kernels::kOne);
// SYNC
constexpr double kMostOff = 0.1;     // beats: more is a jump, less is pulled in
constexpr double kMostAtFirst = 0.02; // … when SYNC comes on: whoever presses it wants it on the beat now
constexpr double kPullSeconds = 1.0; // … in about so long
constexpr double kMostPull = 0.01;   // of the speed (a sixth of a semitone)
// The hand, per output frame
constexpr double kFollow = 80.0 / base::kEngineRate; // it is followed within about 25 ms, without overshoot
constexpr double kMotor = 25.0 / base::kEngineRate;  // let go: back at its speed in about 0.1 s
constexpr double kFastest = 16.0;                    // times the speed of the output
constexpr double kFullSpeed = 0.15, kStill = 0.02;   // full level from here, silent below
constexpr double kBackSeconds = 1.0; // decoded before a place the hand pulled back to
// NUDGE
constexpr double kNudgeFollow = 40.0 / base::kEngineRate; // the finger's speed is followed within about 50 ms
constexpr double kNoBend = 1e-4;                          // of the speed: over
} // namespace

DeckSource::DeckSource(std::shared_ptr<dsp::SongWindow> window, std::int64_t frames, double sampleRate,
                       std::shared_ptr<const dsp::SongGrid> grid)
    : window_(std::move(window)), frames_(frames), sampleRate_(std::min(sampleRate, kMaxRate)),
      startFrames_(std::min(static_cast<std::int64_t>(kStartSeconds * sampleRate_), window_->capacity() / 4)),
      perStep_(base::kEngineRate / (sampleRate_ * kFixedOne)),
      shared_(std::move(grid)), step_(kernels::toFixed(sampleRate_ / base::kEngineRate)), run_(step_),
      pad_(std::make_unique<fxbank::XyFx>()) // rt-ok: a worker or the message thread
{
    for (auto& cue : hot_)
        cue.store(kNoCue, std::memory_order_relaxed);
    auto shifter = dsp::stretch::WsolaStretcher::make();
    shifter_.reset(static_cast<dsp::stretch::GrainStretcher*>(shifter.release()));
    shifter_->setSpread(true);
    shifter_->prepare(base::kEngineRate, kBlockFrames, 2);
    for (auto& in : shiftIn_)
        in.resize(static_cast<std::size_t>(shifter_->maxInputFrames())); // rt-ok: as above
    pad_->build(::fx::EffectRegistry::builtin());
    pad_->prepare(base::kEngineRate, kBlockFrames);
    pad_->setContext(&padContext_);
    pad_->setBlock(&padBlock_);
    window_->want(0); // no audio thread has it yet
}

DeckSource::~DeckSource() = default;

void DeckSource::release() const noexcept
{
    if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete this; // rt-ok: the last reference is dropped on the message thread (bridge collect, host)
}

void DeckSource::releaseFn(const void* p) noexcept
{
    if (p != nullptr)
        static_cast<const DeckSource*>(static_cast<const InstrumentSource*>(p))->release();
}

bool DeckSource::installInto(bridge::EngineBridge& bridge, int scene, int track)
{
    retain(); // the bridge's; it gives it back when its queue is full
    return bridge.installRaw(bridge::InstallKind::Instrument, scene, track, static_cast<const InstrumentSource*>(this),
                             &releaseFn);
}

DeckSource::State DeckSource::state() const noexcept
{
    constexpr auto kNow = std::memory_order_relaxed;
    // A seek the audio thread has not taken yet is the position already.
    const bool taken = seekDone_.load(std::memory_order_acquire) == seekSerial_.load(kNow);
    State s;
    s.playing = shownPlaying_.load(kNow);
    s.cueing = shownCueing_.load(kNow);
    s.waiting = shownWaiting_.load(kNow);
    s.held = shownHeld_.load(kNow);
    s.position = taken ? position_.load(kNow) : seekFrame_.load(kNow);
    s.cue = cue_.load(kNow);
    s.speed = static_cast<double>(shownSpeed_.load(kNow));
    s.bend = static_cast<double>(shownBend_.load(kNow));
    s.key = shownKey_.load(kNow);
    s.padActive = padActive_.load(kNow);
    s.padX = padX_.load(kNow);
    s.padY = padY_.load(kNow);
    s.marbleSteps = marbleSteps_.load(kNow);
    return s;
}

void DeckSource::setPlaying(bool on) noexcept
{
    const auto serial = (play_.load(std::memory_order_relaxed) >> 1) + 1;
    play_.store(serial << 1 | (on ? 1u : 0u), std::memory_order_release);
}

void DeckSource::seek(std::int64_t frame) noexcept
{
    seekFrame_.store(std::clamp<std::int64_t>(frame, 0, frames_), std::memory_order_relaxed);
    seekSerial_.fetch_add(1, std::memory_order_release);
}

void DeckSource::setTempo(double percent) noexcept
{
    tempo_.store(static_cast<float>(std::clamp(percent, -kMaxTempo, kMaxTempo)), std::memory_order_relaxed);
}

void DeckSource::setKey(int semitones) noexcept
{
    command({Do::Key, semitones});
}

void DeckSource::grab(bool on) noexcept
{
    if (on)
        drag_.store(0.0, std::memory_order_relaxed);
    const auto serial = (grab_.load(std::memory_order_relaxed) >> 2) + 1;
    const bool nudge = nudge_.load(std::memory_order_relaxed);
    grab_.store(serial << 2 | (nudge ? 2u : 0u) | (on ? 1u : 0u), std::memory_order_release);
}

bool DeckSource::pad(fxbank::XyField field, float value, int b) noexcept
{
    return padFields_.push({field, value, b});
}

// ---- audio thread: what it is told ----

bool DeckSource::sounding() const noexcept
{
    return playing_ || gain_ > 0.0f || hand_.on || pad_->running() || pad_->rolling();
}

void DeckSource::push(const notes::NoteEvent& e) noexcept
{
    if (e.kind != notes::NoteKind::On || (e.source != notes::NoteSource::Pad && e.source != notes::NoteSource::Midi) ||
        hitCount_ >= kHits)
        return;
    Command c;
    c.frame = std::min<int>(e.frame, kBlockFrames - 1);
    switch (e.deck)
    {
        case notes::DeckPad::Play: c.what = Do::Toggle; break;
        case notes::DeckPad::HotCue: c.what = Do::HotCue, c.value = e.pad; break;
        case notes::DeckPad::ClearHotCue: c.what = Do::ClearHotCue, c.value = e.pad; break;
        case notes::DeckPad::Key: c.what = Do::Key, c.value = e.semitones; break;
    }
    hits_[static_cast<std::size_t>(hitCount_++)] = c;
}

void DeckSource::allNotesOff(int) noexcept
{
    playing_ = cueing_ = false;
    hand_.held = nudged_.held = false;
    hitCount_ = 0;
    pad_->stop();
}

void DeckSource::drop(const BlockContext&) noexcept
{
    allNotesOff(0);
    if (hand_.on)
        letGo();
    gain_ = 0.0f;
    publish();
}

std::int64_t DeckSource::here() const noexcept
{
    return jump_ != kNoCue ? jump_ : std::min(kernels::indexOf(pos_), frames_);
}

void DeckSource::goTo(std::int64_t frame) noexcept
{
    if (hand_.on)
        letGo();
    jump_ = frame;
    lean_ = 0.0;
}

void DeckSource::switchTo(bool on) noexcept
{
    if (on && ended_ && jump_ == kNoCue) // from the top again; a file that broke off is tried again where it did
        jump_ = frames_ - kernels::indexOf(pos_) < static_cast<std::int64_t>(sampleRate_) ? 0 : kernels::indexOf(pos_);
    if (on && ! playing_)
    {
        if (hand_.held && hand_.share < 1.0) // NUDGE has placed it: from here on the finger bends its speed
        {
            nudged_ = {true, drag_.load(std::memory_order_relaxed), 0.0};
            letGo();
        }
        align_ = true;
        lean_ = 0.0;
    }
    playing_ = on;
}

std::int64_t DeckSource::onBeat(std::int64_t frame) const noexcept
{
    if (quantize_.load(std::memory_order_relaxed) && grid_.known())
        frame = std::llround(grid_.frameOf(std::round(grid_.beatsAt(static_cast<double>(frame)))));
    return std::clamp<std::int64_t>(frame, 0, frames_);
}

void DeckSource::mark(int hotCue, std::int64_t frame) noexcept
{
    (hotCue < 0 ? cue_ : hot_[static_cast<std::size_t>(hotCue)]).store(frame, std::memory_order_relaxed);
    marks_.push({hotCue, frame}); // (full: the project keeps the cue it had)
}

void DeckSource::act(const Command& c) noexcept
{
    const auto known = [](int i) { return i >= 0 && i < kHotCues; };
    switch (c.what)
    {
        case Do::Toggle:
            if (! std::exchange(cueing_, false)) // PLAY while CUE is held keeps it playing
                switchTo(! playing_);
            break;
        case Do::CueDown:
            if (const auto cue = cue_.load(std::memory_order_relaxed); (playing_ && ! cueing_) || ended_)
            {
                playing_ = false;
                goTo(cue);
            }
            else if (here() == cue && ! hand_.on)
            {
                cueing_ = true;
                switchTo(true);
            }
            else
            {
                mark(-1, onBeat(here()));
                goTo(cue_.load(std::memory_order_relaxed));
            }
            break;
        case Do::CueUp:
            if (std::exchange(cueing_, false))
            {
                playing_ = false;
                goTo(cue_.load(std::memory_order_relaxed));
            }
            break;
        case Do::HotCue:
            if (! known(c.value))
                break;
            if (const auto place = hot_[static_cast<std::size_t>(c.value)].load(std::memory_order_relaxed);
                place == kNoCue)
                mark(c.value, onBeat(here()));
            else
            {
                goTo(place);
                cueing_ = false;
                playing_ = align_ = true;
            }
            break;
        case Do::ClearHotCue:
            if (known(c.value) && hot_[static_cast<std::size_t>(c.value)].load(std::memory_order_relaxed) != kNoCue)
                mark(c.value, kNoCue);
            break;
        case Do::Key:
            key_ = c.value;
            while (key_ > kMaxKey)
                key_ -= 12;
            while (key_ < -kMaxKey)
                key_ += 12;
            break;
    }
}

void DeckSource::takeGrab(bool on, bool nudge) noexcept
{
    hand_.held = nudged_.held = false;
    if (! on)
        return;
    if (nudge && playing_ && ! hand_.on)
    {
        nudged_ = {true, 0.0, nudged_.speed};
        return;
    }
    if (jump_ != kNoCue)
    {
        gain_ = 0.0f;
        jump();
    }
    const bool moving = ! hand_.on && gain_ > 0.0f;
    if (! hand_.on)
        hand_.place = static_cast<double>(pos_) / kFixedOne;
    hand_.held = true;
    hand_.origin = hand_.place;
    hand_.share = nudge ? kFineShare : 1.0;
    hand_.speed = moving ? static_cast<double>(run_) / kFixedOne : hand_.on ? hand_.speed : 0.0;
    hand_.level = moving ? gain_ : hand_.on ? hand_.level : 0.0f;
    hand_.on = true;
    ended_ = false;
}

// NUDGE: what the finger adds to the song's speed, in song frames per output frame.
double DeckSource::bend(double own) noexcept
{
    auto& n = nudged_;
    if (! n.held && n.speed == 0.0)
        return 0.0;
    const double ahead = n.held ? drag_.load(std::memory_order_relaxed) - n.drag : 0.0;
    n.speed += (kNudgeFollow * kNudgeFollow * ahead - 2.0 * kNudgeFollow * n.speed) * kBlockFrames;
    n.drag += n.speed * kBlockFrames;
    const double most = kMostBend * own, share = n.speed * kNudgeShare;
    if (! n.held && std::fabs(share) < kNoBend * own)
        n.speed = 0.0;
    return std::clamp(share, -most, most);
}

void DeckSource::takeCommands(const BlockContext& ctx) noexcept
{
    if (shared_ != nullptr)
        shared_->read(grid_, gridSeen_);
    if (const auto serial = seekSerial_.load(std::memory_order_acquire); serial != seekSeen_)
    {
        seekSeen_ = serial;
        goTo(seekFrame_.load(std::memory_order_relaxed));
        align_ = true;
    }
    if (const auto play = play_.load(std::memory_order_acquire); play != playSeen_)
    {
        playSeen_ = play;
        cueing_ = false;
        switchTo((play & 1u) != 0);
    }
    for (Command c; commands_.pop(c);)
        act(c);
    if (const auto grab = grab_.load(std::memory_order_acquire); grab != grabSeen_)
    {
        grabSeen_ = grab;
        takeGrab((grab & 1u) != 0, (grab & 2u) != 0);
    }
    steer(ctx);
}

// ---- SYNC ----

DeckSource::Lock DeckSource::lockAt(const BlockContext& ctx, int at) const noexcept
{
    Lock lock;
    double beats = 1.0; // of the song, for one of DriftOS's
    lock.step = ctx.bpm * grid_.beat / (60.0 * base::kEngineRate);
    const double own = sampleRate_ / base::kEngineRate;
    for (; lock.step > own * std::numbers::sqrt2 && beats > 0.1; beats *= 0.5)
        lock.step *= 0.5;
    for (; lock.step < own / std::numbers::sqrt2 && beats < 10.0; beats *= 2.0)
        lock.step *= 2.0;
    const double perFrame = ctx.bpm / (60.0 * base::kEngineRate);
    const double at0 = (ctx.playing ? ctx.ppqStart : ctx.beats) + at * perFrame;
    lock.unit = std::min(1.0, beats);
    const double off = grid_.beatsAt(static_cast<double>(pos_) / kFixedOne) - at0 * beats - lean_;
    lock.off = off - lock.unit * std::round(off / lock.unit);
    return lock;
}

void DeckSource::steer(const BlockContext& ctx) noexcept
{
    const double own = sampleRate_ / base::kEngineRate;
    double step = own * (1.0 + static_cast<double>(tempo_.load(std::memory_order_relaxed)) / 100.0);
    const double bent = bend(own);
    const bool synced = locked();
    const bool first = ! std::exchange(synced_, synced) && synced;
    if (first)
        lean_ = 0.0;
    if (synced)
    {
        const auto lock = lockAt(ctx, 0);
        step = lock.step;
        if (nudged_.held || bent != 0.0)
            lean_ += lock.off; // it stays where the finger leaves it
        else if (playing_ && ! hand_.on && jump_ == kNoCue && gain_ > 0.0f)
        {
            align_ = align_ || (gain_ == 1.0f && std::fabs(lock.off) > (first ? kMostAtFirst : kMostOff));
            if (align_)
                jump_ = kernels::indexOf(pos_); // silent for a moment, then piece() moves it
            const double pull = lock.off * grid_.beat / (kPullSeconds * sampleRate_);
            step *= 1.0 - std::clamp(pull, -kMostPull, kMostPull);
        }
    }
    else
        align_ = false;
    // A turn of TEMPO glides over a few blocks.
    const auto target = kernels::toFixed(std::clamp(step, own * 0.5, own * 1.5));
    constexpr Fixed kGlide = 8; // a block goes an eighth of the way
    const auto rest = target - step_;
    step_ = gain_ == 0.0f || rest / kGlide == 0 ? target : step_ + rest / kGlide;
    run_ = step_ + kernels::toFixed(bent);
}

// ---- the sound ----

void DeckSource::jump() noexcept
{
    const auto frame = std::exchange(jump_, kNoCue);
    const auto from = std::max<std::int64_t>(0, frame - kTapsBefore);
    pos_ = frame << kernels::kFracBits;
    ended_ = false;
    waiting_ = true;
    bool here = window_->ready();
    if (here)
    {
        const bool finished = window_->finished();
        const auto end = window_->end();
        const bool brokeOff = finished && frame == end && frame < frames_;
        here = frame <= end && ! brokeOff && window_->hold(from);
    }
    if (! here)
        window_->want(from);
}

void DeckSource::resample(Fixed pos, Fixed step, float* l, float* r, int n, bool quick) noexcept
{
    const auto end = window_->end();
    const auto fetch = [&](std::int64_t first, int count, float* a, float* b) {
        const auto valid = static_cast<int>(std::clamp<std::int64_t>(end - first, 0, count));
        window_->read(first, valid, a, b);
        std::fill(a + valid, a + count, 0.0f);
        std::fill(b + valid, b + count, 0.0f);
    };
    const auto index = kernels::indexOf(pos), last = kernels::indexOf(pos + step * (n - 1));
    if (step == kernels::kOne && pos == index << kernels::kFracBits)
        return fetch(index, n, l, r);
    const auto first = std::min(index, last) - kTapsBefore;
    const auto count = static_cast<int>(std::min<std::int64_t>(std::max(index, last) + kTapsAfter - first + 1, kScratch));
    fetch(first, count, left_.data(), right_.data());
    const float* const src[2] = {left_.data(), right_.data()};
    float* const dst[2] = {l, r};
    (quick ? kernels::hermite4Checked : kernels::sinc16Checked)(src, 2, count, 0, pos - (first << kernels::kFracBits),
                                                                step, dst, n);
}

void DeckSource::copyOut(float* l, float* r, int n) noexcept
{
    if (shifted_ < 1.0f)
        resample(pos_, run_, l, r, n);
    if (key_ == 0 && shifted_ == 0.0f)
    {
        shifting_ = false;
        return;
    }
    if (! shifting_)
    {
        shifter_->reset();
        shiftPos_ = pos_;
        fed_ = 0;
        splice_ = false;
        shifting_ = true;
    }
    if (key_ != 0 && std::exchange(ratioKey_, key_) != key_)
    {
        // Its first two grains take a window and as much times the ratio, less what lies before the first frame; the
        // third comes half a window later. That and the resampler's taps ahead, its work is the same in every block.
        const double ratio = std::exp2(static_cast<double>(key_) / 12.0);
        if (fed_ > 0)
        {
            fed_ -= static_cast<int>(std::lround(shifter_->readAhead() * (ratio_ - ratio)));
            splice_ = true;
        }
        ratio_ = ratio;
        shifter_->setRatios(1.0, ratio);
        lead_ = static_cast<int>(shifter_->geometry().window * (ratio + 1.0)) + 8;
    }
    const int asked = shifter_->framesNeeded(n);
    const int need = std::min(std::max(asked, std::min(lead_ + n - fed_, 2 * n)), static_cast<int>(shiftIn_[0].size()));
    // After a start or a jump it wants some thirty blocks' frames at once: those are read with four taps, not sixteen.
    const bool refill = asked > 4 * kBlockFrames;
    // It reads ahead, so a change of speed leaves it a little off the playhead. It makes up for that in a fifth of a second.
    const Fixed run = run_ + (splice_ ? 0 : (pos_ + run_ * fed_ - shiftPos_) >> 13);
    for (int i = 0; i < need; i += kBlockFrames)
    {
        const int m = std::min(kBlockFrames, need - i);
        float* const a = shiftIn_[0].data() + i;
        float* const b = shiftIn_[1].data() + i;
        resample(shiftPos_, run, a, b, m, refill);
        if (splice_ && m == kBlockFrames)
        {
            alignas(16) float toL[kBlockFrames], toR[kBlockFrames];
            shiftPos_ = pos_ + run_ * (fed_ + i);
            resample(shiftPos_, run, toL, toR, m, refill);
            for (int k = 0; k < m; ++k)
            {
                const float to = static_cast<float>(k + 1) / kBlockFrames;
                a[k] += (toL[k] - a[k]) * to;
                b[k] += (toR[k] - b[k]) * to;
            }
            splice_ = false;
        }
        shiftPos_ += run * m;
    }
    fed_ += need - n;
    const float* const in[2] = {shiftIn_[0].data(), shiftIn_[1].data()};
    alignas(16) float outL[kBlockFrames], outR[kBlockFrames];
    float* const out[2] = {shifted_ == 1.0f && key_ != 0 ? l : outL, shifted_ == 1.0f && key_ != 0 ? r : outR};
    const int got = shifter_->process(in, need, out, n);
    std::fill(out[0] + got, out[0] + n, 0.0f);
    std::fill(out[1] + got, out[1] + n, 0.0f);
    if (out[0] == l)
        return;
    if (shifted_ == 1.0f) // (the way back starts with this piece)
        resample(pos_, run_, l, r, n);
    const float slope = key_ != 0 ? kSlope : -kSlope;
    for (int i = 0; i < n; ++i)
    {
        shifted_ = std::clamp(shifted_ + slope, 0.0f, 1.0f);
        l[i] += (outL[i] - l[i]) * shifted_;
        r[i] += (outR[i] - r[i]) * shifted_;
    }
}

void DeckSource::letGo() noexcept
{
    pos_ = kernels::toFixed(hand_.place);
    gain_ = hand_.level;
    waiting_ = ! window_->ready();
    if (waiting_)
        gain_ = 0.0f;
    hand_ = {};
    shifting_ = false;
    shifted_ = key_ != 0 ? 1.0f : 0.0f;
    align_ = playing_;
    lean_ = 0.0;
}

bool DeckSource::scratch(float* l, float* r, int n) noexcept
{
    constexpr int kPiece = 16;
    bool sounds = false;
    for (int at = 0; at < n; at += kPiece)
    {
        const int m = std::min(kPiece, n - at);
        auto& h = hand_;
        std::fill(l + at, l + at + m, 0.0f);
        std::fill(r + at, r + at + m, 0.0f);
        if (! window_->ready())
        {
            h.speed = 0.0;
            h.level = 0.0f;
            continue;
        }
        const double own = static_cast<double>(step_) / kFixedOne;
        if (h.held)
        {
            const double target = std::clamp(h.origin + drag_.load(std::memory_order_relaxed) * h.share, 0.0,
                                             static_cast<double>(frames_));
            h.speed += (kFollow * kFollow * (target - h.place) - 2.0 * kFollow * h.speed) * m;
        }
        else
            h.speed += ((playing_ ? own : 0.0) - h.speed) * kMotor * m;
        const auto end = static_cast<double>(window_->end() - (window_->finished() ? 0 : kTapsAfter + 1));
        h.speed = std::clamp(h.speed, -std::min(kFastest, h.place / m),
                             std::clamp((end - h.place) / m, 0.0, kFastest));
        const double fast = std::fabs(h.speed);
        const float level = fast < kStill ? 0.0f : static_cast<float>(std::min(1.0, fast / kFullSpeed));
        if (level > 0.0f || h.level > 0.0f)
        {
            const auto pos = kernels::toFixed(h.place), step = kernels::toFixed(h.speed);
            const auto first = std::min(kernels::indexOf(pos), kernels::indexOf(pos + step * (m - 1))) - kTapsBefore;
            if (! window_->hold(std::max<std::int64_t>(0, first)))
            {
                const auto back = static_cast<std::int64_t>(kBackSeconds * sampleRate_);
                window_->want(std::max<std::int64_t>(0, first - back));
                h.speed = 0.0;
                h.level = 0.0f;
                continue;
            }
            resample(pos, step, l + at, r + at, m);
            const float slope = (level - h.level) / static_cast<float>(m);
            for (int i = 0; i < m; ++i)
            {
                h.level += slope;
                l[at + i] *= h.level;
                r[at + i] *= h.level;
            }
            h.level = level;
            sounds = true;
        }
        h.place += h.speed * m;
        if (h.held)
            continue;
        const bool there = playing_ ? std::fabs(own - h.speed) < 0.003 * own || h.place >= end : level == 0.0f;
        if (there)
        {
            h.level = playing_ && h.place < end ? 1.0f : 0.0f; // (full from kFullSpeed on)
            letGo(); // the rest of the block is silent when it paused, and goes on in piece() when it plays
            const int rest = n - at - m;
            std::fill_n(l + at + m, rest, 0.0f);
            std::fill_n(r + at + m, rest, 0.0f);
            if (rest > 0 && gain_ > 0.0f)
            {
                resample(pos_, run_, l + at + m, r + at + m, rest);
                pos_ += run_ * rest;
            }
            break;
        }
    }
    if (hand_.on)
        pos_ = kernels::toFixed(hand_.place);
    return sounds;
}

bool DeckSource::piece(const BlockContext& ctx, int at, float* l, float* r, int& n) noexcept
{
    if (gain_ == 0.0f && jump_ != kNoCue)
        jump();
    const bool ready = window_->ready();
    const bool finished = ready && window_->finished(); // before end(): it is the last one then
    const auto end = window_->end();
    auto index = kernels::indexOf(pos_);
    if (waiting_ && ready && (finished || end - index >= startFrames_))
        waiting_ = false;
    if (waiting_ && gain_ == 0.0f)
        return false;
    if (gain_ == 0.0f)
    {
        shifting_ = false;
        shifted_ = key_ != 0 ? 1.0f : 0.0f;
        if (std::exchange(align_, align_ && ! playing_) && playing_ && locked())
        {
            const auto lock = lockAt(ctx, at);
            double place = static_cast<double>(pos_) / kFixedOne - lock.off * grid_.beat;
            const auto from = [&] { return std::max<std::int64_t>(0, static_cast<std::int64_t>(place) - kTapsBefore); };
            if (place < 0.0 || ! window_->hold(from()))
                place += lock.unit * grid_.beat;
            pos_ = kernels::toFixed(place);
            index = kernels::indexOf(pos_);
        }
    }

    // The output frames the decoded song still gives. The key shifter reads ahead of the playhead.
    const auto ahead = key_ != 0 ? static_cast<std::int64_t>(shiftIn_[0].size()) * ((run_ >> kernels::kFracBits) + 1) : 0;
    const auto stop = finished ? end : end - kTapsAfter - 1 - ahead;
    const auto left = (stop << kernels::kFracBits) - pos_;
    // (Most often far more than a block needs: only the last ones are counted, a division costs an A9 many.)
    constexpr Fixed kPlenty = 4 * kFadeFrames;
    const auto room = left <= 0 ? 0 : left >= run_ * kPlenty ? kPlenty : (left + run_ - 1) / run_;
    if (room == 0 && (playing_ || gain_ > 0.0f))
    {
        gain_ = 0.0f;
        if (finished && jump_ == kNoCue)
        {
            playing_ = cueing_ = false;
            ended_ = true;
        }
        else
            waiting_ = true;
        n = 1; // look again from here
        return false;
    }
    const bool dry = ! finished && room <= 2 * kFadeFrames;
    const bool on = playing_ && jump_ == kNoCue && ! dry;
    if (gain_ == 0.0f && ! on)
    {
        waiting_ = waiting_ || (playing_ && dry);
        return false;
    }
    n = static_cast<int>(std::min<std::int64_t>(n, room));
    const float target = on ? 1.0f : 0.0f;
    if (gain_ != target) // kFadeFrames is a power of two, so the ramp ends on 0 and 1 exactly
        n = std::min(n, std::max(1, static_cast<int>(std::fabs(target - gain_) * kFadeFrames)));

    if (! window_->hold(std::max<std::int64_t>(0, index - kTapsBefore)))
    {
        jump_ = index; // (it cannot be: the place is held since it began)
        gain_ = 0.0f;
        n = 1;
        return false;
    }
    copyOut(l, r, n);
    if (gain_ != target)
    {
        const float slope = on ? kSlope : -kSlope;
        for (int i = 0; i < n; ++i)
        {
            gain_ += slope;
            l[i] *= gain_;
            r[i] *= gain_;
        }
    }
    pos_ += run_ * n;
    return true;
}

bool DeckSource::render(const BlockContext& ctx, float* l, float* r) noexcept
{
    takeCommands(ctx);
    const auto from = here();
    const int frames = std::min(ctx.frames, kBlockFrames);
    bool sounds = false;
    int at = 0, next = 0;
    while (at < frames)
    {
        while (next < hitCount_ && hits_[static_cast<std::size_t>(next)].frame <= at)
            act(hits_[static_cast<std::size_t>(next++)]);
        int n = frames - at;
        if (next < hitCount_)
            n = std::min(n, hits_[static_cast<std::size_t>(next)].frame - at);
        const bool wrote = hand_.on ? scratch(l + at, r + at, n) : piece(ctx, at, l + at, r + at, n);
        if (wrote && ! sounds)
        {
            std::fill(l, l + at, 0.0f);
            std::fill(r, r + at, 0.0f);
            sounds = true;
        }
        else if (! wrote && sounds)
        {
            std::fill(l + at, l + at + n, 0.0f);
            std::fill(r + at, r + at + n, 0.0f);
        }
        at += n;
    }
    while (next < hitCount_) // (a block shorter than their frames)
        act(hits_[static_cast<std::size_t>(next++)]);
    hitCount_ = 0;
    sounds = playPad(ctx, from, l, r, sounds);
    publish();
    return sounds;
}

bool DeckSource::playPad(const BlockContext& ctx, std::int64_t from, float* l, float* r, bool sounds) noexcept
{
    for (PadField f; padFields_.pop(f);)
        pad_->onField(f.field, f.value, f.b);
    if (ctx.frames != kBlockFrames)
        return sounds;
    const bool busy = pad_->engaged() || pad_->running() || pad_->rolling();
    if (! sounds && ! busy)
        pad_->skipOutputBlock();
    else
    {
        if (! sounds)
        {
            std::fill(l, l + kBlockFrames, 0.0f);
            std::fill(r, r + kBlockFrames, 0.0f);
        }
        // Its delays and loops keep to the song's beats once they are known, else to DriftOS's.
        padBlock_ = ctx;
        if (grid_.known())
        {
            constexpr double kAhead = 4096.0; // whole bars: a song's first downbeat may come late
            padBlock_.bpm = static_cast<double>(step_) / kFixedOne * base::kEngineRate * 60.0 / grid_.beat;
            padBlock_.playing = playing_ && ! hand_.on;
            padBlock_.ppqStart = grid_.beatsAt(static_cast<double>(from)) + kAhead;
            padBlock_.ppqEnd = padBlock_.ppqStart;
            if (padBlock_.playing)
                padBlock_.ppqEnd += padBlock_.bpm * kBlockFrames / (60.0 * base::kEngineRate);
        }
        padContext_.sampleRate = base::kEngineRate;
        padContext_.bpm = padBlock_.bpm;
        padContext_.transportRunning = padBlock_.playing;
        padContext_.ppqStart = padBlock_.ppqStart;
        padContext_.triggerOffset.fill(-1);
        padContext_.blockIndex = ctx.blockIndex;
        pad_->process(l, r);
        sounds = true;
    }
    padActive_.store(pad_->engaged() || pad_->rolling(), std::memory_order_relaxed);
    padX_.store(pad_->x(), std::memory_order_relaxed);
    padY_.store(pad_->y(), std::memory_order_relaxed);
    marbleSteps_.store(pad_->marbleSteps(), std::memory_order_relaxed);
    return sounds;
}

void DeckSource::publish() noexcept
{
    constexpr auto kNow = std::memory_order_relaxed;
    position_.store(here(), kNow);
    shownPlaying_.store(playing_, kNow);
    shownCueing_.store(cueing_, kNow);
    shownWaiting_.store(hand_.on ? ! window_->ready() : waiting_, kNow);
    shownHeld_.store(hand_.on, kNow);
    const auto speed = [this](Fixed step) { return static_cast<float>(static_cast<double>(step) * perStep_); };
    shownSpeed_.store(speed(step_), kNow);
    shownBend_.store(speed(run_ - step_), kNow);
    shownKey_.store(key_, kNow);
    seekDone_.store(seekSeen_, std::memory_order_release);
}
} // namespace engine::sources
