#include "app/DeckHost.h"

#include "app/XyPad.h"
#include "base/Log.h"
#include "domain/SampleEdits.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/sources/DeckSource.h"
#include "model/Project.h"
#include "services/library/Workers.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <optional>
#include <utility>

namespace app
{
namespace decks = services::decks;
namespace lib = services::library;

namespace
{
constexpr int kKeepAfter = 60; // UI frames without another change
constexpr int kFade = 2;       // UI frames, longer than a player's fade
constexpr int kStripTop = 127;
constexpr std::int64_t kNowhere = -2; // Deck::resumeAt: the player has been sent there
constexpr std::string_view kTooMany = "Two decks play at once: this one stays silent";

const model::Track& trackAt(const model::Project& p, int scene, int track) noexcept
{
    return p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
}
bool inRange(int scene, int track) noexcept
{
    return scene >= 0 && scene < base::kScenes && track >= 0 && track < base::kTracks;
}
bool names(const model::Track& t, std::string_view song) noexcept
{
    return t.type == model::TrackType::Deck && ! t.deck.song.empty() && t.deck.song == song;
}
void setHotCue(model::DeckTrack& deck, int pad, std::int64_t frame) // kNoCue: none
{
    std::erase_if(deck.hotCues, [pad](const model::DeckCue& c) { return c.pad == pad; });
    if (frame == decks::SongData::kNoCue)
        return;
    const auto after = std::ranges::find_if(deck.hotCues, [pad](const model::DeckCue& c) { return c.pad > pad; });
    deck.hotCues.insert(after, model::DeckCue {pad, frame, {}});
}
} // namespace

DeckHost::DeckHost(edit::CommandBus& bus, engine::bridge::EngineBridge& bridge, lib::Workers& workers,
                   const base::threads::ThreadMap& threads, Roots roots, Occupied occupied,
                   std::filesystem::path songData, lib::StreamScheduler* scheduler)
    : bus_(bus), bridge_(bridge), workers_(workers), roots_(std::move(roots)), occupied_(std::move(occupied)),
      sharedScheduler_(scheduler),
      streamer_(scheduler != nullptr ? std::make_unique<decks::DeckStreamer>(*scheduler)
                                     : std::make_unique<decks::DeckStreamer>(threads)),
      songs_(songData.empty() ? nullptr : std::make_shared<decks::SongStore>(std::move(songData))),
      generation_(bus.generation())
{
}

DeckHost::~DeckHost()
{
    alive_.reset();
    for (auto& deck : decks_)
        close(*deck);
}

void DeckHost::Release::operator() (Player* p) const noexcept
{
    p->release();
}

// ---- the files (a worker) ----

void DeckHost::open(const std::filesystem::path& file, const decks::SongStore* songs,
                    const std::shared_ptr<dsp::StreamWake>& wake, Opened& out)
{
    try
    {
        auto source = lib::FileSource::open(file);
        if (! source)
        {
            out.error = source.error();
            return;
        }
        auto id = decks::songIdOf(*source.value());
        if (! id)
        {
            out.error = id.error();
            return;
        }
        out.id = std::move(id).value();
        auto reader = decks::SongReader::open(std::unique_ptr<lib::ByteSource>(std::move(source).value()));
        if (! reader)
        {
            out.error = reader.error();
            return;
        }
        // Once more for the song's picture. Without it the deck plays all the same.
        std::unique_ptr<decks::SongListener> whole;
        if (auto again = lib::FileSource::open(file))
            whole = decks::SongListener::open(std::move(again).value(), reader.value()->info());
        out.feed = std::make_shared<decks::SongFeed>(
            std::move(reader).value(), std::make_shared<dsp::SongWindow>(dsp::SongWindow::kDefaultBits, wake),
            std::move(whole));
        auto& feed = *out.feed;
        if (auto known = songs != nullptr ? songs->read(out.id) : std::nullopt; known && known->frames == feed.frames())
        {
            out.data = std::move(*known);
            out.known = true;
            out.restoredPicture = out.data.framesPerColumn == feed.peaks().framesPerColumn() &&
                                  songs->readWave(out.id, feed.peaksToRestore());
            if (out.restoredPicture && out.data.analysed)
                feed.restore(out.data.grid);
        }
        // Validate and prefill the first chunk on the loader before publishing the player.
        feed.serve();
        if (feed.failed() || feed.window().ahead() < std::min(feed.frames(), decks::SongFeed::kChunkFrames))
        {
            out.feed.reset();
            out.error = {"Cannot decode the start of this song"};
            return;
        }
        out.data.frames = feed.frames();
        out.data.sampleRate = feed.sampleRate();
        out.data.framesPerColumn = feed.peaks().framesPerColumn();
        out.data.analysed = feed.analysed();
        out.player.reset(
            new Player(feed.sharedWindow(), feed.frames(), feed.sampleRate(), feed.grid(), feed.sharedCueCache()));
    }
    catch (const std::bad_alloc&)
    {
        out.player.reset();
        out.feed.reset();
        out.error = {"Not enough memory for a deck"};
    }
}

void DeckHost::start(Deck& deck)
{
    deck.load = DeckStatus::Load::Loading;
    deck.retry = false;
    deck.error.clear();
    deck.kept = deck.song;
    deck.ticket = ++tickets_;
    if (prepared_.opened.feed != nullptr && prepared_.track == deck.track && prepared_.song == deck.song)
    {
        Opened ready = std::move(prepared_.opened);
        deck.file = prepared_.file;
        prepared_ = {};
        opened(deck, std::move(ready));
        return;
    }
    const auto* ref = bus_.project().sample(deck.song);
    const auto file = ref != nullptr ? lib::resolveSamplePath(ref->path, roots_()) : std::nullopt;
    if (! file)
    {
        deck.load = DeckStatus::Load::Failed;
        deck.error = "The song's file was not found";
        return;
    }
    deck.file = *file;
    auto result = std::make_shared<Opened>();
    workers_.run([file = *file, songs = songs_, wake = streamer_->wakeWord(), result] { open(file, songs.get(), wake, *result); },
                 [this, alive = std::weak_ptr<int>(alive_), ticket = deck.ticket, result] {
                     if (alive.expired())
                         return;
                     for (auto& d : decks_)
                         if (d->ticket == ticket)
                             return opened(*d, std::move(*result));
                 });
}

void DeckHost::opened(Deck& deck, Opened result)
{
    if (result.feed == nullptr)
    {
        if (deck.retry)
            return start(deck);
        deck.load = DeckStatus::Load::Failed;
        deck.error = result.error.message;
        APP_LOG_WARN("decks", "track %d: %s: %s (%s)", deck.track + 1, deck.file.string().c_str(),
                     result.error.message.c_str(), result.error.detail.c_str());
        return;
    }
    deck.feed = std::move(result.feed);
    deck.player = std::move(result.player);
    deck.data = std::move(result.data);
    deck.restoredPicture = result.restoredPicture;
    deck.kept = std::move(result.id);
    if (const auto* ref = bus_.project().sample(deck.song)) // now: its project may be gone when it is kept
    {
        auto place = placeFor(ref->path, deck.data.path);
        if (result.known && deck.data.path != place) // the file has moved
            deck.unsaved = kKeepAfter;
        deck.data.name = ref->name;
        deck.data.path = std::move(place);
    }
    deck.scene = -1;
    for (int i = 0; i < base::kScenes && ! result.known && deck.kept == deck.song; ++i) // the first it gets: the project's
        if (const auto& t = trackAt(bus_.project(), (scene_ + i) % base::kScenes, deck.track); names(t, deck.song))
        {
            const auto cues = cuesOf(t.deck);
            deck.data.cue = cues.cue;
            deck.data.hotCues = cues.hot;
            deck.unsaved = deck.data.hasCues() ? kKeepAfter : 0;
            break;
        }
    latestCues(deck.kept, deck.data);
    deck.player->setBeatOne(deck.data.beatOne);
    deck.feed->setCues(deck.data.cue, deck.data.hotCues);
    deck.pad = makePad(deck);
    deck.load = DeckStatus::Load::Ready;
    settled_ = false;
    streamer_->add(deck.feed);
}

std::string DeckHost::placeFor(const std::string& path, const std::string& before) const
{
    if (lib::splitLocation(path).kind != lib::LocationKind::Bundle)
        return path;
    auto roots = roots_();
    std::error_code ec;
    if (lib::splitLocation(before).kind != lib::LocationKind::Bundle)
        if (const auto there = lib::resolveSamplePath(before, roots); there && std::filesystem::is_regular_file(*there, ec))
            return before;
    const auto copy = lib::resolveSamplePath(path, roots); // not the deck's file: it can have been open before the save
    roots.bundle.clear();
    return copy ? lib::modelPathOf(*copy, roots) : before;
}

void DeckHost::latestCues(std::string_view song, decks::SongData& data) const
{
    for (const auto& d : decks_)
        if (d->kept == song && d->player != nullptr && &d->data != &data)
        {
            data.beatOne = d->data.beatOne;
            data.cue = d->data.cue;
            data.hotCues = d->data.hotCues;
        }
}

// The engine keeps its own reference until the player's places are given back (follow, install).
void DeckHost::close(Deck& deck)
{
    if (deck.player != nullptr)
    {
        deck.player->setPlaying(false);
        fading_ = kFade;
    }
    deck.padTouched = deck.again = false;
    if (deck.feed != nullptr)
    {
        streamer_->remove(deck.feed.get());
        captureAnalysis(deck);
        if (! deck.data.analysed && ! deck.restoredPicture &&
            deck.feed->peaks().known() == deck.feed->peaks().count())
            deck.unsaved = 1;
        if (deck.unsaved > 0 || deck.owed)
        {
            if (alive_)
                keep(deck);
            else if (songs_)
                (void) songs_->write(deck.kept, deck.data, deck.restoredPicture ? nullptr : &deck.feed->peaks(),
                                     songs_->turn());
        }
    }
    deck.feed.reset();
    deck.pad.reset();
    deck.player.reset();
    settled_ = false;
}

bool DeckHost::broken(const Deck& deck) noexcept
{
    return deck.load == DeckStatus::Load::Failed ||
           (deck.feed != nullptr && (deck.feed->failed() || deck.feed->cutOff()));
}

// Where it was, paused.
void DeckHost::reopen(Deck& deck)
{
    if (deck.player != nullptr)
    {
        const auto s = deck.player->state();
        deck.resumeAt = s.position;
        deck.resumeKey = s.key;
    }
    close(deck);
    start(deck);
}

void DeckHost::captureAnalysis(Deck& deck)
{
    if (! deck.data.analysed && deck.feed->analysed())
    {
        std::uint32_t seen = 0;
        deck.data.grid = {};
        (void) deck.feed->grid()->read(deck.data.grid, seen);
        deck.data.analysed = true;
        deck.unsaved = kKeepAfter;
    }
}

void DeckHost::keep(Deck& deck)
{
    deck.unsaved = 0;
    deck.owed = false;
    if (songs_ == nullptr || deck.feed == nullptr)
        return;
    if (const auto* ref = bus_.project().sample(deck.song)) // (gone with its project: as it was opened)
    {
        deck.data.name = ref->name;
        deck.data.path = placeFor(ref->path, deck.data.path);
    }
    auto lost = std::make_shared<bool>(false);
    workers_.run(
        [songs = songs_, song = deck.kept, data = deck.data, feed = deck.restoredPicture ? Feed {} : deck.feed,
         turn = songs_->turn(), lost] {
            if (const auto done = songs->write(song, data, feed ? &feed->peaks() : nullptr, turn); ! done)
            {
                APP_LOG_WARN("decks", "song data: %s (%s)", done.error().message.c_str(), done.error().detail.c_str());
                *lost = true;
            }
        },
        [this, alive = std::weak_ptr<int>(alive_), ticket = deck.ticket, lost] {
            if (alive.expired() || ! *lost)
                return;
            for (auto& d : decks_)
                d->owed = d->owed || d->ticket == ticket;
        });
}

void DeckHost::listSongs(std::function<void(std::vector<KnownSong>)> done)
{
    for (auto& deck : decks_) // what a deck still has to write comes first
        if (deck->unsaved > 0)
            keep(*deck);
    auto result = std::make_shared<std::vector<KnownSong>>();
    workers_.run(
        [songs = songs_, roots = roots_(), result] {
            if (songs == nullptr)
                return;
            for (auto& e : songs->list())
            {
                std::error_code none;
                const auto file = lib::resolveSamplePath(e.data.path, roots);
                const bool found = file && std::filesystem::exists(*file, none);
                result->push_back({std::move(e), found, false});
            }
        },
        [this, alive = std::weak_ptr<int>(alive_), result, done = std::move(done)] {
            if (alive.expired())
                return;
            for (auto& s : *result)
                s.loaded = std::ranges::any_of(decks_, [&s](const auto& d) { return d->kept == s.kept.song; });
            done(std::move(*result));
        });
}

void DeckHost::forgetSongs(std::vector<std::string> songs, std::function<void()> done)
{
    workers_.run(
        [store = songs_, songs = std::move(songs)] {
            for (const auto& s : songs)
                if (store != nullptr)
                    store->remove(s);
        },
        [alive = std::weak_ptr<int>(alive_), done = std::move(done)] {
            if (! alive.expired())
                done();
        });
}

std::unique_ptr<XyPad> DeckHost::makePad(Deck& deck)
{
    XyPad::Home h;
    h.prefix = "deck.xy.";
    // The deck owns the pad, and the pad is asked only for the playing scene's track.
    const auto values = [this, &deck]() -> const model::DeckTrack& {
        return trackAt(bus_.project(), scene_, deck.track).deck;
    };
    h.text = [values](std::string_view name) {
        for (const auto& v : values().pad)
            if (v.key == name)
                return v.value;
        return std::string();
    };
    h.setText = [this, values, &deck](std::string_view name, const std::string& value) {
        auto next = values();
        const auto at = std::ranges::find(next.pad, name, &model::DeckPadValue::key);
        if (at != next.pad.end())
            at->value = value;
        else
            next.pad.push_back({std::string(name), value, {}});
        domain::setDeck(bus_, scene_, deck.track, std::move(next), "DECK XY", std::hash<std::string_view> {}(name) | 1);
        deck.padValues = values().pad; // the pad has it already; any other change is read back
    };
    h.send = [&deck](engine::fxbank::XyField field, float value, int b) { return deck.player->pad(field, value, b); };
    h.feed = [&deck]() -> std::optional<XyPad::Feed> {
        const auto s = deck.player->state();
        return XyPad::Feed {0, s.marbleSteps, s.padX, s.padY};
    };
    return std::make_unique<XyPad>(std::move(h));
}

// ---- following the model ----

const DeckHost::Deck* DeckHost::find(int track, std::string_view song) const noexcept
{
    for (const auto& d : decks_)
        if (d->track == track && d->song == song)
            return d.get();
    return nullptr;
}

DeckHost::Deck* DeckHost::find(int track, std::string_view song) noexcept
{
    return const_cast<Deck*>(std::as_const(*this).find(track, song)); // lint-ok: this host's own deck
}

std::vector<DeckHost::Key> DeckHost::wantedBy(int scene) const
{
    std::vector<Key> keys;
    if (scene >= 0 && scene < base::kScenes)
        for (int t = 0; t < base::kTracks; ++t)
            if (const auto& track = trackAt(bus_.project(), scene, t);
                track.type == model::TrackType::Deck && ! track.deck.song.empty())
                keys.push_back({t, track.deck.song});
    return keys;
}

DeckHost::Player* DeckHost::wantedAt(int scene, int track) const noexcept
{
    const auto& t = trackAt(bus_.project(), scene, track);
    if (t.type != model::TrackType::Deck || t.deck.song.empty())
        return nullptr;
    const auto* deck = find(track, t.deck.song);
    return deck != nullptr ? deck->player.get() : nullptr;
}

DeckHost::Player* DeckHost::playerAt(int scene, int track) const noexcept
{
    return inRange(scene, track) && scene == scene_ ? wantedAt(scene, track) : nullptr;
}

// What the player did on its own (a pad, CUE) becomes an edit of the track that played it: the one it followed until now.
void DeckHost::takeMarks(Deck& deck)
{
    Player::Mark mark;
    while (deck.player->nextMark(mark))
    {
        if (deck.scene < 0 || ! names(trackAt(bus_.project(), deck.scene, deck.track), deck.song))
            continue;
        auto next = trackAt(bus_.project(), deck.scene, deck.track).deck;
        if (mark.hotCue < 0)
            next.cue = std::max<std::int64_t>(0, mark.frame);
        else
            setHotCue(next, mark.hotCue, mark.frame);
        domain::setDeck(bus_, deck.scene, deck.track, std::move(next), mark.hotCue < 0 ? "CUE" : "HOT CUE");
    }
}

DeckHost::Cues DeckHost::cuesOf(const model::DeckTrack& track)
{
    Cues cues;
    cues.cue = track.cue;
    cues.hot.fill(decks::SongData::kNoCue);
    for (const auto& c : track.hotCues)
        if (c.pad >= 0 && c.pad < base::kPads)
            cues.hot[static_cast<std::size_t>(c.pad)] = c.frame;
    return cues;
}

void DeckHost::followTrack(Deck& deck)
{
    const auto& t = trackAt(bus_.project(), scene_, deck.track).deck;
    auto& player = *deck.player;
    player.setTempo(t.tempo);
    player.setSync(t.sync);
    player.setQuantize(t.quantize);
    player.setNudge(t.nudge);
    player.setFollowStop(t.followStop);
    const bool another = std::exchange(deck.scene, scene_) != scene_;
    if (const auto cues = cuesOf(t); another || deck.cues != cues)
    {
        player.setCuePoint(cues.cue);
        for (std::size_t i = 0; i < cues.hot.size(); ++i)
            player.setHotCue(static_cast<int>(i), cues.hot[i]);
        if (deck.feed != nullptr)
            deck.feed->setCues(cues.cue, cues.hot);
        if (! another) // an edit: the song keeps what it changed, and only that, on whatever deck it is
        {
            for (auto& d : decks_)
                if (d->kept == deck.kept)
                {
                    if (cues.cue != deck.cues.cue)
                        d->data.cue = cues.cue;
                    for (std::size_t i = 0; i < cues.hot.size(); ++i)
                        if (cues.hot[i] != deck.cues.hot[i])
                            d->data.hotCues[i] = cues.hot[i];
                }
            deck.unsaved = kKeepAfter;
        }
        deck.cues = cues;
    }
    if (deck.resumeAt != kNowhere)
    {
        if (const auto from = deck.resumeAt >= 0 ? deck.resumeAt : t.cue; from > 0)
            player.seek(from);
        player.setKey(deck.resumeKey);
        deck.resumeAt = kNowhere;
        deck.resumeKey = 0;
    }
    if (another || deck.padValues != t.pad)
    {
        deck.padValues = t.pad;
        deck.pad->reload();
    }
    deck.pad->follow();
}

void DeckHost::followLoad()
{
    if (sharedScheduler_ != nullptr || ! audioStats_ || decks_.empty())
        return;
    // The load is the latest period's alone, one of a dozen in a UI frame: the highest counts for about half a second,
    // and a period that came too late for two.
    constexpr float kLess = 0.97f, kLate = 20.0f;
    const auto now = audioStats_();
    load_ = std::max(load_ * kLess, now.xruns != std::exchange(xruns_, now.xruns) ? kLate : now.load);
    streamer_->setAudioLoad(load_);
}

void DeckHost::follow(int scene, int queued)
{
    followLoad();
    fading_ = std::max(0, fading_ - 1);
    scene_ = std::clamp(scene, 0, base::kScenes - 1);
    const auto& project = bus_.project();
    const bool another = generation_ != bus_.generation();
    generation_ = bus_.generation();
    std::uint64_t edits = 0;
    for (const auto& s : bus_.sceneRevisions())
        edits = std::max(edits, s.scene);
    settled_ = settled_ && ! another && edits == edits_;
    edits_ = edits;

    // The songs to have, in the order they get their place.
    auto wanted = wantedBy(scene_);
    for (const auto& key : wantedBy(queued))
        if (std::ranges::none_of(wanted, [&](const Key& k) { return k.track == key.track && k.song == key.song; }))
            wanted.push_back(key);
    if (wanted.size() > static_cast<std::size_t>(kMaxDecks))
        wanted.resize(static_cast<std::size_t>(kMaxDecks));
    const auto isWanted = [&](const Deck& d) {
        return std::ranges::any_of(wanted, [&](const Key& k) { return k.track == d.track && k.song == d.song; });
    };

    // A deck no scene names any more goes, and so does everything of another project.
    const auto drop = [&](auto&& condition) {
        std::erase_if(decks_, [&](const auto& d) {
            if (! condition(*d))
                return false;
            close(*d);
            return true;
        });
    };
    drop([&](const Deck& d) {
        return another || std::ranges::none_of(project.scenes, [&](const model::Scene& s) {
                   return names(s.tracks[static_cast<std::size_t>(d.track)], d.song);
               });
    });
    for (const auto& key : wanted)
    {
        if (find(key.track, key.song) != nullptr)
            continue;
        if (static_cast<int>(decks_.size()) >= kMaxDecks)
        {
            const auto idle = std::ranges::find_if(decks_, [&](const auto& d) { return ! isWanted(*d); });
            if (idle == decks_.end())
                break;
            close(**idle);
            decks_.erase(idle);
        }
        auto deck = std::make_unique<Deck>();
        deck->track = key.track;
        deck->song = key.song;
        decks_.push_back(std::move(deck));
        start(*decks_.back());
    }
    prepared_ = {}; // a song chosen for a deck that found no place: its window is memory

    for (const auto& deck : decks_)
    {
        if (deck->player == nullptr)
            continue;
        if (deck->again && ! deck->player->state().playing)
        {
            reopen(*deck);
            continue;
        }
        takeMarks(*deck);
        if (names(trackAt(project, scene_, deck->track), deck->song))
            followTrack(*deck);
        else if (deck->padTouched)
            setTouch(*deck, false);
        captureAnalysis(*deck);
        if (deck->unsaved > 0 && --deck->unsaved == 0)
            keep(*deck);
    }
    for (auto& held : hands_)
        if (held >= 0 && playerAt(scene_, held) == nullptr)
            held = -1; // the player itself lets go when its scene does
    if (cueTrack_ >= 0 && playerAt(scene_, cueTrack_) == nullptr)
        cueTrack_ = -1;
    if (cueEnds_) // the queue was full
        endHotCue();

    if (settled_)
        return;
    settled_ = true;
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& held = installed_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (held == wantedAt(s, t))
                continue;
            settled_ = false; // looked through again in the next frame
            if (held == nullptr || wantedAt(s, t) != nullptr)
                continue; // (another deck's player simply replaces it: install)
            // A plug-in that has the place by now replaced the deck itself.
            if ((occupied_ && occupied_(s, t)) ||
                (fading_ == 0 && bridge_.installRaw(engine::bridge::InstallKind::Instrument, s, t, nullptr, nullptr)))
                held = nullptr;
        }
}

