// The DECK tracks' songs in the application: opens the files on the library's workers, streams them
// (services/decks/DeckStreamer) and installs their players (engine/sources/DeckSource) for the tracks that name them.
//
// At most kMaxDecks songs are open at once: those of the playing scene first, then of the queued one. A scene's DECK
// tracks beyond that stay silent and say so. A deck belongs to its track number and its song: every scene with that
// song on that track plays the same deck, so the song goes on over a change between them. A deck the playing scene
// does not use keeps its place, paused, until another song needs its memory.
//
// The model is the truth: a track's type, song, TEMPO, SYNC, cues and XY pad are followed once per UI frame, so undo, a
// scene copy or another project need nothing of their own here. A cue set on the deck itself comes back from its player
// and becomes an edit. Where the song is, whether it plays and its key are not saved.
//
// What is found out about a song, and its cues, are also kept for the song itself (services/decks/SongStore.h): loaded
// onto any deck it has them again. A song in a project keeps the project's cues.
//
// Lifetime: create after the engine and the sample host, destroy before them, once the audio has stopped. Message
// thread only.
#pragma once

#include "base/DeckLoop.h"
#include "base/Limits.h"
#include "base/Result.h"
#include "base/threads/ThreadMap.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "engine/notes/NoteRouter.h"
#include "hal/Audio.h"
#include "services/decks/DeckStreamer.h"
#include "services/decks/SongStore.h"
#include "model/Track.h"
#include "services/library/Locations.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace engine
{
namespace bridge
{
class EngineBridge;
}
namespace sources
{
class DeckSource;
}
} // namespace engine
namespace services::library
{
class StreamScheduler;
class Workers;
}

namespace app
{
class XyPad;

struct DeckStatus
{
    enum class Load : std::uint8_t
    {
        Empty, // no song, or not a DECK track
        Loading,
        Ready,
        Failed // error says why
    };
    Load load = Load::Empty;
    std::string_view name {};  // the song's, from the project
    std::string_view error {}; // also of a Ready song whose file cannot be read on
    bool playing = false, waiting = false;
    bool cueing = false; // it plays only as long as CUE is held
    bool held = false;   // a hand is on it
    bool padActive = false; // its XY pad's effect plays
    base::DeckLoop<std::int64_t> loop {};
    std::int64_t position = 0, frames = 0; // the file's frames
    double sampleRate = 0;
    double tempo = 0;                      // TEMPO, percent
    double speed = 1; // of the song as it plays, SYNC and TEMPO included
    double bend = 0;  // … and what a nudge adds to it
    int key = 0;      // semitones
    dsp::BeatGrid grid {}; // its beats, if they are known
    bool markedBar = false; // … and beat one is where markBeatOne put it
    bool analysed = false; // the whole song has been looked at
    const dsp::SongPeaks* peaks = nullptr; // the song's picture; until the next follow()
    double seconds(std::int64_t frame) const noexcept
    {
        return sampleRate > 0 ? static_cast<double>(frame) / sampleRate : 0.0;
    }
};

class DeckHost final : public domain::StripTaker
{
public:
    static constexpr int kMaxDecks = 2;
    static constexpr double kStripSeconds = 1.8; // of the song under the whole touch strip (Jog)
    using Roots = std::function<services::library::SampleRoots()>;
    // Whether a plug-in still holds the track's place in the engine: the deck waits for it to leave.
    using Occupied = std::function<bool(int scene, int track)>;

    DeckHost(edit::CommandBus& bus, engine::bridge::EngineBridge& bridge, services::library::Workers& workers,
             const base::threads::ThreadMap& threads, Roots roots, Occupied occupied = {},
             std::filesystem::path songData = {}, // the songs' folder ("": nothing is kept)
             services::library::StreamScheduler* scheduler = nullptr); // optional shared Role::Stream scheduler
    ~DeckHost();
    DeckHost(const DeckHost&) = delete;
    DeckHost& operator= (const DeckHost&) = delete;

    // What the audio thread says of itself, looked at once per UI frame: with much to do, a song's analysis takes longer.
    void setAudioStats(std::function<hal::AudioStats()> stats) { audioStats_ = std::move(stats); }

    // Once per UI frame, before the plug-in host's: the places decks no longer have are given back, so that a plug-in
    // installed there afterwards stays. `queued`: the scene that comes next (−1 none).
    void follow(int scene, int queued);
    // … and after it: loaded players are installed.
    void install();
    // The playing scene's decks have their players and first decoded audio. Song analysis can follow.
    bool projectReady() const noexcept;
    // Tracks a and b of the scene exchanged lanes (domain::EngineSync's hook): their decks go along.
    void exchange(int scene, int a, int b);
    // A stick came or went: songs that could not be opened or read on are tried again, and so is what could not be kept.
    void retry();
    // A song below this folder is open, or being opened: its stick cannot be unmounted.
    bool openFrom(const std::filesystem::path& folder) const;

