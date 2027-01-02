#include "engine/sources/DeckSource.h"

#include "base/simd/F32x4.h"
#include "dsp/stretch/WsolaStretcher.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/XyFx.h"
#include "model/Enums.h"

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
constexpr double kGridPull = 0.0005; // under one cent while settling a small change to the beat estimate
// The hand, per output frame
constexpr double kFollow = 320.0 / base::kEngineRate, kFollowSlow = 70.0 / base::kEngineRate; // without overshoot
constexpr double kSlowPace = 0.25, kPace = 0.85; // of the song's own speed: the one below, the other above
constexpr double kRestedPace = 0.85;              // … taken for the first report of a finger that lay still
constexpr std::int64_t kRestedNs = 100'000'000;
constexpr std::int64_t kCloseNs = 6'250'000;   // closely spaced live jog reports
constexpr std::int64_t kRegularNs = 9'000'000; // allow some jitter at 125 reports per second
constexpr std::int64_t kWheelBlockNs = static_cast<std::int64_t>(kBlockFrames * 1e9 / base::kEngineRate);
constexpr double kWheelFollow = 280.0 / base::kEngineRate;
constexpr double kTurnFade = 1.0 / (0.05 * base::kEngineRate);
constexpr std::int64_t kReportNs = 3'000'000;    // the panel's own rate: closer together they say nothing new
// One screen frame plus a panel report, so both ends of a stroke segment have arrived.
constexpr std::int64_t kLateNs = 21'000'000;
constexpr double kLateShare = 0.2;               // … but a finger that sets off counts at once, and by so much of the
                                                 // time that passes the later
constexpr double kMotor = 25.0 / base::kEngineRate; // let go: back at its speed in about 0.1 s
constexpr double kFullSpeed = 0.25, kStill = 0.005;   // … : full level from here, silent below
constexpr double kBackSeconds = 1.0;       // decoded before a place the hand pulled back to
constexpr double kBeforeSeconds = 0.5;     // … before one it was set to
constexpr double kBridgeSeconds = 0.1;     // of a kept cue, to start a synced song on the beat inside it: the stick's turn
constexpr std::int64_t kNearEdge = 1024;   // song frames: so close to the oldest one kept it falls silent
// NUDGE
constexpr double kNudgeFollow = 40.0 / base::kEngineRate; // the finger's speed is followed within about 50 ms
constexpr double kNoBend = 1e-4;                          // of the speed: over

// each(i, g) for four frames at a time and one(i, g) for the last ones; g is `from` + `slope` · (1, 2, 3 …), in 0 … 1.
template <typename Each, typename One>
APP_ALWAYS_INLINE void ramp(float from, float slope, int n, Each&& each, One&& one) noexcept
{
    using base::simd::F32x4;
    const F32x4 none = F32x4::zero(), full = F32x4::splat(1.0f), stride = F32x4::splat(4.0f * slope);
    F32x4 g = F32x4::set(from + slope, from + 2.0f * slope, from + 3.0f * slope, from + 4.0f * slope);
    int i = 0;
    for (; i + 4 <= n; i += 4, g = g + stride)
        each(i, base::simd::min(base::simd::max(g, none), full));
    for (; i < n; ++i)
        one(i, std::clamp(from + slope * static_cast<float>(i + 1), 0.0f, 1.0f));
}

// `to` goes over into `other` as far as the ramp says.
void blend(float* to, const float* other, float from, float slope, int n) noexcept
{
    using base::simd::F32x4;
    ramp(
        from, slope, n,
        [&](int i, F32x4 g) {
            const F32x4 x = F32x4::load(to + i);
            (x + (F32x4::load(other + i) - x) * g).store(to + i);
        },
        [&](int i, float g) { to[i] += (other[i] - to[i]) * g; });
}

void fade(float* l, float* r, float from, float slope, int n) noexcept
{
    using base::simd::F32x4;
    ramp(
        from, slope, n,
        [&](int i, F32x4 g) {
            (F32x4::load(l + i) * g).store(l + i);
            (F32x4::load(r + i) * g).store(r + i);
        },
        [&](int i, float g) {
            l[i] *= g;
            r[i] *= g;
        });
}
} // namespace

DeckSource::DeckSource(std::shared_ptr<dsp::SongWindow> window, std::int64_t frames, double sampleRate,
                       std::shared_ptr<const dsp::SongGrid> grid, std::shared_ptr<const dsp::CueCache> cueCache)
    : window_(std::move(window)), frames_(frames), sampleRate_(std::min(sampleRate, kMaxRate)),
      still_(kStill * (sampleRate_ / base::kEngineRate)),
      levelSlope_(1.0 / ((kFullSpeed - kStill) * (sampleRate_ / base::kEngineRate))),
      startFrames_(std::min(static_cast<std::int64_t>(kStartSeconds * sampleRate_), window_->capacity() / 4)),
      perStep_(base::kEngineRate / (sampleRate_ * kFixedOne)),
      shared_(std::move(grid)), cueCache_(std::move(cueCache)),
      step_(kernels::toFixed(sampleRate_ / base::kEngineRate)), run_(step_),
      pad_(std::make_unique<fxbank::XyFx>()) // rt-ok: a worker or the message thread
{
    for (auto& cue : hot_)
        cue.store(kNoCue, std::memory_order_relaxed);
    auto shifter = dsp::stretch::WsolaStretcher::make();
    shifter_.reset(static_cast<dsp::stretch::GrainStretcher*>(shifter.release()));
    shifter_->setSpread(true);
    shifter_->prepare(base::kEngineRate, kBlockFrames, 2);
    reach_ = shifter_->geometry().window * 7 / 2 + 8 * kBlockFrames; // (at the highest key; and a block's)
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
    s.loop = {shownIn_.load(kNow), shownOut_.load(kNow), shownReturn_.load(kNow),
              shownLoop_.load(kNow), shownSlip_.load(kNow), shownError_.load(kNow)};
    s.speed = static_cast<double>(shownSpeed_.load(kNow));
    s.bend = static_cast<double>(shownBend_.load(kNow));
    s.key = shownKey_.load(kNow);
    s.padActive = padActive_.load(kNow);
    s.padX = padX_.load(kNow);
    s.padY = padY_.load(kNow);
    s.marbleSteps = marbleSteps_.load(kNow);
    return s;
}

