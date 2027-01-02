// The player of a DECK track: one song from its window (dsp/SongWindow.h, filled by services/decks/DeckStreamer), as a
// DJ's media player has it: play, pause, seek, a cue point and hot cues, a TEMPO that takes the pitch along, SYNC, a
// hand on the record, a change of key, and an XY pad of its own.
//
// A deck runs independently of the transport, but for STOP, which stops it too (setFollowStop). PLAY does not start it:
// a step with a cue number does, which recalls that hot cue, or a hand. The track's pad (or its MIDI note) plays and
// pauses it. SLICE pads are its hot cues and SCALE pads its key (NoteEvent::deck). Every
// start, stop and jump fades over kFadeFrames, so none of them clicks. A jump into the part of the song that is decoded
// is immediate; elsewhere the deck is silent until some of the new place is there. Playback also waits, silent, when
// the decoded part runs out (a slow stick), and goes on from there.
//
//   CUE     playing: back to the cue point, paused. Paused elsewhere: the cue point moves here. Paused on it: plays
//           while CUE is held; PLAY meanwhile keeps it playing.
//   hot cue an empty one is set here; a set one is played from at once.
//   SYNC    the song's beats (dsp/SongGrid.h) run at DriftOS's tempo, or at half or twice it if that is closer, and on
//           its beats. The first synced player starts the internal sequencer at its own grid position.
//           Later players can move by up to half a beat to join it. While playing, wait for the final analysis
//           before replacing a provisional grid. Small grid corrections settle with less than a cent of bend.
//   hand    the song follows a finger: grab, drag, let go (it takes its speed up again, or runs out when paused).
//   NUDGE   the finger bends the speed instead, as the rim of a jog wheel does: a drag forwards is a little faster for
//           as long as it moves, one backwards slower, and the song never stops. Over a whole drag it has moved by a
//           kNudgeShare of what it would have in a hand. With SYNC on, the beat it is left on is kept until the next
//           start, jump or SYNC. Paused, the drag places the song, kFineShare as far as a hand would.
//   jump    by whole beats, inside the file: the song keeps its place in the beat, also where a nudge has left it. A
//           decoded place is joined like a loop's end. Elsewhere the song goes on unheard until it is decoded there.
//   key     moves the pitch alone (dsp/stretch); costs nothing at 0.
//   loop    between two places, set by hand or so many beats long from the nearest beat on (LoopAction). It joins its end
//           to its beginning over kJoin frames without losing any. Half, twice and a grid that is still being found keep
//           its beginning and its beats. It holds its beginning in the window, so it is at most half of that long.
//           A seek, a cue, a hand on the song and EXIT end it; reloop starts the last one again.
//   SLIP    while it loops, is in a hand, is paused or plays a held hot cue, the song goes on unheard, and the deck
//           returns to where it would be. A hot cue is held by a pad or a finger on the screen (NoteEvent::cueHeld).
//   jump    by whole beats, joined like a loop's end: the song stays on its beat, and inside the file.
//   beat one: a place that is the first beat of a bar, whatever the analysis says (BeatGrid::anchored).
//
// The same player is installed in every scene that has the song on the same track (app/DeckHost), so a song plays on
// over a scene change between them. A change to a scene without it pauses the song where it is.
//
// Lifetime: created on a worker or the message thread with one reference; installInto() gives the engine another.
#pragma once

#include "base/Compiler.h"
#include "base/DeckLoop.h"
#include "base/Limits.h"
#include "base/rt/SpscQueue.h"
#include "dsp/CueCache.h"
#include "dsp/SongGrid.h"
#include "dsp/SongWindow.h"
#include "engine/Block.h"
#include "engine/BlockContext.h"
#include "engine/midi_rt/SurfaceMotion.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/voice/InterpKernels.h"
#include "fx/EffectBase.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace dsp::stretch
{
class GrainStretcher;
}
namespace engine::bridge
{
class EngineBridge;
}
namespace engine::fxbank
{
class XyFx;
enum class XyField : std::uint8_t;
} // namespace engine::fxbank