void DeckHost::install()
{
    if (decks_.empty() || settled_)
        return;
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& held = installed_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            auto* player = wantedAt(s, t);
            if (player == nullptr || player == held || (held != nullptr && fading_ > 0) || (occupied_ && occupied_(s, t)))
                continue;
            if (player->installInto(bridge_, s, t)) // else the queue is full: the next frame
                held = player;
        }
}

bool DeckHost::projectReady() const noexcept
{
    if (! settled_ || generation_ != bus_.generation())
        return false;
    for (const auto& deck : decks_)
        if (names(trackAt(bus_.project(), scene_, deck->track), deck->song) &&
            (deck->load == DeckStatus::Load::Loading ||
             (deck->player && ! deck->feed->failed() && deck->player->state().waiting)))
            return false;
    return true;
}

void DeckHost::exchange(int scene, int a, int b)
{
    if (! inRange(scene, a) || ! inRange(scene, b) || a == b)
        return;
    auto& row = installed_[static_cast<std::size_t>(scene)];
    std::swap(row[static_cast<std::size_t>(a)], row[static_cast<std::size_t>(b)]);
    settled_ = false;
    const auto moved = [a, b](int t) { return t == a ? b : t == b ? a : t; };
    for (auto& l : loads_)
        if (l.scene == scene)
            l.track = moved(l.track);
    if (scene != scene_)
        return;
    for (auto& deck : decks_)
        deck->track = moved(deck->track);
    stripTrack_ = moved(stripTrack_);
    cueTrack_ = moved(cueTrack_);
    if (heldCue_.deckCueScene == scene)
        heldCue_.track = static_cast<std::uint8_t>(moved(heldCue_.track));
    for (auto& held : hands_)
        held = moved(held);
}