    // 0-based scene and track.
    DeckStatus status(int scene, int track) const;
    void setPlaying(int scene, int track, bool on);
    void seek(int scene, int track, std::int64_t frame);
    void cue(int scene, int track, bool down);
    void hotCue(int scene, int track, int i); // plays from it, or sets it here
    void endHotCue(); // the finger on it is gone: with SLIP the song is back where it would be
    void loop(int scene, int track, base::LoopAction action, int eighths); // `eighths` of a beat, for Auto
    void jumpBeats(int scene, int track, int beats); // back below 0; the song stays on its beat
    // The beat nearest to the song's place is the first of a bar from now on, or `reset`: as the analysis has it. Kept
    // with the song's data, for every deck and project. False: no beats are known, or none is there.
    bool markBeatOne(int scene, int track, bool reset);
    void clearHotCue(int scene, int track, int i);
    void setKey(int scene, int track, int semitones);
    // SYNC. Off, the song goes on at the speed it has: TEMPO takes it over, in the same undo step.
    void setSync(int scene, int track, bool on);
    // A finger on the song: grab, drag to `frames` of the song from there, let go. It scratches, or nudges with JOG on
    // NUDGE (model::DeckTrack::nudge).
    void grab(int scene, int track, bool on);
    void drag(int scene, int track, double frames);
    // When the input that is handled now was made, monotonic (0: now): a frame's worth arrives at once, and a song under a
    // finger goes by when it was where.
    void inputAt(std::int64_t timeNs) noexcept { inputNs_ = timeNs; }
    // Its XY pad. Null: no song is loaded.
    XyPad* pad(int scene, int track) const;
    // A finger on it. The one that is lifted lets go of the pad it came down on, whatever is selected or plays by then.
    void touchPad(int scene, int track, bool on);

    // The touch strip on one deck of the playing scene.
    enum class Strip : std::uint8_t
    {
        Off,
        Search, // the strip is the whole song
        Jog     // a finger on it is one on the song
    };
    Strip strip(int track) const noexcept { return track == stripTrack_ ? strip_ : Strip::Off; }
    bool stripSearchActive() const noexcept { return strip_ == Strip::Search; }
    void setStrip(int track, Strip mode); // one deck at a time has it
    // Its contact, 0 … 127. False: no deck has the strip, or its song is not loaded.
    bool stripMoved(int position, bool contact) override;
    // Where the song is along the strip, 0 … 127; −1: as above.
    int stripPlace() const override;

    services::decks::SongStore* songs() const noexcept { return songs_.get(); } // null: nothing is kept
    // The songs something is kept of, read on a worker.
    struct KnownSong
    {
        services::decks::SongStore::Entry kept;
        bool found = false;  // its file is there now
        bool loaded = false; // in a deck of the project
    };
    void listSongs(std::function<void(std::vector<KnownSong>)> done);
    // Takes what is kept of them off the disk; the songs, and the cues a project has of them, stay.
    void forgetSongs(std::vector<std::string> songs, std::function<void()> done);

    // BROWSE: `file` onto a DECK track. It is opened on a worker; then the track names it (one undo step). `failed`
    // (optional) hears why not. Of several files chosen in a row for a track the last one counts. The song the track has
    // already keeps what the project says of it: it is only looked for in its new place, and opened if it was not.
    void load(int scene, int track, const std::filesystem::path& file, std::function<void(const base::Error&)> failed);

private:
    using Player = engine::sources::DeckSource;
    struct Release
    {
        void operator() (Player* p) const noexcept;
    };
    using Feed = std::shared_ptr<services::decks::SongFeed>;
    struct Opened // what a worker brings back
    {
        Feed feed;
        std::unique_ptr<Player, Release> player;
        services::decks::SongData data; // what was known about the song
        bool known = false;
        bool restoredPicture = false;
        base::Error error;
        std::string id; // the song's
    };
    struct Cues // of a track; services::decks::SongData::kNoCue: none
    {
        std::int64_t cue = 0;
        std::array<std::int64_t, base::kPads> hot {};
        friend bool operator== (const Cues&, const Cues&) = default;
    };
    struct Deck
    {
        int track = 0;
        std::string song; // as the project names it
        std::string kept; // … and as the store does: by what its file holds now, should another one have its place
        std::filesystem::path file;
        DeckStatus::Load load = DeckStatus::Load::Loading;
        std::string error;
        Feed feed;
        std::unique_ptr<Player, Release> player;
        std::unique_ptr<XyPad> pad;
        std::int64_t resumeAt = -1; // −1: at its cue point, −2: it is there
        int resumeKey = 0;
        std::uint64_t ticket = 0; // of the job that opens it
        int scene = -1; // whose track the player follows
        Cues cues; // what it was told
        std::vector<model::DeckPadValue> padValues;
        bool padTouched = false; // by a finger
        bool again = false; // its file is back: it is opened anew once the song stops
        bool retry = false; // the same while it was being opened: once more, should that fail
        services::decks::SongData data; // as the store has it, or will in …
        int unsaved = 0;                // … so many UI frames (0: it has)
        bool restoredPicture = false;
        bool owed = false;              // … or could not: with the next change
    };
    struct Key
    {
        int track = 0;
        std::string_view song;
    };