namespace engine::sources
{
class DeckSource final : public InstrumentSource
{
public:
    static constexpr double kMaxTempo = 50.0; // percent, both ways
    static constexpr int kMaxKey = base::kPads - 1; // semitones, both ways; SCALE's pads reach 11 of them
    static constexpr double kMaxRate = 192000.0;
    static constexpr int kFadeFrames = 256;        // 5.8 ms
    static constexpr double kStartSeconds = 0.25;  // decoded ahead before it (re)starts
    static constexpr int kHotCues = base::kPads;
    static constexpr double kNudgeShare = 1.0 / 16, kFineShare = 1.0 / 4; // of the drag
    static constexpr double kMostBend = 0.16; // of the song's own speed (a CDJ's jog wheel bends as far)
    static constexpr std::int64_t kNoCue = -1;

    // `frames` and `sampleRate` are the file's; `grid`: its beats, once they are found (null: no SYNC, no QUANTIZE).
    // `cueCache`: optional pre-warmed cue heads for instant hot-cue jumps before SongWindow refills.
    // Allocates the pad and the key shifter.
    DeckSource(std::shared_ptr<dsp::SongWindow> window, std::int64_t frames, double sampleRate,
               std::shared_ptr<const dsp::SongGrid> grid = {}, std::shared_ptr<const dsp::CueCache> cueCache = {});

    // ---- message thread ----
    void retain() const noexcept { refs_.fetch_add(1, std::memory_order_relaxed); }
    void release() const noexcept;
    static void releaseFn(const void* p) noexcept; // of an InstrumentSource*
    // False: the bridge's queue is full (nothing is installed; try again later).
    bool installInto(bridge::EngineBridge&, int scene, int track);

    struct State
    {
        bool playing = false; // PLAY is on (also while it waits)
        bool cueing = false;  // … only as long as CUE is held
        bool waiting = false; // silent until the audio is ready or the cued beat arrives
        bool held = false;    // a hand is on it
        std::int64_t position = 0; // the file's frames
        std::int64_t cue = 0;
        base::DeckLoop<std::int64_t> loop {};
        double speed = 1;     // of the song against its own, by TEMPO or SYNC
        double bend = 0;      // … on top: the nudge's share, and SYNC's while it pulls the song to the beat
        int key = 0;
        bool padActive = false; // the XY pad is played or its marble rolls
        float padX = 0, padY = 0;
        std::uint32_t marbleSteps = 0;
    };
    State state() const noexcept;
    dsp::BeatGrid beatGrid() const noexcept; // the player's estimate before SET 1, for the waveform and beat lights
    void setPlaying(bool on) noexcept;
    // In BAR mode with SYNC and QUANTIZE, PLAY joins a running internal sequencer at the same
    // point in the bar as the cue. A press up to 25 ms late catches the current beat.
    void transport(bool play) noexcept { command({play ? Do::Start : Do::Stop}); }
    void seek(std::int64_t frame) noexcept;
    void setTempo(double percent) noexcept; // −kMaxTempo … kMaxTempo, 0 = as recorded; not heard while SYNC leads
    void setSync(bool on) noexcept { sync_.store(on, std::memory_order_relaxed); }
    void setFollowStop(bool on) noexcept { followStop_.store(on, std::memory_order_relaxed); }
    void setBeatOne(std::int64_t frame) noexcept { beatOne_.store(frame, std::memory_order_relaxed); }
    void setQuantize(bool on) noexcept { quantize_.store(on, std::memory_order_relaxed); } // cues land on beats
    void setKey(int semitones) noexcept;
    // CUE's and the hot cues' places as the project has them; the player sets its own at once and tells (nextMark).
    void setCuePoint(std::int64_t frame) noexcept { cue_.store(frame, std::memory_order_relaxed); }
    void setHotCue(int i, std::int64_t frame) noexcept { hot_[static_cast<std::size_t>(i)].store(frame); }
    void togglePlay() noexcept { command({Do::Toggle}); }
    void cue(bool down) noexcept { command({down ? Do::CueDown : Do::CueUp}); }
    void hotCue(int i) noexcept { command({Do::HotCue, i}); }
    void holdHotCue(int i, bool down) noexcept { command({down ? Do::HoldHotCue : Do::EndHotCue, i}); }
    void loop(base::LoopAction action, int eighths = 0) noexcept
    {
        command({Do::Loop, eighths, 0, action});
    }
    void jumpBeats(int beats) noexcept { command({Do::Jump, beats}); } // back below 0; nothing without a grid
    struct Mark
    {
        int hotCue = 0; // −1 = CUE's
        std::int64_t frame = kNoCue;
    };
    bool nextMark(Mark& out) noexcept { return marks_.pop(out); }
    // The finger. drag: the song's frames since the grab, below 0 backwards. The grab decides between the hand and NUDGE.
    void setNudge(bool on) noexcept { nudge_.store(on, std::memory_order_relaxed); }
    // A touched platter reports relative encoder counts. Its normal lift follows
    // the last count. A plain grab(false) always cancels immediately.
    enum class Grip { Panel, Platter };
    void grab(bool on, Grip grip = Grip::Panel) noexcept;
    // … timeNs: when the finger was there, monotonic (0: now). Reports reach the player a screen frame at a time: with
    // their times it follows the finger's own movement, always as much later, and not those steps.
    void drag(double frames, std::int64_t timeNs = 0, midi_rt::SurfaceMotion::Cursor cursor = {}) noexcept;
    // A field of the XY pad (engine/fx/XyFx.h). False: the queue is full (send everything again).
    bool pad(fxbank::XyField field, float value, int b = 0) noexcept;
    std::int64_t frames() const noexcept { return frames_; }
    double sampleRate() const noexcept { return sampleRate_; }