void DeckHost::retry()
{
    for (auto& deck : decks_)
    {
        if (deck->owed)
            deck->unsaved = 1;
        deck->retry = deck->load == DeckStatus::Load::Loading;
        if (! broken(*deck))
            continue;
        if (deck->feed != nullptr)
        {
            std::error_code ec;
            const auto* ref = bus_.project().sample(deck->song); // the stick may be another place now
            const auto file = ref != nullptr ? lib::resolveSamplePath(ref->path, roots_()) : std::nullopt;
            if (! file || ! std::filesystem::is_regular_file(*file, ec))
                continue; // still away: what is decoded can play on
            deck->again = ! deck->feed->failed() && deck->player->state().playing; // only its analysis broke off
        }
        if (! deck->again)
            reopen(*deck);
    }
}

bool DeckHost::openFrom(const std::filesystem::path& folder) const
{
    return std::ranges::any_of(decks_, [&](const auto& deck) {
        return (deck->feed != nullptr || deck->load == DeckStatus::Load::Loading) &&
               lib::sampleUnderRoot(deck->file.string(), folder.string());
    });
}

// ---- the controls ----

DeckStatus DeckHost::status(int scene, int track) const
{
    DeckStatus out;
    if (! inRange(scene, track))
        return out;
    const auto& project = bus_.project();
    const auto& t = trackAt(project, scene, track);
    if (t.type != model::TrackType::Deck || t.deck.song.empty())
        return out;
    if (const auto* ref = project.sample(t.deck.song))
        out.name = ref->name.empty() ? std::string_view(ref->path) : std::string_view(ref->name);
    const auto* deck = find(track, t.deck.song);
    if (deck == nullptr)
    {
        const auto wanted = wantedBy(scene);
        const auto place = std::ranges::find_if(wanted, [&](const Key& k) { return k.track == track; }) - wanted.begin();
        out.load = place >= kMaxDecks ? DeckStatus::Load::Failed : DeckStatus::Load::Loading;
        if (place >= kMaxDecks)
            out.error = kTooMany;
        return out;
    }
    out.load = deck->load;
    out.error = deck->error;
    if (deck->player != nullptr)
    {
        const auto state = deck->player->state();
        out.playing = state.playing;
        out.waiting = state.waiting;
        out.position = state.position;
        out.loop = state.loop;
        out.frames = deck->player->frames();
        out.sampleRate = deck->player->sampleRate();
        out.cueing = state.cueing;
        out.held = state.held;
        out.padActive = state.padActive;
        out.tempo = t.deck.tempo;
        out.speed = state.speed;
        out.bend = state.bend;
        out.key = state.key;
        out.peaks = &deck->feed->peaks();
        out.analysed = deck->feed->analysed() || deck->feed->cutOff();
        out.grid = deck->player->beatGrid();
        out.markedBar = deck->data.beatOne >= 0;
        out.grid = out.grid.anchored(deck->data.beatOne);
        if (deck->feed->failed())
            out.error = "The song's file cannot be read any more";
    }
    return out;
}