    static Cues cuesOf(const model::DeckTrack& track);
    static bool broken(const Deck& deck) noexcept; // its file could not be read, or not to the end
    static void open(const std::filesystem::path& file, const services::decks::SongStore* songs,
                     const std::shared_ptr<dsp::StreamWake>& wake, Opened& out);
    const Deck* find(int track, std::string_view song) const noexcept;
    Deck* find(int track, std::string_view song) noexcept;
    Player* wantedAt(int scene, int track) const noexcept;
    void start(Deck& deck);
    void opened(Deck& deck, Opened result);
    void close(Deck& deck);
    void reopen(Deck& deck);
    void latestCues(std::string_view song, services::decks::SongData& data) const; // as another deck has them
    void followTrack(Deck& deck);
    void takeMarks(Deck& deck);
    static void captureAnalysis(Deck& deck);
    void keep(Deck& deck); // its data, in the store
    std::unique_ptr<XyPad> makePad(Deck& deck);
    void followLoad();
    Player* playerAt(int scene, int track) const noexcept; // null: not in the playing scene, or not loaded
    Deck* padOwner(int scene, int track) const noexcept;
    static void setTouch(Deck& deck, bool on);
    // Two fingers, each on a song of its own: of one song the first has it.
    enum class Hand : std::uint8_t
    {
        Screen,
        Strip
    };
    void hold(Hand hand, int track, bool on);
    void move(Hand hand, int track, double frames);
    std::vector<Key> wantedBy(int scene) const;

    edit::CommandBus& bus_;
    engine::bridge::EngineBridge& bridge_;
    services::library::Workers& workers_;
    // Where the kept data says that the song's file is. The data is for every project: a project's own copy ("$Bundle/…") is
    // of no use to the others, so the place before stays while the file is there, else that copy is named by its full path.
    std::string placeFor(const std::string& path, const std::string& before) const;

    Roots roots_;
    Occupied occupied_;
    services::library::StreamScheduler* sharedScheduler_ = nullptr; // non-owning when shared with SampleHost
    std::unique_ptr<services::decks::DeckStreamer> streamer_;
    std::shared_ptr<services::decks::SongStore> songs_;
    std::vector<std::unique_ptr<Deck>> decks_;
    // The player the engine holds a reference to per (scene, track); compared only.
    std::array<std::array<const Player*, base::kTracks>, base::kScenes> installed_ {};
    // Every place has the player it wants, as of these edits: nothing to look through until there is another one.
    bool settled_ = false;
    std::uint64_t edits_ = 0;
    std::function<hal::AudioStats()> audioStats_;
    std::uint64_t xruns_ = 0;
    float load_ = 0; // the highest of late
    int scene_ = 0;
    std::uint64_t generation_ = 0, tickets_ = 0;
    struct Loading
    {
        int scene = 0, track = 0;
        std::uint64_t ticket = 0;
    };
    std::vector<Loading> loads_; // each track's latest load(), until its file is open
    int fading_ = 0; // UI frames in which no player takes another's place: a song that is left fades out
    // A song load() opened for a track that is about to name it.
    struct Prepared
    {
        int track = -1;
        std::string song;
        std::filesystem::path file;
        Opened opened;
    } prepared_;
    int stripTrack_ = -1;
    Strip strip_ = Strip::Off;
    bool stripHeld_ = false;
    int stripFrom_ = 0;     // where the finger came down
    std::array<int, 2> hands_ {-1, -1}; // the deck that each Hand holds
    std::int64_t inputNs_ = 0;          // inputAt
    int cueTrack_ = -1;                 // the one whose CUE is held
    engine::notes::LiveNote heldCue_ {}; // the hot cue a finger is on (deckCueScene −1: none) …
    bool cueEnds_ = false;               // … and its end has still to be sent
    std::shared_ptr<int> alive_ = std::make_shared<int>(0); // a worker's completion after this host is gone does nothing
};
} // namespace app