    // ---- audio thread ----
    void push(const notes::NoteEvent&) noexcept override;
    void allNotesOff(int frame) noexcept override; // the scene or the track's type changed: a fade, then a pause
    void transportStopped(bool all) noexcept override; // … and so STOP ends it. A loop stays set
    bool render(const BlockContext&, float* l, float* r) noexcept override;
    bool sounding() const noexcept override;
    bool deckPlaying(DeckClock* clock, bool includeFree) const noexcept override;
    bool deckPadHeld() const noexcept override;
    void drop(const BlockContext&) noexcept override;
    const void* library() const noexcept override { return this; } // two decks may be split over the audio cores

private:
    using Fixed = voice::kernels::Fixed;
    static constexpr int kTapsBefore = voice::kernels::kSincTaps / 2 - 1;
    static constexpr int kTapsAfter = voice::kernels::kSincTaps / 2;
    static constexpr double kMaxStep = kMaxRate / base::kEngineRate * (1.0 + kMaxTempo / 100.0 + kMostBend);
    static constexpr double kFastest = 16.0; // of the hand, song frames per output frame
    static constexpr int kHalvings = 3;      // so often it can be halved before it is read, down to 1.5 (2 at the very fastest)
    // … for the taps of the kernel at either end, and of the halvings before it
    static constexpr std::array<int, kHalvings + 1> kAround {8, 24, 56, 120};
    static constexpr int kScratch = static_cast<int>(kFastest) * kBlockFrames + 2 * kAround[kHalvings] +
                                    (1 << kHalvings) + 4 + voice::kernels::kHalveSpare;
    static_assert(kScratch > kMaxStep * kBlockFrames + voice::kernels::kSincTaps + 4);
    static constexpr int kHits = 8; // pad hits in one block