void DeckHost::setPlaying(int scene, int track, bool on)
{
    if (auto* player = playerAt(scene, track))
        player->setPlaying(on);
}

void DeckHost::seek(int scene, int track, std::int64_t frame)
{
    if (auto* player = playerAt(scene, track))
        player->seek(frame);
}

void DeckHost::cue(int scene, int track, bool down)
{
    if (cueTrack_ >= 0 && (! down || cueTrack_ != track))
        if (auto* held = playerAt(scene_, cueTrack_)) // the deck it went down on, whatever is selected by now
            held->cue(false);
    cueTrack_ = -1;
    if (auto* player = playerAt(scene, track); player != nullptr && down)
    {
        player->cue(true);
        cueTrack_ = track;
    }
}

void DeckHost::hotCue(int scene, int track, int i)
{
    endHotCue();
    auto* player = playerAt(scene, track);
    if (! player || i < 0 || i >= base::kPads)
        return;
    const auto& cues = trackAt(bus_.project(), scene, track).deck.hotCues;
    if (std::ranges::find(cues, i, &model::DeckCue::pad) == cues.end())
    {
        player->hotCue(i); // setting a new marker is an edit, not part of the take
        return;
    }
    engine::notes::LiveNote note;
    note.deckCueScene = static_cast<std::int8_t>(scene);
    note.track = static_cast<std::uint8_t>(track);
    note.key = static_cast<std::uint8_t>(model::kFirstDeckCue + i);
    note.velocity = 100;
    if (bridge_.postNote(note))
        heldCue_ = note;
}

