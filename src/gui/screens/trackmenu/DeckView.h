// The selected DECK track's song (view "deck.view", commands "deck.*"), provided by the app over its deck host.
#pragma once

#include "base/DeckLoop.h"
#include "base/Limits.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kDeckView = "deck.view";
inline constexpr std::string_view kDeckPlay = "deck.play";       // PLAY / PAUSE
inline constexpr std::string_view kDeckRestart = "deck.restart"; // to the start, playing on or paused as it is
inline constexpr std::string_view kDeckCue = "deck.cue";         // a = 1 CUE pressed, 0 let go
inline constexpr std::string_view kDeckHotCue = "deck.hotCue";   // a = 0 … 15; b = 1: takes it off
inline constexpr std::string_view kDeckHotCueUp = "deck.hotCueUp"; // the finger on it is gone (SLIP)
inline constexpr std::string_view kDeckLoop = "deck.loop";       // a = base::LoopAction, b = eighths of a beat (Auto)
inline constexpr std::string_view kDeckJump = "deck.jump";       // a = beats, back below 0
inline constexpr std::string_view kDeckBeatOne = "deck.beatOne"; // here is a bar's first beat; a = 1: as it was found
inline constexpr std::string_view kDeckBank = "deck.bank";       // the DECK page's sixteen places: a = 1 the loop keys
inline constexpr std::string_view kDeckKey = "deck.key";         // a = semitones, 0 = as recorded
inline constexpr std::string_view kDeckGrab = "deck.grab";       // a finger on the song: a = 1 down, 0 let go
inline constexpr std::string_view kDeckDrag = "deck.drag"; // … moved it by a / kDeckDragSpan seconds since it came down
inline constexpr int kDeckDragSpan = 10'000;
inline constexpr std::string_view kDeckSyncKey = "deck.sync", kDeckQuantizeKey = "deck.quantize"; // values, on or off
inline constexpr std::string_view kDeckNudgeKey = "deck.nudge"; // JOG: 0 = a finger on the song scratches, 1 = nudges
inline constexpr std::string_view kDeckFollowStopKey = "deck.followStop"; // DriftOS's STOP stops the song too
// The value of the deck's STRIP button: 0 = the touch strip is the ribbon, 1 = SEARCH, 2 = as a finger on the song.
inline constexpr std::string_view kDeckStripKey = "deck.strip";
inline constexpr std::string_view kDeckScreen = "track.deck", kDeckXyScreen = "track.deckXy"; // the deck's pages
inline constexpr std::string_view kDeckXyView = "deck.xy"; // the deck's own pad (xyfx/XyFxView.h), values "deck.xy.*"
inline constexpr std::string_view kDeckSeek = "deck.seek";   // a = the place, 0 … kDeckSeekSpan (the song's end)
inline constexpr std::string_view kDeckSeekBy = "deck.seekBy"; // a = detents of SEEK, b = 1 with SHIFT (fine)
inline constexpr int kDeckSeekSpan = 1'000'000;
inline constexpr int kDeckDevices = 3; // of a deck's device chain

struct DeckView
{
    enum class State : std::uint8_t
    {
        Empty, // no song
        Loading,
        Ready,
        Failed // error says why
    };
    State state = State::Empty;
    std::string_view name {}, error {}; // `error` also on a Ready song whose file cannot be read on
    bool playing = false, waiting = false; // waiting: PLAY is on, the song is not decoded there yet
    bool cueing = false;                   // it plays only as long as CUE is held
    bool held = false;                     // a hand is on it
    bool padActive = false;                // its XY pad's effect plays
    bool sync = false, quantize = false;
    bool nudge = false; // kDeckNudgeKey's
    int strip = 0; // kDeckStripKey's
    int key = 0;   // semitones
    double seconds = 0, length = 0; // of the song at its recorded speed
    double tempo = 0;               // percent
    double speed = 1;               // of the song as it plays, SYNC and TEMPO included
    double bend = 0;                // … and what a nudge adds to it
    // Its beats, in seconds of the song: how far apart and where a bar's first one is; beat 0 = not known, `searching`:
    // not yet.
    double beat = 0, downbeat = 0;
    bool searching = false;
    bool markedBar = false; // `downbeat` is where SET 1 put it
    base::DeckLoop<double> loop {}; // in seconds of the song
    bool loopKeys = false; // kDeckBank's
    static constexpr double kNoCue = -1;
    double cue = 0;
    std::array<double, base::kPads> hotCues = noCues(); // kNoCue: none
    // The song's picture. It grows while the song plays: a column that is not known yet is 0, any other
    // 0x01HHMMLL, the peaks of its highs, mids and lows.
    struct Wave
    {
        static constexpr int kWhole = 756; // columns of the whole song
        using Word = std::atomic<std::uint32_t>;
        const Word *columns = nullptr, *whole = nullptr;
        std::int64_t count = 0, known = 0; // of `columns`
        double perSecond = 0;
    } wave {};

    // The scene's other deck: its track (1–16, 0 = none) and song.
    int track = 0, otherTrack = 0;
    std::string_view otherName {};

    static constexpr std::array<double, base::kPads> noCues() noexcept
    {
        std::array<double, base::kPads> none {};
        none.fill(kNoCue);
        return none;
    }
    static int colourOf(int hotCue) noexcept { return hotCue + 1; } // the pad colour it has in SLICE, 1 … 16
    bool ready() const noexcept { return state == State::Ready; }
    // 0 … 3, the beat of the bar at `at` seconds; below 0 not known.
    int beatOfBar(double at) const noexcept
    {
        if (! ready() || beat <= 0)
            return -1;
        const auto n = static_cast<std::int64_t>(std::floor((at - downbeat) / beat + 1e-6));
        return static_cast<int>((n % 4 + 4) % 4);
    }
    double bpm() const noexcept { return beat > 0 ? 60.0 / beat * speed : 0.0; } // as it plays
    // −1 a nudge holds it back, 1 it pushes, 0 none that is worth telling.
    int nudging() const noexcept { return bend > 0.002 ? 1 : bend < -0.002 ? -1 : 0; }
    float fraction() const noexcept
    {
        return length > 0 ? static_cast<float>(seconds < length ? seconds / length : 1.0) : 0.0f;
    }
};
} // namespace gui::screens