    enum class Do : std::uint8_t { Start, Stop, Toggle, CueDown, CueUp, HotCue, HoldHotCue, EndHotCue, RecallHotCue, ClearHotCue, Key, Loop, Jump };
    struct Command
    {
        Do what = Do::Toggle;
        int value = 0;
        int frame = 0; // in the block
        base::LoopAction action = base::LoopAction::In;
    };
    struct PadField
    {
        fxbank::XyField field {};
        float value = 0;
        int b = 0;
    };
    struct Hand
    {
        bool held = false;   // the finger is down
        bool on = false;     // it moves the song, or has let go and the song is not back at its speed
        float level = 0;
        double levelSlope = 0; // held through the coast after release
        double origin = 0;   // the song's frame at the grab
        double share = 1;    // of the drag
        double place = 0, speed = 0; // song frames, and those per output frame
    };
    // Where the finger was at a time, and which grab it belongs to.
    struct Report
    {
        double frames = 0;
        std::int64_t timeNs = 0;
        std::uint32_t grab = 0;
        bool lift = false;
        midi_rt::SurfaceMotion::Cursor cursor {};
    };
    // Repeated platter motion measured in song frames. The rate
    // is in radians per engine block. Velocity uses the same phase units.
    struct Stroke
    {
        std::int64_t firstNs = 0; // first count after the grab
        double firstAt = 0, fastestStart = 0; // first count and upper bound on steady travel in frames per ms
        std::int64_t lastNs = 0, priorNs = 0;
        double span = 0, seconds = 0;
        double centre = 0, displacement = 0, velocity = 0;
        double rate = 0, lead = 0, mix = 0;
        double quiet = 0; // blocks without a new encoder count before braking
        bool braking = false;
    };
    // Its movement as the reports tell it, their steps smoothed: the mean of the last blocks, then the hand's own weight.
    struct Finger
    {
        static constexpr int kBlocks = 11; // 16 ms to smooth single-pixel steps
        bool lifting = false;             // finish the last platter motion before motor takeover
        midi_rt::SurfaceMotion::Cursor cursor {};
        double at = 0;                     // song frames since the grab
        double target = 0;                 // between reports at the audio clock
        double spacing = 3.0;              // ms between distinct timed positions
        double sum = 0;                    // … of the last blocks
        int turnLeft = 0;                  // frames of closer tracking after reversing
        // Live jog only. Choose one response for a stroke, never from the
        // instantaneous count rate as the hand slows through the turn.
        std::int64_t closeNs = 0, regularNs = 0, reversalNs = 0;
        std::int64_t turnDelayNs = 0; // history to retain through the turn
        double recent = 0;              // share of the latest measured position during a turn
        double credit = 0, weight = 0; // early part of a tick already spent waiting for audio
        double reversalAt = 0, interval = 0.1; // song frames, seconds between reversals
        double response = 0, turnRate = 0;     // negative for sparse ticks, positive for dense
        double step = 0, change = 0;       // signed report step and its last change
        double steady = 0, direct = 0;     // confidence in the reports, and the share without averaging
        double aim = 0, atPiece = 0, slope = 0; // interpolated across the audio block
        std::array<double, kBlocks> last {};
        int next = 0;
        int age = 0;                       // blocks since the last report
        std::int64_t timeNs = 0;           // of the last report
        std::int64_t lateNs = 0;           // a report counts so long after its time
        double pace = 0;                   // song frames per output frame
        double follow = 0, wanted = 0;     // how closely the song follows: less so when slow, a report is a long step then
    };
    struct Nudge
    {
        bool held = false;   // the finger is down
        double drag = 0;     // as far as it is followed
        double speed = 0;    // … and how fast, song frames per output frame
    };

    ~DeckSource() override;
    // Message thread only. Reserve the release of each accepted hold in the same FIFO.
    // Even if a burst fills the rest, neither preview nor slip can be left latched.
    void command(Command c) noexcept
    {
        const bool cue = c.what == Do::CueDown || (cueHeld_ && c.what != Do::CueUp);
        const bool hot = c.what == Do::HoldHotCue || (hotHeld_ && c.what != Do::EndHotCue);
        const std::size_t reserved = static_cast<std::size_t>(cue) + static_cast<std::size_t>(hot);
        if (reserved && commands_.sizeApprox() >= commands_.capacity() - reserved)
            return;
        if (commands_.push(c))
        {
            cueHeld_ = cue;
            hotHeld_ = hot;
        }
    }
    void takeCommands(const BlockContext&) noexcept;
    void takeGrab(bool on, bool nudge) noexcept;
    double bend(double own) noexcept;
    void act(const Command&) noexcept;
    void switchTo(bool on) noexcept;
    void halt() noexcept;
    void goTo(std::int64_t frame) noexcept;
    Fixed heading() const noexcept; // where it is, or goes next
    std::int64_t here() const noexcept;
    void rest() noexcept;
    std::int64_t onBeat(std::int64_t frame) const noexcept; // the nearest beat, with QUANTIZE
    void mark(int hotCue, std::int64_t frame) noexcept;
    void jump() noexcept;
    enum class Slip : std::uint8_t { Off, Loop, Scratch, Pause, Hot };
    void divert(Slip) noexcept;
    void returnFrom(Slip) noexcept;
    std::int64_t firstFor(std::int64_t from) const noexcept;
    bool keep(std::int64_t from) noexcept; // in the window, with what it needs before it
    void relocate(Fixed, bool runsOn = false) noexcept;
    void loopCommand(base::LoopAction, int eighths) noexcept;
    void beatJump(int beats) noexcept;
    Fixed lengthOf(double beats, Fixed first) const noexcept;
    bool validLoop(Fixed first, Fixed length) noexcept;
    void followLoop() noexcept;
    void smoothJoin(float* l, float* r, int n) noexcept;
    // SYNC
    bool locked() const noexcept { return sync_.load(std::memory_order_relaxed) && grid_.known(); }
    struct Lock
    {
        double off = 0;   // beats the song is ahead of DriftOS's (and of where a nudge left it)
        double unit = 1;  // … within half of so many
    };
    bool beatLoop() const noexcept { return loop_.active && loopBeats_ > 0; }
    bool straight() const noexcept // from place to place in the song, as far as SYNC is concerned
    {
        return ! loop_.active && (diversion_ == Slip::Off || diversion_ == Slip::Hot);
    }
    Fixed placeInLoop(const Lock&) const noexcept;
    void matchBar(const BlockContext&, int at) noexcept;
    void alignLoop(const Lock&) noexcept;
    Lock lockAt(const BlockContext&, int at) const noexcept;
    void pickOctave(double bpm, bool afresh) noexcept;
    void steer(const BlockContext&) noexcept;
    // Up to n frames (n: how many it did). False: silence, l/r untouched.
    bool piece(const BlockContext&, int at, float* l, float* r, int& n) noexcept;
    bool scratch(float* l, float* r, int n) noexcept;
    bool moveByHand(float* l, float* r, int n) noexcept;
    void takeReports(std::int64_t nowNs, int frames) noexcept;
    void moveFinger(const Report&) noexcept;
    void followPush(const Report&) noexcept;
    void wheelTurn(std::int64_t timeNs) noexcept;
    void measureStroke(std::int64_t timeNs, double ticks) noexcept;
    double followStroke(double mean) noexcept;
    struct Motion; // … of a block, in pieces
    bool soundOf(const Motion&, float* l, float* r) noexcept;
    void letGo() noexcept;
    void readAhead(int n, Fixed pos, const float** in) noexcept;
    void copyOut(float* l, float* r, int n) noexcept; // from pos_, in its key
    void leave() noexcept;
    void goOver(float* const* to, int n) noexcept;
    void fetch(std::int64_t first, int n, float* l, float* r) const noexcept; // silence after the last decoded frame
    void resample(Fixed pos, Fixed step, float* l, float* r, int n, bool quick = false, Fixed glide = 0) noexcept;
    bool playPad(const BlockContext&, std::int64_t from, float* l, float* r, bool sounds) noexcept;
    void publish() noexcept;