void DeckHost::endHotCue()
{
    if (heldCue_.deckCueScene < 0)
        return;
    heldCue_.velocity = 0;
    cueEnds_ = ! bridge_.postNote(heldCue_);
    if (! cueEnds_)
        heldCue_ = {};
}

void DeckHost::loop(int scene, int track, base::LoopAction action, int eighths)
{
    if (auto* player = playerAt(scene, track))
        player->loop(action, eighths);
}

void DeckHost::jumpBeats(int scene, int track, int beats)
{
    if (auto* player = playerAt(scene, track))
        player->jumpBeats(beats);
}

bool DeckHost::markBeatOne(int scene, int track, bool reset)
{
    if (playerAt(scene, track) == nullptr)
        return false;
    auto* deck = find(track, trackAt(bus_.project(), scene, track).deck.song);
    const auto s = status(scene, track);
    if (deck == nullptr || (! reset && (! s.grid.known() || s.waiting || s.position < 0 || s.position >= s.frames)))
        return false;
    for (auto& d : decks_) // it is the song's, on whatever deck it is
        if (d->kept == deck->kept && d->player != nullptr)
        {
            d->data.beatOne = reset ? -1 : s.position;
            d->player->setBeatOne(d->data.beatOne);
        }
    deck->unsaved = kKeepAfter;
    return true;
}