dsp::BeatGrid DeckSource::beatGrid() const noexcept
{
    dsp::BeatGrid grid;
    std::uint32_t seen = 0;
    if (shownPlaying_.load(std::memory_order_relaxed) && sync_.load(std::memory_order_relaxed) &&
        shownGrid_.read(grid, seen) && grid.known())
        return grid;
    if (shared_)
    {
        seen = 0;
        shared_->read(grid, seen);
    }
    return grid;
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

void DeckSource::grab(bool on, Grip grip) noexcept
{
    const auto prior = grab_.load(std::memory_order_relaxed);
    // A quick cut and its lift can arrive in one MIDI batch. Preserve the
    // counts ahead of the lift. On overflow, fall back to immediate release.
    if (! on && grip == Grip::Platter && (prior & kPlatter) && reports_.push({0, 0, prior, true}))
        return;
    if (on)
        drag_.store(0.0, std::memory_order_relaxed);
    const auto serial = (prior >> 3) + 1;
    const bool platter = on && grip == Grip::Platter;
    const bool nudge = ! platter && nudge_.load(std::memory_order_relaxed);
    grab_.store(serial << 3 | (platter ? kPlatter : 0u) | (nudge ? 2u : 0u) | (on ? 1u : 0u),
                std::memory_order_release);
}

void DeckSource::drag(double frames, std::int64_t timeNs, midi_rt::SurfaceMotion::Cursor cursor) noexcept
{
    const bool sent = reports_.push({frames, timeNs, grab_.load(std::memory_order_relaxed), false, cursor});
    drag_.store(frames, std::memory_order_release);
    missedDrag_.store(! sent, std::memory_order_release);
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
    if (e.kind == notes::NoteKind::Choke && e.pad >= 0) // SHIFT + pad (a choke group's names no pad)
        return halt();
    const bool cueEnds = e.cueHeld && e.kind == notes::NoteKind::Off;
    if ((e.kind != notes::NoteKind::On && ! cueEnds) || hitCount_ >= kHits)
        return;
    Command c;
    c.frame = std::min<int>(e.frame, kBlockFrames - 1);
    if (cueEnds)
    {
        c.what = Do::EndHotCue;
        c.value = e.hotCuePad();
    }
    else if (e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger)
    {
        // The router resolves separately timed notes before their step's locks expire.
        if (e.notesLater)
            return;
        int key = e.absoluteNote;
        if (key < 0)
        {
            if (! e.locks || ! e.locks->values)
                return;
            float value = 0;
            if (e.locks->get(static_cast<int>(model::LockSlot::MidiVelocity), value) && value < 0.5f)
                return;
            if (e.locks->get(static_cast<int>(model::LockSlot::MidiNote), value))
                key = static_cast<int>(std::lround(value));
            else if (e.locks->get(static_cast<int>(model::LockSlot::Slice), value) && value >= 0 && value < kHotCues)
                key = model::kFirstDeckCue + static_cast<int>(value + 0.5f);
        }
        if (! model::isDeckCueKey(key))
            return; // a plain trigger never toggles PLAY
        c.what = Do::RecallHotCue;
        c.value = key - model::kFirstDeckCue;
    }
    else if (e.source == notes::NoteSource::Pad || e.source == notes::NoteSource::Midi)
    {
        switch (e.deck)
        {
            case notes::DeckPad::Play: c.what = Do::Toggle; break;
            case notes::DeckPad::HotCue:
                c.what = e.cueHeld                              ? Do::HoldHotCue
                         : e.source == notes::NoteSource::Midi ? Do::RecallHotCue
                                                                : Do::HotCue;
                c.value = e.hotCuePad();
                break;
            case notes::DeckPad::ClearHotCue: c.what = Do::ClearHotCue, c.value = e.pad; break;
            case notes::DeckPad::Key: c.what = Do::Key, c.value = e.semitones; break;
        }
    }
    else
        return;
    hits_[static_cast<std::size_t>(hitCount_++)] = c;
}

// A fade, then a pause, SLIP's song included.
void DeckSource::halt() noexcept
{
    rest();
    playing_ = cueing_ = false;
    launch_ = Launch::Off;
    hand_.held = nudged_.held = false;
    diversion_ = Slip::Off;
    loop_.returning = -1;
}

void DeckSource::allNotesOff(int) noexcept
{
    halt();
    hitCount_ = 0;
    pad_->stop();
}

void DeckSource::transportStopped(bool all) noexcept
{
    if (! followStop_.load(std::memory_order_relaxed))
        return;
    halt();
    if (all) // the first STOP lets an echo of the pad ring out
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

DeckSource::Fixed DeckSource::heading() const noexcept
{
    return chase_ >= 0 ? chase_ : jump_ != kNoCue ? jump_ * kernels::kOne : pos_;
}

std::int64_t DeckSource::here() const noexcept { return std::min(kernels::indexOf(heading()), frames_); }

// The place it was running to unheard is now one it waits at.
void DeckSource::rest() noexcept
{
    if (chase_ < 0)
        return;
    if (jump_ != kNoCue)
        jump_ = here();
    else
        pos_ = chase_;
    chase_ = -1;
}

void DeckSource::goTo(std::int64_t frame) noexcept
{
    launch_ = Launch::Off;
    if (hand_.on)
        letGo();
    loop_.active = false;
    diversion_ = Slip::Off;
    loop_.returning = chase_ = -1;
    jump_ = frame;
    lean_ = 0.0;
}

void DeckSource::switchTo(bool on) noexcept
{
    if (! on && playing_ && ! loop_.active && ! cueing_)
        divert(Slip::Pause);
    if (! on)
        rest();
    if (on && ! playing_ && diversion_ == Slip::Pause && loop_.returning >= frames_ * kernels::kOne)
        goTo(frames_); // SLIP's song has ended unheard
    if (on && ! playing_ && jump_ >= frames_)
    {
        // PLAY during the end-of-SLIP fade starts the new timeline immediately.
        // Finish fading the old loop, then enter the new run at the elapsed frame.
        jump_ = 0;
        if (gain_ > 0.0f)
            chase_ = 0;
    }
    if (on && ended_ && jump_ == kNoCue) // from the top again; a file that broke off is tried again where it did
        jump_ = frames_ - kernels::indexOf(pos_) < static_cast<std::int64_t>(sampleRate_) ? 0 : kernels::indexOf(pos_);
    if (on && ! playing_)
    {
        started_ = 0; // a STOP and new PLAY can share a block
        if (hand_.held && hand_.share < 1.0) // NUDGE has placed it: from here on the finger bends its speed
        {
            nudged_ = {true, finger_.target, 0.0};
            letGo();
        }
        align_ = true;
        lean_ = 0.0;
        // A STOP still fading to its cue can receive PLAY before the fade has ended.
        const bool fromCue = gain_ == 0.0f || jump_ != kNoCue;
        launch_ = ! cueing_ && fromCue && diversion_ != Slip::Pause ? Launch::Play : Launch::Off;
    }
    playing_ = on;
    if (! on)
        launch_ = Launch::Off;
    if (on)
    {
        returnFrom(Slip::Pause);
        if (loop_.active && diversion_ == Slip::Off)
            divert(Slip::Loop);
    }
}

std::int64_t DeckSource::onBeat(std::int64_t frame) const noexcept
{
    if (quantize_.load(std::memory_order_relaxed) && grid_.known())
        frame = std::llround(grid_.frameOf(std::round(grid_.beatsAt(base::toDouble(frame)))));
    return std::clamp<std::int64_t>(frame, 0, frames_);
}

void DeckSource::mark(int hotCue, std::int64_t frame) noexcept
{
    (hotCue < 0 ? cue_ : hot_[static_cast<std::size_t>(hotCue)]).store(frame, std::memory_order_relaxed);
    marks_.push({hotCue, frame}); // (full: the project keeps the cue it had)
}

void DeckSource::divert(Slip reason) noexcept
{
    if (! loop_.slip || ! playing_)
        return;
    if (diversion_ == Slip::Off)
        loop_.returning = heading();
    diversion_ = reason;
}

void DeckSource::returnFrom(Slip reason) noexcept
{
    if (diversion_ != reason)
        return;
    diversion_ = Slip::Off;
    const auto target = std::exchange(loop_.returning, Fixed {-1});
    if (reason == Slip::Hot && ended_) // the cue played to the file's end, its song did not
        playing_ = true;
    if (target >= frames_ * kernels::kOne)
    {
        goTo(frames_);
        playing_ = cueing_ = false;
        return;
    }
    relocate(target, true);
}

// Where its window has to begin for it to play from `from` on: a loop's beginning stays in it, wherever in it the song is.
std::int64_t DeckSource::firstFor(std::int64_t from) const noexcept
{
    return loop_.active ? std::min(from, std::max<std::int64_t>(0, kernels::indexOf(loop_.in) - kTapsBefore)) : from;
}

bool DeckSource::keep(std::int64_t from) noexcept
{
    const auto first = firstFor(from);
    return window_->hold(first, static_cast<int>(from - first));
}

// A decoded loop boundary keeps its sub-frame phase and gain. A place that has to be decoded first is a jump like any
// other: a fade, and silence until it is there. `runsOn`: the song goes on from the place meanwhile and comes back on
// time.
void DeckSource::relocate(Fixed target, bool runsOn) noexcept
{
    if (hand_.on)
        letGo();
    chase_ = -1;
    const auto frame = kernels::indexOf(target);
    if (window_->ready() && frame < window_->end() && keep(std::max<std::int64_t>(0, frame - kTapsBefore)))
    {
        shifting_ = ended_ = false;
        align_ = playing_ && gain_ == 0.0f;
        leaves_ = 0;
        joining_ = kJoin;
        joinL_ = tailL_;
        joinR_ = tailR_;
        pos_ = target;
        jump_ = kNoCue;
        waiting_ = cueActive_ = false;
        return;
    }
    jump_ = frame;
    align_ = playing_;
    if (runsOn && playing_)
        chase_ = target;
}

// Blend from the outgoing sample without consuming any extra song time.
void DeckSource::smoothJoin(float* l, float* r, int n) noexcept
{
    for (int i = 0; i < n && joining_ > 0; ++i, --joining_)
    {
        const float mix = static_cast<float>(joining_) / kJoin;
        l[i] += mix * (joinL_ - l[i]);
        r[i] += mix * (joinR_ - r[i]);
    }
    tailL_ = l[n - 1];
    tailR_ = r[n - 1];
}

void DeckSource::followLoop() noexcept
{
    const auto length = loop_.out - loop_.in;
    const auto past = pos_ - loop_.out;
    const auto target = loop_.in + (past < length ? past : past % length);
    wrapped_ += pos_ - target;
    relocate(target);
}

void DeckSource::loopCommand(base::LoopAction action, int eighths) noexcept
{
    using Action = base::LoopAction;
    using Error = base::LoopError;
    const auto reject = [this](Error error) {
        loop_.error = error;
        errorFrames_ = 2 * base::kEngineRate;
    };
    loop_.error = Error::None;
    if (action == Action::Slip)
    {
        loop_.slip = ! loop_.slip;
        if (! loop_.slip)
        {
            diversion_ = Slip::Off;
            loop_.returning = -1;
        }
        else if (loop_.active)
            divert(Slip::Loop);
        return;
    }
    if (action == Action::Reloop && loop_.active)
    {
        loop_.active = false;
        returnFrom(Slip::Loop);
        return;
    }
    if (diversion_ == Slip::Pause)
    {
        // Setting a loop while parked takes over from the suspended playback.
        diversion_ = Slip::Off;
        loop_.returning = -1;
    }
    const Fixed end = frames_ * kernels::kOne;
    Fixed mark = onBeat(here()) * kernels::kOne;
    if ((action == Action::In || (action == Action::Auto && ! loop_.active)) && playing_ && jump_ == kNoCue &&
        mark < pos_ && grid_.known() && quantize_.load(std::memory_order_relaxed))
    {
        // Right after a seek, the nearest beat can precede the decoder's new window. Never schedule a cold rewind for
        // the first wrap. Keep playing up to the next grid point.
        const auto pin = std::max<std::int64_t>(0, kernels::indexOf(mark) - kTapsBefore);
        const auto head = std::max<std::int64_t>(0, kernels::indexOf(pos_) - kTapsBefore);
        if (! window_->ready() || ! window_->hold(pin, static_cast<int>(head - pin)))
            mark = std::llround(grid_.frameOf(std::ceil(grid_.beatsAt(kernels::fromFixed(pos_))))) * kernels::kOne;
    }
    auto first = loop_.in;
    auto length = loop_.out - first;
    auto beats = loopBeats_;
    switch (action)
    {
        case Action::In:
            if (mark >= end)
                return reject(Error::End);
            loopBeats_ = 0;
            loop_.in = mark;
            loop_.out = -1;
            loop_.active = false;
            if (diversion_ == Slip::Loop)
            {
                loop_.returning = -1;
                diversion_ = Slip::Off;
            }
            return;
        case Action::Out:
            if (! loop_.pending())
                return;
            length = mark - first;
            if (grid_.known() && quantize_.load(std::memory_order_relaxed))
            {
                // Both marks on a beat: so many beats, which SYNC can keep to.
                const double marked = kernels::fromFixed(length) / grid_.beat, whole = std::round(marked);
                if (length == 0 || (whole > 0.0 && std::fabs(marked - whole) < kMostAtFirst))
                    beats = std::max(whole, 1.0);
            }
            break;
        case Action::Auto:
            if (! grid_.known())
                return reject(Error::Grid);
            if (eighths < 1 || eighths > 512)
                return;
            if (! loop_.active)
                first = mark;
            beats = eighths / 8.0;
            break;
        case Action::Half:
        case Action::Double:
            if (! loop_.active)
                return;
            beats *= action == Action::Half ? 0.5 : 2.0;
            length = action == Action::Half ? length / 2 : length * 2;
            break;
        case Action::Reloop:
            if (first < 0 || loop_.out <= first)
                return;
            break;
        case Action::Slip: return;
    }
    if (beats > 0 && grid_.known())
    {
        const auto whole = lengthOf(beats, first);
        if (action != Action::Out || whole <= end - first)
            length = whole;
        else
            beats = 0; // the end of the file is where LOOP OUT was pressed
    }
    if (! validLoop(first, length))
        return;
    rest();
    // The clock does not loop. A dotted length such as 1.5 beats must come back in phase
    // every half beat, including when HALVE or DOUBLE changes its length.
    if (action == Action::Auto)
        loopUnit_ = (eighths & -eighths) / 8.0;
    else if (beats > 0 && (action == Action::Half || action == Action::Double))
        loopUnit_ *= action == Action::Half ? 0.5 : 2.0;
    loopBeats_ = beats;
    loop_.in = first;
    loop_.out = first + length;
    loop_.active = true;
    if (action == Action::Reloop)
        playing_ = true;
    divert(Slip::Loop);
    if (action == Action::Reloop || ! playing_ || jump_ != kNoCue)
        relocate(first);
    else if (pos_ >= loop_.out)
        followLoop();
    if (action == Action::Reloop && beatLoop())
        align_ = locked();
}

// From where the song is now, which the interface knows only from a moment ago.
void DeckSource::beatJump(int beats) noexcept
{
    if (! grid_.known())
        return;
    const auto from = kernels::fromFixed(heading());
    const int back = static_cast<int>(from / grid_.beat);
    const int ahead = static_cast<int>(std::max(0.0, static_cast<double>(frames_ - 1) - from) / grid_.beat);
    const int by = std::clamp(beats, -back, ahead);
    if (by == 0)
        return;
    loop_.active = false;
    diversion_ = Slip::Off;
    loop_.returning = -1;
    relocate(kernels::toFixed(from + by * grid_.beat), true);
}

// So many beats. (A file that is cut to them may lack a part of the last frame.)
DeckSource::Fixed DeckSource::lengthOf(double beats, Fixed first) const noexcept
{
    const auto whole = kernels::toFixed(grid_.beat * beats), room = frames_ * kernels::kOne - first;
    return whole > room && whole - room < kernels::kOne ? room : whole;
}

bool DeckSource::validLoop(Fixed first, Fixed length) noexcept
{
    using Error = base::LoopError;
    if (length < kernels::toFixed(sampleRate_ / 64.0))
        loop_.error = Error::Short;
    else if (length > window_->capacity() / 2 * kernels::kOne)
        loop_.error = Error::Long;
    else if (length > frames_ * kernels::kOne - first)
        loop_.error = Error::End;
    else
        return true;
    errorFrames_ = 2 * base::kEngineRate;
    return false;
}

void DeckSource::act(const Command& c) noexcept
{
    const auto known = [](int i) { return i >= 0 && i < kHotCues; };
    switch (c.what)
    {
        case Do::Start:
            cueing_ = false;
            switchTo(true);
            break;
        case Do::Stop:
            // Stop in one command, even if a held cue, slip or loop was just engaged.
            playing_ = cueing_ = false;
            goTo(cue_.load(std::memory_order_relaxed));
            break;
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
        case Do::Loop:
            loopCommand(c.action, c.value);
            break;
        case Do::Jump:
            beatJump(c.value);
            break;
        case Do::EndHotCue:
            if (c.value == heldCue_) // (another one pressed meanwhile plays on)
                returnFrom(Slip::Hot);
            break;
        case Do::HoldHotCue:
        case Do::HotCue:
        case Do::RecallHotCue:
            if (! known(c.value))
                break;
            if (const auto place = hot_[static_cast<std::size_t>(c.value)].load(std::memory_order_relaxed);
                place == kNoCue)
            {
                if (c.what != Do::RecallHotCue)
                    mark(c.value, onBeat(here()));
            }
            else
            {
                if (c.what == Do::HoldHotCue && loop_.slip && playing_ && ! cueing_)
                {
                    loop_.active = false;
                    divert(Slip::Hot);
                    heldCue_ = c.value;
                    if (! locked())
                        relocate(place * kernels::kOne);
                    else // as without SLIP: silent for a moment, then on the beat
                    {
                        if (hand_.on)
                            letGo();
                        chase_ = -1;
                        jump_ = place;
                        align_ = true;
                    }
                    break;
                }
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
            // Fold by whole octaves in bounded time, including extreme controller values.
            if (key_ > kMaxKey)
                key_ = kMaxKey - 11 + (key_ - kMaxKey - 1) % 12;
            else if (key_ < -kMaxKey)
                key_ = -kMaxKey + 11 + (key_ + kMaxKey + 1) % 12;
            break;
    }
}

void DeckSource::takeGrab(bool on, bool nudge) noexcept
{
    hand_.held = nudged_.held = false;
    if (! on)
    {
        returnFrom(Slip::Scratch);
        return;
    }
    finger_ = {};
    stroke_ = {};
    if (nudge && playing_ && ! hand_.on)
    {
        nudged_ = {true, 0.0, nudged_.speed};
        return;
    }
    launch_ = Launch::Off;
    if (std::exchange(loop_.active, false) && ! playing_) // playing, it takes what is heard, and SLIP's song goes on
        returnFrom(Slip::Loop);
    rest();
    if (jump_ != kNoCue)
    {
        gain_ = 0.0f;
        jump();
    }
    if (playing_)
        divert(Slip::Scratch);
    const bool moving = ! hand_.on && gain_ > 0.0f;
    keyLeaves_ = moving && shifted_ > 0.0f;
    if (! hand_.on)
        hand_.place = kernels::fromFixed(pos_);
    hand_.held = true;
    hand_.levelSlope = levelSlope_;
    hand_.share = nudge ? kFineShare : 1.0;
    hand_.speed = moving ? kernels::fromFixed(run_) : hand_.on ? hand_.speed : 0.0;
    hand_.level = moving ? gain_ : hand_.on ? hand_.level : 0.0f;
    hand_.on = true;
    cueActive_ = false;
    ended_ = false;
    // Leave room to brake. Pulling straight back to the grab frame plays a short
    // backwards chirp even when the hand has stayed completely still.
    hand_.origin = std::clamp(hand_.place + hand_.speed / kFollow, 0.0, base::toDouble(frames_));
    finger_.follow = finger_.wanted = kFollow; // it is stopped at once
    finger_.pace = kRestedPace;
}

// A reversal can only be dated to the gap between opposite counts.
// Average both directions so the tick alignment at either end cancels.
void DeckSource::measureStroke(std::int64_t timeNs, double ticks) noexcept
{
    auto& f = finger_;
    auto& s = stroke_;
    const auto turn = f.timeNs + (timeNs - f.timeNs) / 2;
    const double dt = base::toDouble(turn - s.lastNs) * 1.0e-9;
    const double span = std::fabs(f.at - f.reversalAt);
    const bool inRange = ticks >= 3 && ticks <= 165;
    const bool repeat = inRange && s.lastNs && dt >= 0.035 && dt <= 0.135 &&
                        span >= 0.6 * s.span && span <= 1.65 * s.span &&
                        (s.seconds == 0.0 || (dt >= 0.65 * s.seconds && dt <= 1.5 * s.seconds));
    // The first push has no preceding reversal. Estimate its duration
    // only after seeing a real return count with a distinct timestamp.
    const double moving = base::toDouble(turn - s.firstNs) * 1.0e-9;
    const bool first = inRange && ! s.lastNs && s.firstNs && timeNs > f.timeNs &&
                       moving >= 0.026 && moving <= 0.12;
    if (! repeat && ! first)
        s = {};
    else
    {
        if (s.seconds == 0.0)
        {
            // The first count misses the slow start of the push. Near a
            // smooth reversal distance grows quadratically with time.
            s.seconds = first ? std::clamp(moving / (1.0 - 0.35 / std::sqrt(ticks)), 0.04, 0.135) : dt;
            s.centre = 0.5 * (f.at + f.reversalAt);
            s.displacement = f.at - s.centre;
            // The wheel is already on its return. Advance the initial
            // position and speed together, allowing for the block ramp.
            const double elapsed = base::toDouble(timeNs - turn) * 1.0e-9 - 0.001;
            // A short stroke can spend much of a turn on one count.
            const double limit = first && ticks < 7.0 ? 0.66 : 0.55;
            const double phase = std::clamp(elapsed * std::numbers::pi / s.seconds, -0.44, limit);
            s.velocity = -s.displacement * phase * (1.0 - phase * phase / 6.0);
            s.displacement *= 1.0 - 0.5 * phase * phase;
            if (first)
                s.mix = 0.2;
        }
        else if (! s.priorNs)
        {
            // The first complete interval also measures both endpoints.
            // Correct the centre without a step in the estimated position.
            s.seconds = dt;
            const double shift = 0.5 * (f.at + f.reversalAt) - s.centre;
            s.centre += shift;
            s.displacement -= shift;
        }
        else
        {
            const double half = base::toDouble(turn - s.priorNs) * 0.5e-9;
            s.seconds += 0.14 * (half - s.seconds);
        }
        s.priorNs = s.lastNs;
        constexpr double blocks = static_cast<double>(base::kEngineRate) / kBlockFrames;
        s.rate = std::numbers::pi / (blocks * std::clamp(s.seconds, 0.04, 0.135));
        // Phase lead compensates part of the lag of the average and the
        // damped spring. Allow for the longer spacing of a 125 Hz port.
        const bool slowPort = ticks >= 9 && timeNs - f.closeNs >= 2 * kRestedNs &&
                              f.regularNs && timeNs - f.regularNs < 2 * kRestedNs;
        const bool sparse = ticks < 7 && s.seconds >= 0.075;
        // An unconfirmed return gets less time to coast between counts.
        s.quiet = std::min(first ? 13.0 : 40.0, 8.0 + 2.55 * s.seconds * blocks / ticks);
        s.lead = s.rate * blocks * (slowPort ? 0.012 : sparse ? 0.0104 : 0.0092);
    }
    s.lastNs = turn;
    s.span = span;
}

// Estimate motion about the centre of the stroke. Correct the estimate
// with the measured position at every block so it follows changing speed.
double DeckSource::followStroke(double mean) noexcept
{
    auto& f = finger_;
    auto& s = stroke_;
    const double error = mean - s.centre - s.displacement;
    // Advance by a fraction of a turn. The second term accounts for
    // deceleration near its ends. Reject most of the tick quantization,
    // but keep feeding the error back into both the midpoint and motion.
    const double correction = s.lead * (s.velocity - 0.41 * s.lead * s.displacement) - error;
    s.centre += s.rate * 0.03 * error;
    s.displacement += s.rate * (s.velocity + 0.64 * error);
    s.velocity -= s.rate * s.displacement;
    if (s.mix < 1.0)
        s.mix = std::min(1.0, s.mix + (s.priorNs ? 0.055 : 0.24));
    // Bound the correction even as the timing or width changes.
    const double limit = 0.55 * s.span;
    const double aim = mean + s.mix * std::clamp(correction, -limit, limit);
    // Allow a whole delivery period between counts. If the spring
    // would coast past the count or start a return without another
    // report, brake until the next tick. A slow turn can spend tens
    // of milliseconds on the same tick, so retain its timing for now.
    const double x = hand_.place - hand_.origin;
    if (f.age == 1)
        s.braking = false;
    // A slower turn spends longer on each count. Limit the time that a
    // missing report can sustain motion, even on the smallest strokes.
    if (f.age > 3 && ! s.braking)
    {
        const double margin = 1.4 * f.cursor.framesPerCount * std::fabs(f.step);
        const double rest = x + hand_.speed * (0.002 * base::kEngineRate);
        const bool coast = (rest - f.at) * f.step > margin;
        const bool turn = (f.at - aim) * f.step > margin;
        if (f.age >= s.quiet || (coast && std::fabs(hand_.speed) > 0.4) || (f.age >= 7 && (coast || turn)))
            s.braking = true;
    }
    if (! s.braking)
        return aim;

    if ((f.age >= 53 || (f.age >= 30 && f.turnLeft == 0)) && hand_.level == 0.0f && std::fabs(hand_.speed) < still_)
    {
        // Settle on the actual encoder count only once the pickup is
        // silent. Don't play the small correction backwards.
        hand_.place = std::clamp(hand_.origin + f.at, 0.0, base::toDouble(frames_));
        hand_.speed = 0.0;
        s = {};
        return f.at;
    }
    // Finish an approaching step. On a longer hold, let the spring
    // dissipate the remaining speed without pulling back to the count.
    if (f.age >= 26)
        return x;
    if ((f.at - x) * f.step > 0 && hand_.speed * f.step > 0)
        return f.at;
    return x - 0.75 * hand_.speed / f.follow;
}

// A turn ends a measured stroke. Its distance distinguishes a few widely
// separated encoder ticks from a continuous drag, even near zero velocity.
void DeckSource::wheelTurn(std::int64_t timeNs) noexcept
{
    auto& f = finger_;
    const double ticks = std::fabs(f.at - f.reversalAt) / f.cursor.framesPerCount;
    const auto elapsed = timeNs - f.reversalNs;
    if (f.reversalNs && elapsed > 0 && elapsed <= kRestedNs * 2)
        f.interval += 0.35 * (base::toDouble(elapsed) * 1.0e-9 - f.interval);
    else
        f.interval = 0.1;
    measureStroke(timeNs, ticks);
    f.reversalAt = f.at;
    f.reversalNs = timeNs;

    // At four or fewer ticks, taking out the wait for another report
    // leaves time for a gentle stop between steps. Repeated quick turns
    // need a firmer response. Ease back to ordinary tracking by seven ticks.
    // Keep the full history for the initial push and for any change of pattern.
    constexpr double perNs = 1.0 / (Finger::kBlocks * static_cast<double>(kWheelBlockNs));
    if (ticks < 7.0)
    {
        const double brisk = std::clamp((0.09 - f.interval) * 30.0, 0.0, 1.0);
        // While learning the interval, keep the response the hand
        // already had. A first short pull need not slow down on its return.
        const double initial = std::min(kWheelFollow, 1.2 * f.wanted);
        f.turnRate = std::max(initial, (66.0 + 54.0 * brisk) / base::kEngineRate);
        f.response = -std::min(1.0, (7.0 - ticks) / 3.0);
        f.recent = -f.response * (0.10 + 0.21 * brisk);
        f.weight = -f.response * perNs;
        f.turnDelayNs = static_cast<std::int64_t>((1.0 + f.response) * (4 * kWheelBlockNs));
    }
    else
    {
        // A regular 125 Hz port has fewer distinct reports to interpolate.
        // Don't add a further wait for one. Coincident timestamps alone
        // never qualify a batch for either live response.
        const auto recent = [timeNs](std::int64_t t) { return t && timeNs >= t && timeNs - t < 2 * kRestedNs; };
        const bool fast = recent(f.closeNs);
        const bool regular = ! fast && ticks >= 9.0 && recent(f.regularNs);
        f.turnRate = 230.0 / base::kEngineRate;
        f.response = fast ? std::min(1.0, (ticks - 7.0) * 0.5) : 0.0;
        f.turnDelayNs = regular ? 0 : static_cast<std::int64_t>((4.0 - f.response) * kWheelBlockNs);
        f.recent = regular ? 0.05 : 0.20 * f.response;
        f.weight = regular ? 1.2 * perNs : 0.0;
        if (! regular)
            f.credit = 0;
    }
}

// A slow, steady drag can start with the very same two counts as a quick
// push. Keep the ordinary smoothing while one speed can explain the reports.
// Allow one tick for rounding at both ends combined and 1 ms of timing error.
void DeckSource::followPush(const Report& report) noexcept
{
    auto& f = finger_;
    auto& s = stroke_;
    constexpr double increment = 0.055;
    if (f.recent > 0.0)
    {
        // Give the newest position more weight gradually, without predicting
        // motion beyond the last count. wheelTurn replaces this on reversal.
        f.recent = std::min(0.35, f.recent + increment);
        return;
    }
    const double elapsed = base::toDouble(report.timeNs - s.firstNs) * 1.0e-6;
    const double tick = f.cursor.framesPerCount;
    if (elapsed <= 1.0 || tick <= 0.0)
        return;
    const double distance = std::fabs(report.frames - s.firstAt);
    if (s.fastestStart > 0.0 && distance - tick > s.fastestStart * (elapsed + 1.0))
        f.recent = increment;
    else if (s.fastestStart == 0.0 || distance + tick < s.fastestStart * (elapsed - 1.0))
        s.fastestStart = (distance + tick) / (elapsed - 1.0);
}

void DeckSource::moveFinger(const Report& report) noexcept
{
    auto& f = finger_;
    const auto since = report.timeNs != 0 && f.timeNs != 0
                           ? report.timeNs - f.timeNs
                           : static_cast<std::int64_t>(f.age * (kBlockFrames * 1e9 / base::kEngineRate));
    const double step = report.frames - f.at;
    if (! f.timeNs && f.cursor.source)
    {
        stroke_.firstNs = report.timeNs;
        stroke_.firstAt = report.frames;
    }
    // Platter counts already measure distance. Retain the tick filter even
    // when several MIDI messages share a timestamp in one USB read.
    if ((grabSeen_ & kPlatter) == 0)
    {
        const double frames = static_cast<double>(std::max(since, kReportNs)) * (base::kEngineRate * 1e-9);
        const double pace = std::fabs(step) / (frames * sampleRate_ / base::kEngineRate);
        f.pace += 0.6 * ((since > kRestedNs ? std::max(pace, kRestedPace) : pace) - f.pace);
        f.wanted = kFollowSlow + (kFollow - kFollowSlow) *
                                     std::clamp((f.pace - kSlowPace) * (1.0 / (kPace - kSlowPace)), 0.0, 1.0);
        // A smooth turn changes speed continuously. A stepped encoder alternates
        // between whole tick counts. Only let a sustained run of closely spaced,
        // smoothly accelerating reports bypass the extra position average. Equal
        // steps can maintain that confidence but never establish it on their own.
        // Compare the steps themselves so timestamp jitter cannot disguise equal ticks.
        const double change = step - f.step;
        const double normal = sampleRate_ * (kReportNs * 1e-9);
        const bool steady = report.timeNs != 0 && f.timeNs != 0 && since > 0 && since <= 4'000'000 &&
                            std::fabs(change - f.change) < 0.095 * normal && (std::fabs(change) > 0.01 || f.steady > 0.8);
        f.change = change;
        f.steady += 0.2 * ((steady ? 1.0 : 0.0) - f.steady);
    }
    // Slower movements on a coarse strip can spend many reports on one tick.
    // Match the damping to the interval between ticks, independent of direction.
    const bool together = (grabSeen_ & kPlatter) && since == 0;
    if (report.timeNs != 0 && f.timeNs != 0 && (since > 0 || together) && since < kRestedNs)
    {
        if (f.cursor.source && since > 0 && since <= kCloseNs)
        {
            // Start following on the first pair of close reports. A
            // one-count tap or a slow port retains its usual response.
            if (! f.closeNs && ! f.reversalNs)
            {
                f.turnLeft = static_cast<int>(0.12 * base::kEngineRate);
                f.turnDelayNs = 3 * kWheelBlockNs;
                f.turnRate = kWheelFollow;
                f.response = 1.0;
            }
            f.closeNs = report.timeNs;
        }
        else if (f.cursor.source && since > kCloseNs && since <= kRegularNs)
            f.regularNs = report.timeNs;
        if (step * f.step < 0.0)
        {
            f.turnLeft = static_cast<int>(0.16 * base::kEngineRate);
            if (f.cursor.source && f.cursor.framesPerCount > 0.0)
                wheelTurn(report.timeNs);
        }
        else if (! f.reversalNs && f.cursor.source && stroke_.firstNs && stroke_.fastestStart >= 0.0 &&
                 step * f.step > 0.0)
        {
            // A batch has no timing information for this estimate.
            if (together || report.timeNs - stroke_.firstNs > 85'000'000)
                stroke_.fastestStart = -1.0;
            else
                followPush(report);
        }
        // One USB read can contain several counts. During a back-and-forth
        // stroke those counts still give us the speed of the hand. On a
        // steady drag, smooth the whole batch as a single position.
        if (! together || f.turnLeft > 0)
        {
            f.spacing += 0.06 * (std::clamp(base::toDouble(since) * 1.0e-6, 3.0, 40.0) - f.spacing);
            f.wanted = std::clamp(655.0 / f.spacing, 40.0, 225.0) / base::kEngineRate;
        }
    }
    f.step = step;
    f.at = report.frames;
    f.timeNs = report.timeNs;
    f.age = 0;
}

void DeckSource::takeReports(std::int64_t nowNs, int frames) noexcept
{
    auto& f = finger_;
    const double last = drag_.load(std::memory_order_acquire); // before the queue: it is in there too, unless that was full
    bool ahead = false;
    // Bound both the normal drain and any read-ahead under continuous input.
    for (std::size_t left = reports_.capacity() + 1; left != 0; --left)
    {
        if (! reported_ && ! reports_.pop(report_))
        {
            // Peek without consuming the UI's confirmation. Re-check a
            // future point on the next block so a cancellation wins.
            if (! f.cursor.source || ! hand_.held || f.lifting || ! nowNs)
                break;
            report_.cursor = f.cursor;
            int delta = 0;
            if (! f.cursor.source->next(report_.cursor, nowNs, report_.timeNs, delta, report_.lift))
                break;
            if (report_.lift)
            {
                // The last counts have already passed the same ordering
                // checks. Use the regular lift below, including its tap guard.
                if (report_.timeNs <= nowNs)
                {
                    f.cursor = report_.cursor;
                    f.lifting = true;
                }
                break;
            }
            report_.frames = f.at + delta * f.cursor.framesPerCount;
            report_.grab = grabSeen_;
        }
        else
            reported_ = true;
        const auto other = static_cast<std::int32_t>(report_.grab - grabSeen_);
        const auto late = nowNs - report_.timeNs;
        const bool timed = other == 0 && nowNs != 0 && report_.timeNs != 0 && late > -kLateNs;
        if (other == 0 && reported_ && f.cursor.source && report_.cursor.source == f.cursor.source &&
            static_cast<std::int32_t>(report_.cursor.serial - f.cursor.serial) <= 0)
        {
            // The controller frame is catching up. Never play a count twice.
            reported_ = false;
            continue;
        }
        if (other == 0 && (timed || report_.cursor.source) && report_.frames == f.at && ! report_.lift)
        {
            f.cursor = report_.cursor;
            reported_ = false;
            continue;
        }
        if (timed && (f.timeNs == 0 || report_.timeNs - f.timeNs > kRestedNs))
            f.lateNs = std::clamp<std::int64_t>(late, 0, kLateNs);
        if (other > 0 || (timed && late < f.lateNs))
        {
            // The first reverse count after a gap already establishes
            // the turn. Keep the normal wait for future reports, lifts,
            // taps and movements that continue in the same direction.
            const bool returning = timed && late >= 0 && f.age >= 12 && stroke_.firstNs && ! stroke_.lastNs &&
                                   ! report_.lift && report_.cursor.source && f.cursor.source == report_.cursor.source &&
                                   (report_.frames - f.at) * f.step < 0.0 && report_.timeNs > f.timeNs &&
                                   report_.timeNs - f.timeNs < kRestedNs && std::fabs(f.at) >= 3.0 * f.cursor.framesPerCount;
            if (! returning)
            {
                ahead = true;
                break;
            }
            f.lateNs = 0;
        }
        if (other == 0)
        {
            if (report_.lift)
                f.lifting = true;
            else
            {
                f.cursor = report_.cursor;
                moveFinger(report_);
                if (f.weight > 0 && f.turnLeft > 0 && stroke_.seconds == 0.0)
                {
                    // The message can arrive between blocks. Credit only
                    // the time beyond the history already used for interpolation.
                    const auto age = std::clamp<std::int64_t>(late - f.lateNs, 0, 4 * kWheelBlockNs);
                    f.credit += f.step * (base::toDouble(age) * f.weight);
                }
            }
        }
        reported_ = false;
    }
    if (! hand_.held && ! nudged_.held)
        return;
    // Successful live reports can be ahead of the latest UI position.
    // Only a lost report should move them back to that position.
    if (! ahead && f.at != last && (! f.cursor.source || missedDrag_.load(std::memory_order_acquire)))
    {
        f.cursor = {};
        moveFinger({last, 0, grabSeen_});
    }
    // Give a final count up to four blocks to start the stroke, even on a
    // tap. A rested wheel can go straight back to the motor.
    if (f.lifting)
    {
        if (f.age >= 4 || f.step == 0.0)
        {
            takeGrab(false, false);
            return;
        }
        // An immediate lift can cut the attack short on a paused deck.
        // Reach unity sooner on this tap, keeping the same silence threshold,
        // smooth level ramp and motor takeover. A new grab resets the curve.
        const bool single = f.at == f.step || (f.age == 0 && hand_.speed == 0.0);
        if (! playing_ && f.cursor.source && ! f.reversalNs && single)
        {
            constexpr double tapFull = 0.20;
            hand_.levelSlope = levelSlope_ * ((kFullSpeed - kStill) / (tapFull - kStill));
        }
    }
    // Reconstruct the measured path at the audio clock. Only a repeated
    // live stroke can add a phase correction to this position below.
    f.target = f.at;
    const auto interval = report_.timeNs - f.timeNs;
    if (ahead && report_.grab == grabSeen_ && f.timeNs != 0 && interval > 0 && interval <= kLateNs)
    {
        const double part = base::toDouble(nowNs - f.lateNs - f.timeNs) / base::toDouble(interval);
        f.target += (report_.frames - f.at) * std::clamp(part, 0.0, 1.0);
    }
    f.age = std::min(f.age + 1, 1 << 20);
    // The live wheel needs only the reporting interval and the device
    // period for an even drag. Ease into the history selected at each
    // reversal so shortening it never jumps a whole block at once.
    constexpr std::int64_t kTurnNs = 19'500'000; // UI-only jog reports
    if (f.cursor.source && f.timeNs)
    {
        const auto delay = f.turnLeft > 0 ? f.turnDelayNs : 8 * kWheelBlockNs;
        // Once the first reversal has established the moving target,
        // waiting for an extra tick would hold it back a second time.
        if (stroke_.seconds > 0.0 && ! stroke_.priorNs)
            f.lateNs = 0;
        else if (f.lateNs || stroke_.seconds == 0.0)
        {
            const auto goal = stroke_.seconds > 0.0 ? 0 : delay;
            f.lateNs += std::clamp<std::int64_t>(goal - f.lateNs, -90'000, 90'000);
        }
    }
    else if ((grabSeen_ & kPlatter) && f.lateNs >= kTurnNs)
        f.lateNs = std::clamp(f.lateNs + (f.turnLeft > 0 ? -30000 : 30000), kTurnNs, kLateNs);
    else
        f.lateNs = std::min(f.lateNs + static_cast<std::int64_t>(kLateShare * kBlockFrames * 1e9 / base::kEngineRate), kLateNs);
    if (nudged_.held)
        return;
    auto& oldest = f.last[static_cast<std::size_t>(f.next)];
    f.sum += f.target - oldest;
    oldest = f.target;
    if (++f.next == Finger::kBlocks)
        f.next = 0;
    const double mean = f.sum / Finger::kBlocks;
    if ((grabSeen_ & kPlatter) == 0)
        f.direct += 0.12 * (std::clamp((f.steady - 0.8) * 6.0, 0.0, 1.0) - f.direct);
    // A pad event can split a block. Keep the same ramp across the pieces.
    double previous = f.aim;
    // A longer push, a shifting centre or a lost live stream ends the pattern.
    if (stroke_.lastNs && (! f.cursor.source || (! stroke_.braking && f.turnLeft == 0) || f.age > 55 ||
                           std::fabs(f.at - f.reversalAt) > 1.65 * stroke_.span ||
                           (stroke_.seconds > 0.0 && std::fabs(mean - stroke_.centre) > stroke_.span)))
        stroke_ = {};
    if (stroke_.seconds > 0.0)
    {
        f.credit = 0;
        f.aim = followStroke(mean);
        if (stroke_.seconds == 0.0)
            previous = f.aim;
    }
    else if (f.recent > 0 && f.turnLeft > 0 && f.cursor.source)
    {
        const double gap = f.target - mean;
        const double share = std::min(1.0, f.turnLeft * kTurnFade);
        double advance = f.recent * gap;
        if (! f.reversalNs)
        {
            // Use the opening half of the 120 ms turn. Ease back into
            // the full history over 32 ms as the hand approaches the end.
            constexpr double remaining = 0.060 * base::kEngineRate;
            constexpr double fade = 0.032 * base::kEngineRate;
            advance *= std::clamp((f.turnLeft - remaining) / fade, 0.0, 1.0);
        }
        if (f.weight > 0)
        {
            // Time already spent waiting for a block matters most on
            // sparse counts. Limit the total correction to the known gap.
            const double room = gap - advance;
            f.credit = std::clamp(f.credit, std::min(0.0, room), std::max(0.0, room));
            advance += f.credit;
            f.credit *= 8.0 / 9.0;
        }
        f.aim = mean + share * advance;
    }
    else
    {
        f.credit = 0;
        f.aim = mean + f.direct * (f.target - mean);
    }
    f.atPiece = f.timeNs != 0 ? previous : f.aim;
    const double distance = f.aim - f.atPiece;
    f.slope = frames == kBlockFrames ? distance * (1.0 / kBlockFrames) : distance / std::clamp(frames, 1, kBlockFrames);
    if (f.timeNs != 0 && frames == kBlockFrames)
    {
        // The four piece ends sample a ramp at 1/4, 1/2, 3/4 and 1. Centre the
        // averaged part on its old block time by shifting 3/8 of the mean step
        // from the oldest weight to the newest. Both weights stay positive.
        const double span = f.target - f.last[static_cast<std::size_t>(f.next)];
        f.atPiece += (1.0 - f.direct) * (0.375 / (Finger::kBlocks - 1)) * span;
    }
}

// NUDGE: what the finger adds to the song's speed, in song frames per output frame.
double DeckSource::bend(double own) noexcept
{
    auto& n = nudged_;
    if (! n.held && n.speed == 0.0)
        return 0.0;
    const double ahead = n.held ? finger_.target - n.drag : 0.0;
    n.speed += (kNudgeFollow * kNudgeFollow * ahead - 2.0 * kNudgeFollow * n.speed) * kBlockFrames;
    n.drag += n.speed * kBlockFrames;
    const double most = kMostBend * own, share = n.speed * kNudgeShare;
    if (! n.held && std::fabs(share) < kNoBend * own)
        n.speed = 0.0;
    return std::clamp(share, -most, most);
}

void DeckSource::takeCommands(const BlockContext& ctx) noexcept
{
    // Stopping the clock must not make an unheard, queued deck suddenly audible.
    if ((launch_ == Launch::Match || launch_ == Launch::Loading) && ! ctx.playing &&
        (! ctx.deckOnly || ctx.stoppedThisBlock))
    {
        if (launch_ == Launch::Loading)
        {
            jump_ = launchFrom_;
            chase_ = -1;
        }
        launch_ = Launch::Off;
        playing_ = false;
    }
    if (shared_ != nullptr)
    {
        const auto mark = beatOne_.load(std::memory_order_relaxed);
        // Keep the first usable grid through playback. Chasing each partial scan bends sustained
        // notes, even with an exact clock. Pausing or explicitly marking beat one takes the latest.
        const bool hold = playing_ && synced_ && mark == beatOneSeen_;
        if (shared_->read(analysis_, gridSeen_, hold) || mark != beatOneSeen_)
        {
            const auto previous = grid_;
            grid_ = analysis_.anchored(mark);
            shownGrid_.publish(analysis_);
            refining_ = hold && grid_.known() && grid_ != previous;
            beatOneSeen_ = mark;
            // A provisional grid can change after many repeats. Keep the IN point and the beat count.
            if (beatLoop() && grid_.known() && grid_.beat != previous.beat)
            {
                const auto length = lengthOf(loopBeats_, loop_.in);
                if (validLoop(loop_.in, length))
                {
                    loop_.out = loop_.in + length;
                    if (pos_ >= loop_.out && jump_ == kNoCue)
                        followLoop();
                }
                else
                    loopBeats_ = 0; // retain the last safe manual interval
            }
        }
    }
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
    if (hand_.held || nudged_.held || reported_ || reports_.sizeApprox() != 0)
        takeReports(ctx.timeNs, ctx.frames);
    steer(ctx);
}

// ---- SYNC ----

bool DeckSource::deckPadHeld() const noexcept
{
    return pad_->held() && pad_->engaged();
}

bool DeckSource::deckPlaying(DeckClock* clock, bool includeFree) const noexcept
{
    if (! playing_ || cueing_)
        return false;
    if (! clock || (! synced_ && ! includeFree))
        return true;
    clock->started = started_; // an existing clock can pass to a song still being analysed
    if (! grid_.known())
        return true;
    const bool sync = locked();
    clock->synced = synced_ && sync;
    // A free song uses the same conversion for its rate, position and loop distance.
    const double perFrame = synced_ ? 0.0 : 1.0 / grid_.beat;
    if (! synced_)
    {
        const double bpm = (60.0 * base::kEngineRate * perFrame) * kernels::fromFixed(run_);
        if (! std::isfinite(bpm) || bpm <= 0)
            return true;
        clock->bpm = bpm;
    }
    // A seek or a hand on the deck temporarily hides its position. The current leader
    // can keep time, but a new follower must wait for a playable position.
    if (waiting_ || launch_ == Launch::Match || hand_.on || jump_ != kNoCue || synced_ != sync)
        return true;
    const double position = kernels::fromFixed(pos_);
    const double quarters = synced_ ? grid_.beatsAt(position) / beats_ : (position - grid_.downbeat) * perFrame;
    if (std::isfinite(quarters))
    {
        // An intro before beat one belongs to the preceding phrase, never a negative locate.
        constexpr double phrase = dsp::BeatGrid::kBar * base::kBarsPerPattern;
        clock->ppq = quarters < 0 ? quarters - phrase * std::floor(quarters / phrase) : quarters;
        clock->songBeat = quarters;
        if (wrapped_ && ! synced_)
            clock->wrapped = kernels::fromFixed(wrapped_) * perFrame;
    }
    return true;
}

// Match the counter at the actual PLAY frame. The first deck has already
// supplied this position to the transport. Only an incoming deck needs to move.
void DeckSource::matchBar(const BlockContext& ctx, int at) noexcept
{
    const double master = ctx.deckBeat() + at * ctx.bpm / (60.0 * base::kEngineRate);
    const double from = kernels::fromFixed(heading());
    const double song = grid_.beatsAt(from) / beats_;
    const double quarter = grid_.beat * beats_;
    const double first = beatLoop() ? kernels::fromFixed(loop_.in) : 0.0;
    const double end = beatLoop() ? kernels::fromFixed(loop_.out) : base::toDouble(frames_);
    // Pick the nearest occurrence. At the file edges the adjacent phrase
    // may be the only playable one. Preserve the fraction of the beat.
    const auto nearest = [&](double period) {
        const double delta = master - song;
        const double length = period * quarter;
        double frame = from + (delta - period * std::round(delta / period)) * quarter;
        if (frame < first && first - frame < 1e-5)
            frame = first;
        if (frame < first)
            frame += length;
        else if (frame >= end)
            frame -= length;
        return frame;
    };
    double frame = nearest(launchBars_ * dsp::BeatGrid::kBar);
    // A short file or a beat loop may have no such bar. Prefer the same
    // beat in any bar, then the same beat phase within the available audio.
    if (frame < first || frame >= end)
        frame = nearest(dsp::BeatGrid::kBar);
    if (frame < first || frame >= end)
        frame = nearest(std::min(beatLoop() ? loopUnit_ : 1.0, std::min(1.0, beats_)) / beats_);
    if (frame < first || frame >= end)
        return;
    align_ = false;
    if (std::abs(frame - from) < 1e-5)
        return;
    // Use the existing asynchronous seek. The target advances at the deck
    // rate during a cold read, so the first audible sample still lines up.
    launchFrom_ = here();
    launch_ = Launch::Loading;
    chase_ = kernels::toFixed(frame);
    jump_ = kernels::indexOf(chase_);
}

DeckSource::Lock DeckSource::lockAt(const BlockContext& ctx, int at) const noexcept
{
    Lock lock;
    const double perFrame = ctx.bpm / (60.0 * base::kEngineRate);
    const double at0 = ctx.deckBeat() + at * perFrame;
    lock.unit = std::min(1.0, beats_);
    if (beatLoop())
        lock.unit = std::min(lock.unit, loopUnit_);
    const double off = grid_.beatsAt(kernels::fromFixed(pos_)) - at0 * beats_ - lean_;
    lock.off = off - lock.unit * std::round(off / lock.unit);
    return lock;
}

// Where SYNC wants it in its loop. At either edge choose the equivalent beat inside the loop so SYNC cannot exit it or
// seek across the song.
DeckSource::Fixed DeckSource::placeInLoop(const Lock& lock) const noexcept
{
    auto offset = pos_ - loop_.in - kernels::toFixed(lock.off * grid_.beat);
    const auto unit = kernels::toFixed(lock.unit * grid_.beat);
    const auto length = loop_.out - loop_.in;
    if (offset < 0)
        offset += unit;
    else if (offset >= length)
        offset -= unit;
    return loop_.in + std::clamp(offset, Fixed {0}, length - 1);
}

// Use the normal loop join for a large phase correction.
void DeckSource::alignLoop(const Lock& lock) noexcept
{
    if (std::abs(kernels::toFixed(lock.off * grid_.beat)) < kernels::kOne)
        align_ = false; // on the beat already, preserve the shifter and the current join
    else
        relocate(placeInLoop(lock));
}

// Half or twice DriftOS's tempo, whatever is nearest to the song's own. Near the middle between two it keeps the one it
// has: a clock from outside is never quite steady.
void DeckSource::pickOctave(double bpm, bool afresh) noexcept
{
    constexpr double kMiddle = std::numbers::sqrt2, kKept = 1.05 * kMiddle;
    const double speed = bpm * grid_.beat / (60.0 * sampleRate_); // of its own, one beat to one of DriftOS's
    if (! afresh && speed * beats_ < kKept && speed * beats_ * kKept > 1.0)
        return;
    beats_ = 1.0;
    while (speed * beats_ > kMiddle && beats_ > 0.1)
        beats_ *= 0.5;
    while (speed * beats_ * kMiddle < 1.0 && beats_ < 10.0)
        beats_ *= 2.0;
}

void DeckSource::steer(const BlockContext& ctx) noexcept
{
    const double own = sampleRate_ / base::kEngineRate;
    double step = own * (1.0 + static_cast<double>(tempo_.load(std::memory_order_relaxed)) / 100.0);
    double extra = bend(own); // on top of the tempo
    double pulled = 0.0;      // … SYNC's part of it
    const bool nudged = nudged_.held || extra != 0.0;
    const bool synced = locked();
    const bool first = ! std::exchange(synced_, synced) && synced;
    if (! synced || first || ! playing_ || align_ || nudged || ctx.locatedThisBlock)
        refining_ = false;
    if (first)
    {
        lean_ = 0.0;
        align_ = align_ || (playing_ && gain_ == 0.0f);
    }
    if (synced)
    {
        pickOctave(ctx.bpm, first);
        step = ctx.bpm / (60.0 * base::kEngineRate) * grid_.beat * beats_;
        const bool inLoop = beatLoop() && pos_ >= loop_.in && (diversion_ == Slip::Off || diversion_ == Slip::Loop);
        if (! ctx.deckClockArmed && playing_ && (straight() || inLoop) && ! hand_.on && jump_ == kNoCue && gain_ > 0.0f)
        {
            // A parked or buffering deck needs its rate, but has no audible phase to correct.
            const auto lock = lockAt(ctx, 0);
            if (nudged && ! align_)
                lean_ += lock.off; // it stays where the finger leaves it
            else
            {
                align_ = align_ || (gain_ == 1.0f && std::fabs(lock.off) > (first ? kMostAtFirst : kMostOff));
                if (align_ && inLoop)
                    alignLoop(lock);
                else
                {
                    if (align_)
                        jump_ = kernels::indexOf(pos_); // silent for a moment, then piece() moves it
                    const double pull = lock.off * grid_.beat / (kPullSeconds * sampleRate_);
                    // Keep the normal response to a large error, a locate or a deliberate re-sync.
                    if (refining_ && (std::abs(pull) > kMostPull || std::abs(pull) * sampleRate_ < 1.0))
                        refining_ = false;
                    const double limit = refining_ ? kGridPull : kMostPull;
                    pulled = -step * std::clamp(pull, -limit, limit);
                }
            }
        }
    }
    else
        align_ = false;
    // A turn of TEMPO glides over a few blocks.
    const auto target = kernels::toFixed(std::clamp(step, own * 0.5, own * 1.5));
    constexpr Fixed kGlide = 8; // a block goes an eighth of the way
    const auto rest = target - step_;
    step_ = gain_ == 0.0f || rest / kGlide == 0 ? target : step_ + rest / kGlide;
    pull_ = kernels::toFixed(pulled);
    // Keep each block's travel exact, including fractional loops. An even slope
    // lets us centre the per-sample ramp on run_ without rounding the midpoint.
    const auto next = step_ + kernels::toFixed(extra) + pull_;
    glide_ = gain_ == 0.0f ? 0 : ((next - run_) / kBlockFrames) & ~Fixed {1};
    run_ = next;
}

// ---- the sound ----

void DeckSource::jump() noexcept
{
    const auto frame = std::exchange(jump_, kNoCue);
    const auto from = std::max<std::int64_t>(0, frame - kTapsBefore);
    pos_ = frame << kernels::kFracBits;
    ended_ = ! playing_ && frame >= frames_;
    waiting_ = true;
    bool here = window_->ready();
    if (here)
    {
        const bool finished = window_->finished();
        const auto end = window_->end();
        const bool brokeOff = finished && frame == end && frame < frames_;
        // (Further on in a loop that has begun here it is on its way: to ask for it would lose the loop's beginning.)
        here = (frame <= end || (loop_.active && ! finished && firstFor(from) <= end)) && ! brokeOff && keep(from);
    }
    // (Paused there is time for a little of what lies before it: a hand on a cue pulls back first.)
    const auto back = playing_ ? 0 : std::min(static_cast<std::int64_t>(kBeforeSeconds * sampleRate_), window_->capacity() / 4);
    if (! here)
    {
        window_->want(std::max<std::int64_t>(0, firstFor(from) - back));
        if (playing_ && cueCache_ != nullptr && ! (beatLoop() && locked()))
        {
            const auto ahead = key_ != 0 || shifted_ > 0.0f ? (run_ * reach_) >> kernels::kFracBits : 0;
            const int avail = cueCache_->availableFrom(from);
            const auto need = static_cast<int>(frame - from) + kBlockFrames + kTapsAfter + 1 + static_cast<int>(ahead);
            const bool coversEnd = from + avail >= frames_ && avail >= static_cast<int>(frame - from) + 1;
            if (avail >= need || coversEnd)
            {
                cueActive_ = true;
                waiting_ = false;
                return;
            }
        }
    }
    cueActive_ = false;
}

void DeckSource::fetch(std::int64_t first, int n, float* l, float* r) const noexcept
{
    if (cueActive_ && cueCache_ != nullptr)
    {
        int i = 0;
        for (; i < n && first + i < 0; ++i)
            l[i] = r[i] = 0.0f;
        // (Where two cues are close, the rest of a block is in another slot.)
        for (int got = 1; i < n && got > 0; i += got)
            got = cueCache_->readUpTo(first + i, n - i, l + i, r + i);
        std::fill(l + i, l + n, 0.0f);
        std::fill(r + i, r + n, 0.0f);
        return;
    }
    const auto available = window_->end() - first;
    if (available >= n)
    {
        window_->read(first, n, l, r);
        return;
    }
    const auto valid = static_cast<int>(std::max<std::int64_t>(0, available));
    window_->read(first, valid, l, r);
    std::fill(l + valid, l + n, 0.0f);
    std::fill(r + valid, r + n, 0.0f);
}

void DeckSource::resample(Fixed pos, Fixed step, float* l, float* r, int n, bool quick, Fixed glide) noexcept
{
    if (glide == 0 && step == kernels::kOne && static_cast<std::uint32_t>(pos) == 0)
        return fetch(kernels::indexOf(pos), n, l, r);
    // The increments sum to step * n. The last sample is one final increment short of it.
    const auto spread = (glide / 2) * (n - 1);
    const auto index = kernels::indexOf(pos), last = kernels::indexOf(pos + step * (n - 1) - spread);
    const auto first = std::min(index, last) - kTapsBefore;
    const auto need = std::max(index, last) + kTapsAfter - first + 1;
    const auto count = static_cast<int>(std::min<std::int64_t>(need, kScratch));
    fetch(first, count, left_.data(), right_.data());
    const Fixed start = pos - first * kernels::kOne;
    // Forward playback stays between its endpoints. The scratch window includes all 16 taps
    // at both ends unless it was capped. Keep the zero-outside reader for that case.
    if (! quick && need <= kScratch)
        return kernels::sinc16Deck(left_.data(), right_.data(), kernels::fromFixed(step + std::abs(spread)),
                                   start, step - spread, glide, l, r, n);
    const float* const src[2] = {left_.data(), right_.data()};
    float* const dst[2] = {l, r};
    (quick ? kernels::hermite4Checked : kernels::sinc16Checked)(src, 2, count, 0, start, step, dst, n);
}

// The shifter is about to start in another key: its sound in this one, for goOver().
void DeckSource::leave() noexcept
{
    alignas(16) float next[2][kFadeFrames];
    float* const out[2] = {next[0], next[1]};
    shifter_->leave(out, kFadeFrames);
    goOver(out, std::min(leaves_, static_cast<int>(kFadeFrames)));
    for (int c = 0; c < 2; ++c)
        std::copy_n(next[c], kFadeFrames, leaving_[c].begin());
    leaves_ = kFadeFrames;
}

void DeckSource::goOver(float* const* to, int n) noexcept
{
    n = std::min(n, leaves_);
    for (int c = 0; c < 2; ++c)
        blend(to[c], leaving_[c].data() + (kFadeFrames - leaves_), static_cast<float>(leaves_) * kSlope, -kSlope, n);
    leaves_ -= n;
}

// n frames for the shifter, of which the next output frame is at `pos`. It gets the song at the key's pitch, read once,
// and makes up for the pace. In its first milliseconds it takes a few times as much in a block: that is read with four
// taps, not sixteen. `in` becomes where they are: where the shifter wants them, if it can.
void DeckSource::readAhead(int n, Fixed pos, const float** in) noexcept
{
    float* to[2] = {shifter_->inputPlace(0, n), shifter_->inputPlace(1, n)};
    for (std::size_t c = 0; c < 2; ++c)
        in[c] = to[c] = to[c] != nullptr ? to[c] : shiftIn_[c].data();
    if (n <= 0)
        return;
    const bool quick = shifter_->starting();
    // It reads ahead, so a change of speed leaves it a little off the playhead. It makes up for that in a fifth of a second.
    const Fixed place = pos + kernels::toFixed(kernels::fromFixed(run_) * shifter_->soundsIn());
    const Fixed run = run_ + ((place - shiftPos_) >> 13);
    const Fixed step = kernels::toFixed(kernels::fromFixed(run) * ratio_);
    int most = kBlockFrames;
    while (most < n && std::abs(step) * (2 * most) < static_cast<Fixed>(kScratch - kTapsBefore - kTapsAfter - 2) * kernels::kOne)
        most *= 2;
    for (int i = 0; i < n; i += most)
    {
        const int m = std::min(most, n - i);
        resample(shiftPos_, step, to[0] + i, to[1] + i, m, quick);
        shiftPos_ += step * m;
    }
}

void DeckSource::copyOut(float* l, float* r, int n) noexcept
{
    if (shifted_ < 1.0f)
        resample(pos_, run_, l, r, n, false, glide_);
    if (key_ == 0 && shifted_ == 0.0f)
    {
        shifting_ = false;
        return;
    }
    if (key_ != 0 && std::exchange(ratioKey_, key_) != key_)
    {
        ratio_ = std::exp2(static_cast<double>(key_) / 12.0);
        if (shifting_)
            leave();
        else
            leaves_ = 0;
        shifter_->setRatios(ratio_, 1.0);
        shifting_ = false;
    }
    else if (! shifting_)
        leaves_ = 0;
    const bool starts = ! shifting_;
    if (starts)
    {
        shifter_->reset();
        shiftPos_ = pos_;
        shifting_ = true;
    }
    const float* in[2];
    alignas(16) float outL[kBlockFrames], outR[kBlockFrames];
    float* const out[2] = {shifted_ == 1.0f && key_ != 0 ? l : outL, shifted_ == 1.0f && key_ != 0 ? r : outR};
    constexpr float kStartWork = 19.0f; // what comes with a reset(): the jump, or the sound that it leaves
    shifter_->setAside(key_ != 0 ? static_cast<int>((1.0f - shifted_) * kFadeFrames) : 0, starts ? kStartWork : 0.0f);
    const int need = shifter_->framesNeeded(n);
    readAhead(need, pos_, in);
    const int got = shifter_->process(in, need, out, n);
    for (int more = shifter_->framesToSpare(); more > 0; more = shifter_->framesToSpare())
    {
        readAhead(more, pos_ + run_ * n, in);
        shifter_->feed(in, more);
    }
    std::fill(out[0] + got, out[0] + n, 0.0f);
    std::fill(out[1] + got, out[1] + n, 0.0f);
    if (leaves_ > 0)
        goOver(out, n);
    if (out[0] == l)
        return;
    if (shifted_ == 1.0f) // (the way back starts with this piece)
        resample(pos_, run_, l, r, n, false, glide_);
    const float slope = key_ != 0 ? kSlope : -kSlope;
    blend(l, outL, shifted_, slope, n);
    blend(r, outR, shifted_, slope, n);
    shifted_ = std::clamp(shifted_ + slope * static_cast<float>(n), 0.0f, 1.0f);
}

void DeckSource::letGo() noexcept
{
    pos_ = kernels::toFixed(hand_.place);
    gain_ = hand_.level;
    waiting_ = ! window_->ready();
    if (waiting_)
        gain_ = 0.0f;
    hand_ = {};
    keyLeaves_ = false;
    shifting_ = false;
    shifted_ = key_ != 0 && gain_ == 0.0f ? 1.0f : 0.0f; // what sounds is in the song's own key: copyOut blends
    align_ = playing_;
    lean_ = 0.0;
}

// The hand plays the song in its own key: what sounded in another one goes over into that.
bool DeckSource::scratch(float* l, float* r, int n) noexcept
{
    if (! std::exchange(keyLeaves_, false))
        return moveByHand(l, r, n);
    alignas(16) float wasL[kBlockFrames], wasR[kBlockFrames];
    const float level = hand_.level;
    copyOut(wasL, wasR, n);
    (void) moveByHand(l, r, n);
    const float slope = 1.0f / static_cast<float>(n);
    float now = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        now += slope;
        l[i] = l[i] * now + wasL[i] * level * (1.0f - now);
        r[i] = r[i] * now + wasR[i] * level * (1.0f - now);
    }
    return true;
}

// Where the hand takes the song in a block, and how fast it is at the edges of its pieces.
struct DeckSource::Motion
{
    static constexpr int kPiece = 16, kPieces = kBlockFrames / kPiece;
    int frames = 0, pieces = 0;
    std::array<double, kPieces + 1> place {}, speed {};
    double low = 0, high = 0; // the places it comes by
    double fastest = 0;

    int length(int piece) const noexcept { return std::min(kPiece, frames - piece * kPiece); }
};

bool DeckSource::moveByHand(float* l, float* r, int n) noexcept
{
    auto& h = hand_;
    // Active pieces overwrite the whole output. Only clear gaps and
    // silent blocks, including a failed read during a key crossfade.
    const auto silence = [&] {
        std::fill_n(l, n, 0.0f);
        std::fill_n(r, n, 0.0f);
    };
    if (! window_->ready())
    {
        silence();
        h.speed = 0.0;
        h.level = 0.0f;
        return false;
    }
    const double own = kernels::fromFixed(step_);
    auto& f = finger_;
    // A reversal can leave a coarse control on the same tick for several
    // reports. Keep the averaging, but tighten the spring for the return
    // stroke and ease it back over the last 50 ms. Never exceed grab speed.
    const double turnShare = std::min(1.0, f.turnLeft * kTurnFade);
    f.turnLeft = std::max(0, f.turnLeft - n);
    double wanted = f.turnRate;
    double damping = 2.0;
    // Keep the spring ramp across the pieces, including on the first
    // stroke before there is a measured turn.
    if (stroke_.seconds > 0.0)
    {
        wanted = 310.0 / base::kEngineRate;
        if (stroke_.braking && f.age >= 40)
            damping = 3.0;
    }
    else
    {
        const double response = f.cursor.source ? f.response * turnShare : 0.0;
        if (response == 0 && f.weight > 0 && turnShare > 0 && f.cursor.source)
        {
            // The slower port needs a smoother spring between its reports.
            wanted = std::min(kFollow, f.wanted + turnShare * (0.3 * f.wanted + 9.0 / base::kEngineRate));
            damping -= 0.55 * turnShare * std::clamp(2.5 - f.age * (kBlockFrames * wanted), 0.0, 1.0);
        }
        else if (std::fabs(response) < 1.0)
        {
            const double extra = f.cursor.source
                ? std::clamp(f.wanted - 48.0 / base::kEngineRate, 3.0 / base::kEngineRate, 28.0 / base::kEngineRate) : 0.0;
            const double follow = std::min(kFollow, f.wanted * (1.0 + 0.2 * turnShare) + extra * turnShare);
            wanted = follow + f.direct * (kFollow - follow);
            if ((grabSeen_ & kPlatter) && f.turnLeft > 0)
            {
                const double age = f.age * (kBlockFrames * wanted);
                damping -= 0.5 * turnShare * std::clamp(2.5 - age, 0.0, 1.0);
                const double mix = std::fabs(response);
                wanted += mix * (f.turnRate - wanted);
                damping += mix * (2.0 - damping);
            }
        }
        if (response > 0.0 && f.reversalNs)
        {
            // The latest position carries more of the turn. Soften the spring
            // between reports and return to critical damping on a stop.
            damping -= 0.30 * response * std::clamp(5.0 - f.age * (kBlockFrames * wanted), 0.0, 1.0);
        }
        else if (response < 0.0)
        {
            // A small amount of drag between sparse counts limits pitch
            // ripple. Settle at critical damping when the counts stop.
            const double age = f.age * (kBlockFrames * wanted);
            const double drag = std::clamp(age - 0.5, 0.0, 1.0) * std::clamp(2.1 - age, 0.0, 1.0);
            damping += response * (0.6 * std::clamp(5.0 - age, 0.0, 1.0) - 0.15 * drag);
        }
    }
    const auto end = base::toDouble(window_->end() - (window_->finished() ? 0 : kAround[kHalvings]));
    Motion m;
    m.frames = n;
    m.place[0] = m.low = m.high = h.place;
    m.speed[0] = h.speed;
    m.fastest = std::fabs(h.speed);
    for (int at = 0; at < n; at += Motion::kPiece)
    {
        const int length = m.length(m.pieces);
        const double from = h.place, was = h.speed;
        double speed = was;
        if (h.held)
        {
            const double w = f.follow += (wanted - f.follow) * 0.05;
            f.atPiece += f.slope * length;
            const double aim = std::clamp(h.origin + f.atPiece * h.share, 0.0, base::toDouble(frames_));
            speed += (w * w * (aim - from) - damping * w * was) * length;
        }
        else
            speed += ((playing_ ? own : 0.0) - was) * kMotor * length;
        speed = std::clamp(speed, -kFastest, kFastest);
        double to = from + 0.5 * (was + speed) * length;
        if (const double most = std::max(end, from); to < 0.0 || to > most)
        {
            to = std::clamp(to, 0.0, most);
            speed = 0.0;
        }
        if (was * speed < 0.0) // it turns on the way
        {
            const double turn = from + 0.5 * was * std::fabs(was) / (std::fabs(was) + std::fabs(speed)) * length;
            m.low = std::min(m.low, turn);
            m.high = std::max(m.high, turn);
        }
        m.low = std::min(m.low, to);
        m.high = std::max(m.high, to);
        m.fastest = std::max(m.fastest, std::fabs(speed));
        ++m.pieces;
        m.place[static_cast<std::size_t>(m.pieces)] = h.place = to;
        m.speed[static_cast<std::size_t>(m.pieces)] = h.speed = speed;
    }
    const bool sounds = soundOf(m, l, r);
    if (! sounds)
        silence();
    if (! h.held && (playing_ ? std::fabs(own - h.speed) < 0.003 * own || h.place >= end : h.level == 0.0f))
    {
        h.level = playing_ && h.place < end ? 1.0f : 0.0f; // (full from kFullSpeed on)
        letGo();
    }
    if (hand_.on)
        pos_ = kernels::toFixed(hand_.place);
    return sounds;
}

// The song along that way: as loud as it is fast, near standing still. Its speed has no steps, and what would lie beyond
// the highest tone is filtered out before it is read so fast.
bool DeckSource::soundOf(const Motion& m, float* l, float* r) noexcept
{
    auto& h = hand_;
    if (m.fastest <= still_ && h.level == 0.0f)
        return false;
    const int halvings = m.fastest > 6.0 ? 3 : m.fastest > 3.0 ? 2 : m.fastest > 1.5 ? 1 : 0;
    const int around = kAround[static_cast<std::size_t>(halvings)];
    const auto first = (static_cast<std::int64_t>(std::floor(m.low)) - around) & ~((std::int64_t {1} << halvings) - 1);
    const auto last = static_cast<std::int64_t>(std::floor(m.high)) + 1 + around;
    // Backwards it fades out before the frames are gone.
    const bool leaves = h.speed < 0.0 && ! window_->hold(std::max<std::int64_t>(0, first - kNearEdge));
    if (! window_->hold(std::max<std::int64_t>(0, first)))
    {
        const auto back = std::min(static_cast<std::int64_t>(kBackSeconds * sampleRate_), window_->capacity() / 4);
        window_->want(std::max<std::int64_t>(0, first - back));
        // Roll back the whole motion. A refill by the next block should
        // continue the stroke without a false start from zero speed.
        h.place = m.place[0];
        h.speed = m.speed[0];
        h.level = 0.0f;
        return false;
    }
    int count = static_cast<int>(std::min<std::int64_t>(last - first + 1, kScratch - kernels::kHalveSpare));
    fetch(first, count, left_.data(), right_.data());
    double scale = 1.0, before = 0.0; // of a place in what was fetched
    for (int i = 0; i < halvings; ++i)
    {
        (void) kernels::halve(left_.data(), count);
        count = kernels::halve(right_.data(), count);
        before = (before + kernels::kHalveDelay) * 0.5;
        scale *= 0.5;
    }
    const auto render = [&](int i, int length) {
        const auto k = static_cast<std::size_t>(i);
        const int at = i * Motion::kPiece;
        const double speed = m.speed[k], next = m.speed[k + 1];
        const auto swell = leaves ? 0.0f : static_cast<float>(std::clamp((std::fabs(next) - still_) * h.levelSlope, 0.0, 1.0));
        const float level = swell * swell * (3.0f - 2.0f * swell); // round at both ends: a turn makes no tick
        if (level == 0.0f && h.level == 0.0f)
        {
            std::fill_n(l + at, length, 0.0f);
            std::fill_n(r + at, length, 0.0f);
            return;
        }
        const double bend = (next - speed) * (length == Motion::kPiece ? 1.0 / Motion::kPiece : 1.0 / length);
        float* const dst[2] = {l + at, r + at};
        kernels::sinc16Deck(left_.data(), right_.data(), m.fastest * scale,
                           kernels::toFixed((m.place[k] - base::toDouble(first)) * scale - before),
                           kernels::toFixed((speed + 0.5 * bend) * scale), kernels::toFixed(bend * scale),
                           dst[0], dst[1], length);
        // Full level is common even in a short cut. Both ends at unity
        // leave the samples from the resampler exactly as they are.
        if (level == 1.0f && h.level == 1.0f)
            return;
        const float change = (level - h.level) * (length == Motion::kPiece ? 1.0f / Motion::kPiece : 1.0f / static_cast<float>(length));
        float gain = h.level;
        // Keep the scalar addition order when applying four gains at a time.
        using base::simd::F32x4;
        int j = 0;
        for (; j + 4 <= length; j += 4)
        {
            const float a = gain + change, b = a + change, c = b + change;
            gain = c + change;
            const auto env = F32x4::set(a, b, c, gain);
            (F32x4::load(dst[0] + j) * env).store(dst[0] + j);
            (F32x4::load(dst[1] + j) * env).store(dst[1] + j);
        }
        for (; j < length; ++j)
        {
            gain += change;
            dst[0][j] *= gain;
            dst[1][j] *= gain;
        }
        h.level = level;
    };
    // Most blocks consist entirely of full pieces. Only the last
    // piece of a split block needs a variable-length pitch and gain ramp.
    const int full = m.frames / Motion::kPiece;
    for (int i = 0; i < full; ++i)
        render(i, Motion::kPiece);
    if (full < m.pieces)
        render(full, m.length(full));
    return true;
}

bool DeckSource::piece(const BlockContext& ctx, int at, float* l, float* r, int& n) noexcept
{
    // Capture BAR MODE and SYNC START before a decoder wait or a STOP fade.
    if (launch_ == Launch::Play && (ctx.playing || ctx.deckOnly))
    {
        launchBars_ = ctx.deckStartBars;
        const bool bar = ctx.internalDeckClock && launchBars_ > 0 && sync_.load(std::memory_order_relaxed) &&
                         quantize_.load(std::memory_order_relaxed) && (! loop_.active || beatLoop());
        launch_ = bar ? Launch::Match : Launch::Off;
    }
    if (gain_ == 0.0f && launch_ == Launch::Match && playing_ && synced_ && ctx.internalDeckClock &&
        quantize_.load(std::memory_order_relaxed) && (! loop_.active || beatLoop()) && here() < frames_)
        matchBar(ctx, at);
    if (gain_ == 0.0f && jump_ != kNoCue)
    {
        jump_ = here(); // (it may have run on)
        jump();
    }
    if (gain_ == 0.0f && chase_ >= 0)
        pos_ = chase_;
    auto index = kernels::indexOf(pos_);
    const auto ahead = key_ != 0 || shifted_ > 0.0f ? (run_ * reach_) >> kernels::kFracBits : 0;
    const auto holdFrom = std::max<std::int64_t>(0, index - kTapsBefore);
    const bool winReady = window_->ready();
    const bool winFinished = winReady && window_->finished(); // before end(): it is the last one then
    const auto winEnd = window_->end();
    if (cueActive_)
    {
        const auto handoffNeed =
            std::min<std::int64_t>(startFrames_, 3 * kFadeFrames + kBlockFrames + kTapsAfter + 1 + ahead);
        if (winReady && window_->hold(holdFrom) && (winFinished || winEnd - index >= handoffNeed))
            cueActive_ = false;
    }
    if (! cueActive_ && waiting_ && winReady && (winFinished || winEnd - index >= startFrames_))
        waiting_ = false;
    if (waiting_ && gain_ == 0.0f)
    {
        if (winReady && playing_)
            (void) keep(holdFrom); // the streamer goes by where it is: it may be running on
        return false;
    }
    if (gain_ == 0.0f)
        chase_ = -1;
    const auto wait = [this] { // … and with SYNC it starts on the beat again
        waiting_ = true;
        align_ = align_ || playing_;
    };
    if (gain_ == 0.0f)
    {
        shifting_ = false;
        shifted_ = key_ != 0 ? 1.0f : 0.0f;
        // Start on the next block with the sequencer, at the actual cue. Do this only after
        // prebuffering, before either the free clock or the resampler can move the playhead.
        if (ctx.deckClockArmed && playing_ && ! cueing_ && index < frames_ &&
            (synced_ || (ctx.pluginClockArmed && grid_.known())))
            return false;
        if (launch_ != Launch::Off)
            launch_ = Launch::Off;
        if (align_ && playing_ && beatLoop() && pos_ >= loop_.in && locked())
        {
            const auto place = placeInLoop(lockAt(ctx, at));
            if (! winFinished && winEnd - kernels::indexOf(place) < startFrames_)
            {
                waiting_ = true; // a moment more: to start here and go there would be a stutter
                (void) keep(holdFrom);
                return false;
            }
            pos_ = place;
            index = kernels::indexOf(pos_);
            align_ = false;
        }
        if (! beatLoop() && std::exchange(align_, align_ && ! playing_) && playing_ && straight() &&
            locked())
        {
            const auto lock = lockAt(ctx, at);
            const double adjust = lock.off * grid_.beat;
            // A rounding error at frame zero must not select the following beat.
            double place = kernels::fromFixed(pos_) - (std::abs(adjust) < 1e-6 ? 0.0 : adjust);
            const auto from = [&] { return std::max<std::int64_t>(0, static_cast<std::int64_t>(place) - kTapsBefore); };
            if (cueActive_)
            {
                const int need = static_cast<int>(kBridgeSeconds * sampleRate_) + static_cast<int>(ahead);
                if (place < 0.0 || cueCache_ == nullptr || cueCache_->availableFrom(from()) < need)
                {
                    if (std::fabs(lock.off) > kMostOff) // steer() would stop it again; less it pulls in
                    {
                        cueActive_ = false;
                        wait();
                        return false;
                    }
                    place = static_cast<double>(pos_) / kFixedOne; // keep inside cached cue head
                }
            }
            else if (place < 0.0 || ! window_->hold(from()))
                place += lock.unit * grid_.beat;
            pos_ = kernels::toFixed(place);
            index = kernels::indexOf(pos_);
        }
    }

    // The output frames the decoded song still gives. The key shifter reads ahead of the playhead.
    const auto srcHoldFrom = std::max<std::int64_t>(0, index - kTapsBefore);
    const int cueAvail = cueActive_ && cueCache_ != nullptr ? cueCache_->availableFrom(srcHoldFrom) : 0;
    const auto cueEnd = srcHoldFrom + cueAvail;
    const bool finished = cueActive_ ? cueEnd >= frames_ : winFinished;
    const auto end = cueActive_ ? cueEnd : winEnd;
    const auto stop = finished ? end : end - kTapsAfter - 1 - ahead;
    const auto left = (stop << kernels::kFracBits) - pos_;
    // (Most often far more than a block needs: only the last ones are counted, a division costs an A9 many.)
    constexpr Fixed kPlenty = 4 * kFadeFrames;
    const auto room = left <= 0 ? 0 : left >= run_ * kPlenty ? kPlenty : (left + run_ - 1) / run_;
    if (room == 0 && (playing_ || gain_ > 0.0f))
    {
        gain_ = 0.0f;
        if (cueActive_ && ! finished)
        {
            cueActive_ = false;
            wait();
        }
        else if (finished && jump_ == kNoCue)
        {
            playing_ = cueing_ = false;
            ended_ = true;
        }
        else
            wait();
        n = 1; // look again from here
        return false;
    }
    // The guard above already accounts for interpolation and shifter
    // lookahead. A complete loop has no dependency on the following audio.
    const bool wraps = loop_.active && ! cueActive_ && jump_ == kNoCue &&
                       loop_.out <= stop * kernels::kOne;
    const bool dry = ! finished && ! wraps && room <= 2 * kFadeFrames;
    const bool on = playing_ && jump_ == kNoCue && ! dry;
    if (gain_ == 0.0f && ! on)
    {
        if (playing_ && dry)
        {
            if (cueActive_)
                cueActive_ = false;
            wait();
        }
        return false;
    }
    n = static_cast<int>(std::min<std::int64_t>(n, room));
    const float target = on ? 1.0f : 0.0f;
    if (gain_ != target)
        n = std::min(n, std::max(1, static_cast<int>(std::fabs(target - gain_) * kFadeFrames)));

    // Preserve the start and its sinc taps. Even the longest loop leaves a quarter
    // of the window ahead for the shifter and normal playback on exit.
    auto pin = srcHoldFrom;
    if (loop_.active || loop_.pending())
    {
        const auto first = kernels::indexOf(loop_.in);
        if (loop_.pending() && index - first > window_->capacity() / 2)
        {
            loop_.in = -1;
            loop_.error = base::LoopError::Long;
            errorFrames_ = 2 * base::kEngineRate;
        }
        else
            pin = std::min(pin, std::max<std::int64_t>(0, first - kTapsBefore));
    }
    if (! cueActive_ && ! window_->hold(pin, static_cast<int>(srcHoldFrom - pin)) && ! window_->hold(srcHoldFrom))
    {
        jump_ = index; // (it cannot be: the place is held since it began)
        gain_ = 0.0f;
        n = 1;
        return false;
    }
    if (loop_.active && jump_ == kNoCue)
    {
        const auto leftInLoop = loop_.out - pos_;
        if (leftInLoop > 0 && leftInLoop < run_ * n)
            n = static_cast<int>((leftInLoop + run_ - 1) / run_);
    }
    copyOut(l, r, n);
    if (gain_ != target)
    {
        const float slope = on ? kSlope : -kSlope;
        fade(l, r, gain_, slope, n);
        gain_ = std::clamp(gain_ + slope * static_cast<float>(n), 0.0f, 1.0f); // (a hand leaves it anywhere between)
    }
    pos_ += run_ * n;
    return true;
}

bool DeckSource::render(const BlockContext& ctx, float* l, float* r) noexcept
{
    if (errorFrames_ > 0 && (errorFrames_ -= ctx.frames) <= 0)
        loop_.error = base::LoopError::None;
    wrapped_ = 0;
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
        const auto unheardRun = diversion_ == Slip::Hot ? run_ - pull_ : run_; // (it is the cue that SYNC pulls in)
        for (auto* unheard : {&loop_.returning, &chase_})
            if (*unheard >= 0)
                *unheard += std::min(unheardRun * n, frames_ * kernels::kOne - *unheard);
        if (wrote)
            smoothJoin(l + at, r + at, n);
        else
        {
            tailL_ = tailR_ = 0;
            joining_ = 0;
        }
        if (loop_.active && jump_ == kNoCue && pos_ >= loop_.out)
            followLoop();
        // A full block has no gap to clear and no further pieces.
        if (n == frames)
        {
            sounds = wrote;
            break;
        }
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
    if (! playing_ || cueing_)
        started_ = 0;
    else if (! started_)
        started_ = ctx.blockIndex + 1;
    sounds = playPad(ctx, from, l, r, sounds);
    publish();
    // The adaptive split can assign the next block to a different worker after the join.
    // Only the render ends move. The controller thread still owns the other four ends.
    commands_.releaseConsumer();
    reports_.releaseConsumer();
    padFields_.releaseConsumer();
    marks_.releaseProducer();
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
        // An idle pad still records the song for the next roll. Only
        // a playing or newly engaged effect reads its transport and triggers.
        if (busy)
        {
            // Its delays and loops keep to the song's beats once they are known, else to DriftOS's.
            padBlock_ = ctx;
            if (grid_.known())
            {
                constexpr double kAhead = 4096.0; // whole bars: a song's first downbeat may come late
                padBlock_.bpm = kernels::fromFixed(step_) * base::kEngineRate * 60.0 / grid_.beat;
                padBlock_.playing = playing_ && ! hand_.on;
                padBlock_.ppqStart = grid_.beatsAt(base::toDouble(from)) + kAhead;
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
        }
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
    const auto frame = [](Fixed f) { return f < 0 ? kNoCue : kernels::indexOf(f); };
    shownIn_.store(frame(loop_.in), kNow);
    shownOut_.store(frame(loop_.out), kNow);
    shownReturn_.store(frame(loop_.returning), kNow);
    shownLoop_.store(loop_.active, kNow);
    shownSlip_.store(loop_.slip, kNow);
    shownError_.store(loop_.error, kNow);
    shownPlaying_.store(playing_, kNow);
    shownCueing_.store(cueing_, kNow);
    shownWaiting_.store(hand_.on ? ! window_->ready() : waiting_ || (playing_ && launch_ == Launch::Match), kNow);
    shownHeld_.store(hand_.on, kNow);
    const auto speed = [this](Fixed step) { return static_cast<float>(base::toDouble(step) * perStep_); };
    shownSpeed_.store(speed(step_), kNow);
    shownBend_.store(speed(run_ - step_), kNow);
    shownKey_.store(key_, kNow);
    seekDone_.store(seekSeen_, std::memory_order_release);
}
} // namespace engine::sources