    const std::shared_ptr<dsp::SongWindow> window_;
    const std::int64_t frames_;
    const double sampleRate_;
    const double still_, levelSlope_; // scratch level curve at this song rate
    const std::int64_t startFrames_;
    const double perStep_; // of the song's own speed
    const std::shared_ptr<const dsp::SongGrid> shared_;
    dsp::SongGrid shownGrid_;
    const std::shared_ptr<const dsp::CueCache> cueCache_;
    mutable std::atomic<int> refs_ {1};

    // message thread → audio thread, the last one counts
    std::atomic<std::uint32_t> play_ {0}; // a serial number << 1 | on
    std::atomic<std::int64_t> seekFrame_ {0}, beatOne_ {-1};
    std::atomic<std::uint32_t> seekSerial_ {0};
    std::atomic<float> tempo_ {0.0f};
    std::atomic<bool> sync_ {false}, quantize_ {true}, nudge_ {false}, followStop_ {true};
    static constexpr std::uint32_t kPlatter = 4u;
    std::atomic<std::uint32_t> grab_ {0}; // serial << 3 | platter << 2 | NUDGE << 1 | on
    std::atomic<double> drag_ {0.0}; // the last report's
    std::atomic<bool> missedDrag_ {false}; // full queue, use the last absolute position
    base::rt::SpscQueue<Report, 128> reports_;
    // … in order
    bool cueHeld_ = false, hotHeld_ = false; // producer's outstanding releases
    base::rt::SpscQueue<Command, 32> commands_;
    base::rt::SpscQueue<PadField, 512> padFields_;
    // both write; the project's answer follows the audio thread's own
    std::atomic<std::int64_t> cue_ {0};
    std::array<std::atomic<std::int64_t>, static_cast<std::size_t>(kHotCues)> hot_;
    // audio thread → message thread
    base::rt::SpscQueue<Mark, 32> marks_;
    std::atomic<std::int64_t> position_ {0};
    std::atomic<std::uint32_t> seekDone_ {0};
    std::atomic<bool> shownPlaying_ {false}, shownCueing_ {false}, shownWaiting_ {true}, shownHeld_ {false};
    std::atomic<float> shownSpeed_ {1.0f}, shownBend_ {0.0f};
    std::atomic<std::int64_t> shownIn_ {-1}, shownOut_ {-1}, shownReturn_ {-1};
    std::atomic<bool> shownLoop_ {false}, shownSlip_ {false};
    std::atomic<base::LoopError> shownError_ {base::LoopError::None};
    std::atomic<int> shownKey_ {0};
    std::atomic<bool> padActive_ {false};
    std::atomic<float> padX_ {0.0f}, padY_ {0.0f};
    std::atomic<std::uint32_t> marbleSteps_ {0};