void DeckHost::clearHotCue(int scene, int track, int i)
{
    if (! inRange(scene, track))
        return;
    auto next = trackAt(bus_.project(), scene, track).deck;
    setHotCue(next, i, decks::SongData::kNoCue);
    domain::setDeck(bus_, scene, track, std::move(next), "HOT CUE");
}

void DeckHost::setKey(int scene, int track, int semitones)
{
    if (auto* player = playerAt(scene, track))
        player->setKey(semitones);
}

void DeckHost::setSync(int scene, int track, bool on)
{
    if (! inRange(scene, track))
        return;
    auto next = trackAt(bus_.project(), scene, track).deck;
    if (const auto* player = playerAt(scene, track); player != nullptr && next.sync && ! on)
        next.tempo = std::clamp(100.0 * (player->state().speed - 1.0), -Player::kMaxTempo, Player::kMaxTempo);
    next.sync = on;
    domain::setDeck(bus_, scene, track, std::move(next), "SYNC");
}

void DeckHost::hold(Hand hand, int track, bool on)
{
    auto& mine = hands_[static_cast<std::size_t>(hand)];
    const int others = hands_[1 - static_cast<std::size_t>(hand)];
    if (mine >= 0 && (! on || mine != track))
        if (auto* held = playerAt(scene_, mine))
            held->grab(false);
    mine = -1;
    if (auto* player = playerAt(scene_, track); player != nullptr && on && track != others)
    {
        player->grab(true);
        mine = track;
    }
}

void DeckHost::move(Hand hand, int track, double frames)
{
    if (auto* player = playerAt(scene_, track); player != nullptr && hands_[static_cast<std::size_t>(hand)] == track)
        player->drag(frames, inputNs_);
}

void DeckHost::grab(int scene, int track, bool on) { hold(Hand::Screen, track, on && scene == scene_); }

void DeckHost::drag(int scene, int track, double frames)
{
    if (scene == scene_)
        move(Hand::Screen, track, frames);
}

DeckHost::Deck* DeckHost::padOwner(int scene, int track) const noexcept
{
    const auto* player = playerAt(scene, track);
    for (const auto& d : decks_)
        if (player != nullptr && d->player.get() == player && d->scene == scene)
            return d.get();
    return nullptr;
}

XyPad* DeckHost::pad(int scene, int track) const
{
    const auto* deck = padOwner(scene, track);
    return deck != nullptr ? deck->pad.get() : nullptr;
}

void DeckHost::setTouch(Deck& deck, bool on)
{
    deck.padTouched = on;
    deck.pad->set("deck.xy.touch", 0, on ? 1.0f : 0.0f);
}

void DeckHost::touchPad(int scene, int track, bool on)
{
    for (auto& d : decks_)
        if (d->padTouched)
            setTouch(*d, false);
    if (auto* deck = padOwner(scene, track); deck != nullptr && on)
        setTouch(*deck, true);
}