    // audio thread
    std::uint32_t playSeen_ = 0, seekSeen_ = 0, grabSeen_ = 0, gridSeen_ = 0;
    dsp::BeatGrid grid_, analysis_;
    std::int64_t beatOneSeen_ = -1;
    bool playing_ = false;
    bool cueing_ = false; // CUE is held
    bool waiting_ = true; // for startFrames_ decoded frames
    bool cueActive_ = false; // playing from dsp::CueCache while SongWindow refills
    bool ended_ = false;  // it stopped by itself, at the last decoded frame
    bool align_ = false;  // SYNC: move to the beat as soon as it is silent
    enum class Launch : std::uint8_t { Off, Play, Match, Loading };
    Launch launch_ = Launch::Off; // only PLAY matches the bar, never a seek, CUE or recovery
    int launchBars_ = 0;
    std::int64_t launchFrom_ = 0; // before a cold start, in case the clock stops while loading
    std::uint64_t started_ = 0; // one-based block of the current run, excluding CUE
    bool synced_ = false; // … was on in the last block
    bool refining_ = false; // applying a small phase change from a revised grid
    double lean_ = 0;     // … beats a nudge has left the song ahead
    double beats_ = 1;    // … the song's for one of DriftOS's: 1, or a half, 2 …
    float gain_ = 0.0f;
    std::int64_t jump_ = kNoCue; // the frame to go on from once it is silent
    Fixed chase_ = -1; // … or from here: it goes on, unheard, until the song is decoded there (−1: it waits)
    Fixed pos_ = 0, step_; // step_: the song's own speed
    Fixed run_;            // … with the nudge's and the pull to the beat
    Fixed glide_ = 0;      // change of speed per output frame around that mean
    Fixed pull_ = 0;       // … of it, the pull's
    // Loop and slip are transports on the same file. The inaudible playhead needs no samples.
    base::DeckLoop<Fixed> loop_;
    Fixed wrapped_ = 0; // file frames crossed by loop joins in the last block
    double loopBeats_ = 0; // zero for marks off the beat, otherwise the loop's duration even after grid refinement
    double loopUnit_ = 1; // largest power of two that divides the beat count, including dotted loops
    Slip diversion_ = Slip::Off;
    int heldCue_ = -1; // the hot cue of Slip::Hot, whose release brings the song back
    int errorFrames_ = 0;
    static constexpr int kJoin = 32;
    int joining_ = 0;
    float tailL_ = 0, tailR_ = 0, joinL_ = 0, joinR_ = 0;
    Hand hand_;
    Finger finger_;
    Report report_;        // the next one
    bool reported_ = false; // … there is one, its time is not yet
    Nudge nudged_;
    std::array<Command, kHits> hits_ {};
    int hitCount_ = 0;
    // Keep each channel on a cache line boundary even when the report queue grows.
    alignas(kCacheLine) std::array<float, kScratch> left_ {}, right_ {};

    // the key
    int key_ = 0;
    int ratioKey_ = 0; // the shifter is set to
    int reach_ = 0;    // … and reads at most so far ahead, in output frames
    double ratio_ = 1; // … of the pitch
    // Another key while it runs: it starts again, and this is what it would have gone on with.
    alignas(16) std::array<float, kFadeFrames> leaving_[2] {};
    int leaves_ = 0; // … frames of it still to come
    std::unique_ptr<dsp::stretch::GrainStretcher> shifter_;
    std::vector<float> shiftIn_[2];
    Fixed shiftPos_ = 0;       // what it reads next: ahead of pos_
    bool shifting_ = false;    // it is running
    float shifted_ = 0.0f;     // its share of the sound
    bool keyLeaves_ = false;   // the hand has just taken the song: the next piece still has some of it

    // the pad
    std::unique_ptr<fxbank::XyFx> pad_;
    ::fx::ProcessContext padContext_ {};
    BlockContext padBlock_ {};
    Stroke stroke_;
};
} // namespace engine::sources