// ---- the touch strip ----

void DeckHost::setStrip(int track, Strip mode)
{
    if (stripHeld_)
        stripMoved(0, false);
    stripTrack_ = mode == Strip::Off ? -1 : track;
    strip_ = mode;
}

bool DeckHost::stripMoved(int position, bool contact)
{
    auto* player = playerAt(scene_, stripTrack_);
    if (player == nullptr)
    {
        stripHeld_ = false;
        return false;
    }
    position = std::clamp(position, 0, kStripTop);
    const bool down = contact && ! stripHeld_;
    stripHeld_ = contact;
    if (strip_ == Strip::Search)
    {
        if (contact && (down || position != stripFrom_))
            player->seek(player->frames() * position / kStripTop);
        stripFrom_ = position;
        return true;
    }
    if (down)
    {
        stripFrom_ = position;
        hold(Hand::Strip, stripTrack_, true);
    }
    if (contact)
        move(Hand::Strip, stripTrack_, kStripSeconds * player->sampleRate() * (position - stripFrom_) / kStripTop);
    else
        hold(Hand::Strip, stripTrack_, false);
    return true;
}

int DeckHost::stripPlace() const
{
    const auto* player = playerAt(scene_, stripTrack_);
    if (player == nullptr || player->frames() <= 0)
        return -1;
    return static_cast<int>(std::clamp<std::int64_t>(player->state().position * kStripTop / player->frames(), 0,
                                                     kStripTop));
}

void DeckHost::load(int scene, int track, const std::filesystem::path& file,
                    std::function<void(const base::Error&)> failed)
{
    if (! inRange(scene, track))
        return;
    auto result = std::make_shared<Opened>();
    const auto ticket = ++tickets_;
    std::erase_if(loads_, [&](const Loading& l) { return l.scene == scene && l.track == track; });
    loads_.push_back({scene, track, ticket});
    workers_.run([file, songs = songs_, wake = streamer_->wakeWord(), result] { open(file, songs.get(), wake, *result); },
                 [this, alive = std::weak_ptr<int>(alive_), generation = bus_.generation(), file, result, ticket,
                  failed = std::move(failed)] {
                     if (alive.expired())
                         return;
                     const auto at = std::ranges::find(loads_, ticket, &Loading::ticket);
                     if (at == loads_.end()) // another file was chosen since
                         return;
                     const auto [s, t, own] = *at; // the track may have moved since
                     loads_.erase(at);
                     if (generation != bus_.generation())
                         return;
                     if (result->feed == nullptr)
                     {
                         if (failed)
                             failed(result->error);
                         return;
                     }
                     const model::SampleRef song {result->id, lib::modelPathOf(file, roots_()), file.stem().string(), {}};
                     latestCues(song.id, result->data);
                     model::DeckTrack cues;
                     cues.cue = result->data.cue;
                     for (int i = 0; i < base::kPads; ++i)
                         setHotCue(cues, i, result->data.hotCues[static_cast<std::size_t>(i)]);
                     const bool had = names(trackAt(bus_.project(), s, t), song.id);
                     if (s == scene_)
                         prepared_ = {t, song.id, file, std::move(*result)};
                     domain::assignSong(bus_, s, t, song, cues);
                     for (auto& d : decks_) // this deck, if it has the song already, and any other one that missed it
                         if (d->song == song.id && broken(*d))
                             reopen(*d);
                     if (had)
                         prepared_ = {};
                 });
}
} // namespace app
