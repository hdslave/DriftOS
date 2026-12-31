#include "engine/seq/DrumMachine.h"

#include "base/StepMask.h"
#include "engine/ExchangeBits.h"
#include "model/MusicTime.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace engine::seq
{
namespace
{
constexpr unsigned kAllTracks = 0xffffu; // lint-ok: one bit a track
constexpr unsigned kAllDrums = (1u << drums::kDrums) - 1u;

// How the drums take the track's written steps.
enum Mode : std::uint8_t
{
    Alone,  // PLAY: not at all
    Gated,  // GATE: a written step lets every drum through
    Around, // ADD, MY PARTS: each note is a stroke of its drum
};
Mode modeOf(const GenSpec& g) noexcept
{
    return g.route == 1 ? Gated : g.playsWritten() ? Around : Alone;
}
} // namespace

// ---- the run ----

void Sequencer::followTrack(const Sequencer& main, int track, int scene, bool join) noexcept
{
    const auto from = static_cast<std::size_t>(track & kTrackMask);
    const auto s = static_cast<std::size_t>(scene & kSceneMask);
    const auto allOf = [from](unsigned mask)
    { return static_cast<std::uint16_t>(mask >> from & 1u ? kAllTracks : 0u); };
    bool moved = false; // what a segment's steps are placed by
    const auto take = [&moved](auto& mine, const auto& theirs)
    {
        moved = moved || mine != theirs;
        mine = theirs;
    };
    const auto spread = [from](auto& mine, const auto& theirs)
    {
        const bool changed = mine[0] != theirs[from];
        if (changed)
            mine.fill(theirs[from]);
        return changed;
    };
    if (join)
    {
        // JAM's gestures go on, and a caught bar plays as it was, without this kit.
        performance_.reset();
        performance_.gesture = main.performance_.gesture;
        performance_.ribbon = main.performance_.ribbon;
        performance_.fill = main.performance_.fill;
        performance_.held = main.performance_.held;
        for (auto& bar : performance_.history)
            bar.used = 0;
        performance_.dirty = true;
        ++genEpoch_; // the decisions of an earlier run
        genAhead_ = genPending_ = 0;
        genPassed_ = static_cast<std::uint16_t>(kAllTracks);
        lull_ = {};
        decidedValid_ = hasOlder_ = false;
        sampleRate_ = main.sampleRate_;
        zeroFadeFrames_ = main.zeroFadeFrames_;
        genBpm_ = main.genBpm_;
        clock_ = main.clock_;
        blockStart_ = main.blockStart_;
        hasPrev_ = main.hasPrev_;
        cur_ = main.cur_;
        prev_ = main.prev_;
        playing_ = main.playing_;
    }
    starts_ = main.starts_;
    take(seed_, main.seed_);
    take(swing_, main.swing_);
    lfoTrack_ = static_cast<int>(from);
    stepLfos_ = main.stepLfos_;
    stockMidiGateTiming_[s] = main.stockMidiGateTiming_[s];
    moved = spread(trackOffset_[s], main.trackOffset_[s]) || moved;
    offsetTracks_[s] = allOf(main.offsetTracks_[s]);
    spread(gate_[s], main.gate_[s]);
    spread(condition_[s], main.condition_[s]);
    spread(prob_[s], main.prob_[s]);
    spread(early_, main.early_);
    earlyTracks_ = allOf(main.earlyTracks_);
    // FOLLOW ACTIONS: the drums take the track's steps from where it takes them.
    moved = spread(src_, main.src_) || moved;
    moved = spread(srcOrigin_, main.srcOrigin_) || moved;
    spread(srcNext_, main.srcNext_);
    srcMask_ = allOf(main.srcMask_);
    take(srcScene_, main.srcScene_);
    take(srcPattern_, main.srcPattern_);
    cutAt_ = main.cutAt_;
    cutPending_ = main.cutPending_;
    fence_ = main.fence_;
    fenced_ = main.fenced_;
    if (moved)
        ++rowRevision_;
}

void Sequencer::wakeWith(const Sequencer& main) noexcept
{
    clock_ = main.clock_;
    blockStart_ = main.blockStart_;
    cur_ = main.cur_;
    prev_ = main.prev_;
    if (genBpm_ != main.genBpm_)
        retimeFree(main.genBpm_);
}

// ---- one track's player ----

void DrumMachine::prepare(double sampleRate) noexcept
{
    seq_.prepare(sampleRate);
    rolls_.prepare(sampleRate);
    rolls_.setSequencer(&seq_);
    for (auto& slot : slots_)
        clearSlot(slot);
    voices_ = {};
    numWaiting_ = 0;
    asleep_ = false;
}

void DrumMachine::clearSlot(Slot& slot) noexcept
{
    if (slot.from.scene >= 0)
        seq_.install(slot.from.scene, slot.from.pattern, nullptr);
    slot.from = {};
}

void DrumMachine::begin(const Sequencer& main, const PerfStage& rolls, const Kits& kits, const StepKeySource& keys,
                        int track, const BlockBuffers::Timing& timing, bool join) noexcept
{
    const int scene = timing.scene & (kScenes - 1);
    const auto kitOf = [&](int s) -> const drums::Kit&
    { return kits[static_cast<std::size_t>(s)][static_cast<std::size_t>(track)]; };
    if (join)
    {
        for (auto& slot : slots_)
            clearSlot(slot);
        voices_ = {};
    }
    else if (asleep_)
        seq_.wakeWith(main);
    seq_.followTrack(main, track, scene, join);
    rolls_.followTrack(rolls, track, scene, join || asleep_);
    asleep_ = false;
    const int leaving = ! join && timing.boundary.has ? seq_.runScene() : scene;
    playing_ = {kitOf(leaving), kitOf(scene)};
    for (const int s : {leaving, scene})
        setVoices(main, kitOf(s), track, s);
    for (auto& slot : slots_)
        slot.used = false;
    setPattern(main, kitOf(scene), keys, track, scene, timing.pattern);
    if (! join && timing.boundary.has && seq_.hasRun())
        setPattern(main, kitOf(leaving), keys, track, leaving, seq_.runPattern());
    const auto sources = main.sourcePatterns(track);
    if (sources.scene == scene)
        for (const int p : {sources.now, sources.next})
            if (p >= 0)
                setPattern(main, kitOf(scene), keys, track, scene, p);
}

void DrumMachine::setVoices(const Sequencer& main, const drums::Kit& kit, int track, int scene) noexcept
{
    auto& set = voices_[static_cast<std::size_t>(scene)];
    if (set.set && set.generators == main.generatorChanges() && set.kit == kit)
        return;
    const auto& spec = main.generative(scene, track);
    const bool same = set.set && set.kit == kit && set.track == spec; // another track's generator changed
    set = {main.generatorChanges(), true, kit, spec};
    if (same)
        return;
    const bool plays = spec.enabled && spec.drums && kit.on;
    for (int d = 0; d < drums::kDrums; ++d)
    {
        auto voice = drums::voiceOf(spec, kit, d);
        voice.enabled = voice.enabled && plays;
        seq_.setGenerative(scene, d, voice);
        seq_.setGenerative(scene, drums::kDrums + d, drums::playerOf(d)); // MY PARTS: the other tracks (write())
    }
}

void DrumMachine::setPattern(const Sequencer& main, const drums::Kit& kit, const StepKeySource& keys, int track,
                             int scene, int index) noexcept
{
    Slot* place = nullptr;
    for (auto& slot : slots_)
        if (slot.from.scene == scene && slot.from.pattern == index)
            place = &slot;
    const bool mine = place != nullptr;
    for (auto& slot : slots_)
        if (place == nullptr && ! slot.used)
            place = &slot;
    if (place == nullptr)
        return; // (three are enough: Slot)
    place->used = true;
    seq_.setMidiFxOff(scene, index, main.midiFxOff(scene, index, track) ? kAllTracks : 0u);
    const Seen seen{main.installs(), main.generatorChanges(), kit};
    if (mine && place->seen == seen &&
        (place->from.mode == Alone || place->from.unlocked == keys(scene, track, nullptr)))
        return; // as in the last block
    place->seen = seen;

    const auto* data = main.installed(scene, index);
    const auto& spec = main.generative(scene, track);
    const auto mode = modeOf(spec);
    Source from{scene, index, track, data, main.installedAt(scene, index), mode, {}, {}, {}};
    if (mode == Around)
        from.kit = kit;
    if (mode != Alone)
        from.unlocked = keys(scene, track, nullptr);
    for (int i = 0; data != nullptr && i < kTracks; ++i)
    {
        const auto& g = main.generative(scene, i);
        const auto bit = 1u << i;
        const bool written = ! g.enabled || (data->steps.printed & bit) != 0 || (g.plays() && g.mine && g.route != 1);
        const auto role = model::kit::drum(model::kit::checked(g.role > model::kit::Auto ? g.role : g.sampleRole));
        if (i != track && written && role > model::kit::Auto && (data->steps.loose & bit) == 0)
            from.players[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(role - model::kit::Kick + 1);
    }
    if (mine && place->from == from)
        return;
    if (! mine || data == nullptr)
        clearSlot(*place);
    if (data == nullptr)
        return;
    place->from = from;
    if (write(*place, keys) || ! mine)
        seq_.install(scene, index, &place->pattern);
}

// The track's pattern with a track for each drum, and beside each drum one for whoever else plays it: a written note of
// a drum that is switched off, or another track. The kit leaves room for those (arrangeKit, a roll's neighbours).
// Only what differs is written, so an edit of steps the kit does not play disturbs nothing it has worked out.
bool DrumMachine::write(Slot& slot, const StepKeySource& keys) noexcept
{
    const auto& from = slot.from;
    const int track = from.track;
    const auto t = static_cast<std::size_t>(track);
    const auto& real = *from.data;
    auto& p = slot.pattern;
    const auto allOf = [track](unsigned mask)
    { return static_cast<std::uint16_t>(mask >> track & 1u ? kAllTracks : 0u); };
    bool changed = false;
    const auto put = [&changed](auto& mine, const auto& now)
    {
        if (mine == now)
            return;
        mine = now;
        changed = true;
    };
    put(p.length, real.length);
    put(p.reset, real.reset);
    put(p.ownGridMask, allOf(real.ownGridMask));
    put(p.frozenGenerators, allOf(real.frozenGenerators)); // a printed kit is in the track's steps
    put(p.frozenStepLfos, allOf(real.frozenStepLfos));
    const auto& grid = real.grids[t];
    put(p.directedTracks, allOf(real.directedTracks));
    if (p.grids[0] != grid)
    {
        p.grids.fill(grid);
        changed = true;
    }

    const bool printed = p.frozenGenerators != 0;
    const unsigned own = from.mode != Alone && ! printed ? 1u << track : 0u;
    unsigned others = 0, beside = 0; // `beside`: those that step with this one
    for (std::size_t i = 0; ! printed && i < from.players.size(); ++i)
        others |= from.players[i] != 0 ? 1u << i : 0u;
    if (p.ownGridMask == 0)
        beside = others & ~unsigned{real.ownGridMask};

    const auto strikes = [](const StepCell& c)
    { return c.velocity != 0 && c.kind != notes::NoteKind::LockOnly && ! c.zeroVelocity(); };
    const auto steps = static_cast<std::size_t>(std::min<int>(real.length, base::kStepsPerPattern));
    std::array<base::StepMask, kTracks> strokes{}; // of this track's notes, by the player here
    constexpr unsigned kOther = 1u << (drums::kDrums + model::kit::Perc - model::kit::Kick); // a note of no drum
    unsigned withSteps = 0, withOffsets = 0;
    for (std::size_t s = 0; s < p.cells.size(); ++s)
    {
        const unsigned written = s < steps ? real.stepTracks[s] & (own | beside) : 0u;
        if (written == 0 && p.stepTracks[s] == 0)
            continue;
        unsigned taken = 0;
        const auto strike = [&](unsigned players, StepCell cell)
        {
            players &= ~taken;
            taken |= players;
            withOffsets |= cell.offset48 != 0 ? players : 0u;
            cell.lockIndex = kNoLockIndex; // the engine's sequencer plays the written notes, with their locks
            for (unsigned left = players; left != 0; left &= left - 1)
                put(p.cells[s][static_cast<std::size_t>(std::countr_zero(left))], cell);
        };
        if (auto cell = real.cells[s][t]; (written & own) != 0 && strikes(cell))
            if (const auto plays = keys(from.scene, track, real.lockOf(cell), cell.velocity);
                plays.any()) // else VELOCITY is locked to OFF
            {
                // GATE: the drums are as loud as the step they stand on.
                cell.velocity = static_cast<std::uint8_t>(std::clamp(plays.velocity, 1, 127));
                if (from.mode == Gated)
                    cell.retrigCount = 0; // it opens the kit, and its own RETRIG has no note to repeat
                unsigned hits = kAllDrums;
                if (from.mode == Around)
                {
                    hits = 0;
                    for (const int key : plays.keys)
                        if (const int d = from.kit.drumOf(key); key >= 0)
                            hits |= d < 0 ? kOther : 1u << (from.kit.plays(d) ? d : drums::kDrums + d);
                }
                for (unsigned left = hits; left != 0; left &= left - 1)
                    strokes[static_cast<std::size_t>(std::countr_zero(left))].set(s);
                strike(hits, cell);
            }
        for (unsigned left = written & beside; left != 0; left &= left - 1)
        {
            const auto i = static_cast<std::size_t>(std::countr_zero(left));
            if (const auto& cell = real.cells[s][i]; strikes(cell))
                strike(1u << (drums::kDrums + from.players[i] - 1), cell);
        }
        for (unsigned left = p.stepTracks[s] & ~taken; left != 0; left &= left - 1)
            p.cells[s][static_cast<std::size_t>(std::countr_zero(left))] = {};
        put(p.stepTracks[s], static_cast<std::uint16_t>(taken));
        withSteps |= taken;
    }
    KitSteps bar{};
    const bool straight = grid.step == model::musictime::kQuartersPerStep;
    for (std::size_t i = 0; own != 0 && i < strokes.size(); ++i)
        if (strokes[i].any())
            bar.fold(static_cast<int>(i), grid.cycleSteps(), straight,
                     [&](int k) { return strokes[i].test(static_cast<std::size_t>(grid.stepAtPoint(k))); });
        else if (! straight || ! KitSteps::inBars(grid.cycleSteps()))
            bar.loose = static_cast<std::uint16_t>(bar.loose | 1u << i);
    for (unsigned left = others; left != 0; left &= left - 1)
    {
        const auto i = static_cast<std::size_t>(std::countr_zero(left));
        const auto to = static_cast<std::size_t>(drums::kDrums + from.players[i] - 1);
        bar.any[to] |= real.steps.any[i];
        bar.every[to] |= real.steps.every[i];
    }
    put(p.steps, bar);
    put(p.tracksWithSteps, static_cast<std::uint16_t>(withSteps));
    put(p.stepOffsetTracks, static_cast<std::uint16_t>(withOffsets));
    return changed;
}

void DrumMachine::collect(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& scratch,
                          const notes::NoteRouter& ids) noexcept
{
    using notes::NoteKind;
    const bool switches = timing.boundary.has;
    scratch.countNoteIdsFrom(ids.lastNoteId());
    // The ends that found no room go first. They take their places in the lent router, so what is left of it is all
    // this block can add, and `waiting_` holds as much.
    for (std::size_t i = 0; i < numWaiting_; ++i)
        static_cast<void>(scratch.push(waiting_[i]));
    numWaiting_ = 0;
    seq_.collect(ctx, timing, scratch);
    rolls_.process(ctx, timing, scratch);
    const auto events = scratch.pendingEvents();
    const auto keep = [this](const notes::NoteEvent& e)
    {
        if (numWaiting_ < waiting_.size())
            waiting_[numWaiting_++] = e;
    };
    // The ends of notes first: a full router loses new notes instead.
    for (const auto& e : events)
        if (e.kind == NoteKind::Off)
            keep(e);
    for (const auto& e : events)
    {
        if ((e.kind != NoteKind::On && e.kind != NoteKind::Half) || e.track >= drums::kDrums ||
            e.restNotes == notes::kEveryNote)
            continue;
        const auto note = playing_[switches && e.frame < timing.boundary.frame ? 0 : 1].notes[e.track];
        if (note < 0)
            continue;
        auto stroke = e;
        stroke.absoluteNote = note;
        stroke.memberVelocity = std::max<std::uint8_t>(e.velocity, 1);
        stroke.ratchet = 1; // its roll is placed
        stroke.ratchetSpeed = stroke.rollShape = 0;
        keep(stroke);
    }
    scratch.takePending([](const notes::NoteEvent&) { return true; });
    asleep_ = ! ctx.playing && ! ctx.stoppedThisBlock && ! sounding();
}

void DrumMachine::sendEnds(int track, notes::NoteRouter& out) noexcept
{
    std::size_t kept = 0;
    for (std::size_t i = 0; i < numWaiting_; ++i)
    {
        auto& e = waiting_[i];
        e.track = static_cast<std::uint8_t>(track);
        if (e.kind == notes::NoteKind::Off && out.push(e))
            continue;
        if (e.kind == notes::NoteKind::Off)
            e.frame = 0; // no room: it waits for the next block
        waiting_[kept++] = e;
    }
    numWaiting_ = kept;
}

bool DrumMachine::send(int track, notes::NoteRouter& out) noexcept
{
    if (numWaiting_ == 0)
        return false;
    const bool heard = out.stepAudible(track, nullptr);
    // A plug-in that adds TRANSPOSE itself adds it to these too, and the kit's notes are what sounds.
    const int added = (out.ownTranspose() >> track & 1u) != 0 ? out.settings(out.scene(), track).transpose : 0;
    bool sent = false;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < numWaiting_; ++i)
    {
        auto& e = waiting_[i];
        if (e.kind == notes::NoteKind::Off)
        {
            waiting_[kept++] = e;
            continue;
        }
        if (e.source == notes::NoteSource::Retrigger && ! heard)
            continue; // STOP STEPS: the router rests a step, and its roll with it
        e.track = static_cast<std::uint8_t>(track);
        e.absoluteNote =
            static_cast<std::int8_t>(std::clamp(e.absoluteNote - added, 0, 127)); // lint-ok: MIDI key range
        sent = out.push(e) || sent;
    }
    numWaiting_ = kept;
    return sent;
}

// ---- the tracks ----

DrumMachines::~DrumMachines()
{
    for (auto& p : players_)
        delete p.load(std::memory_order_acquire); // rt-ok: engine stopped
}

void DrumMachines::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate;
    playing_ = running_ = 0;
    for (auto& p : players_)
        if (auto* player = p.load(std::memory_order_acquire))
            player->prepare(sampleRate);
}

void DrumMachines::make(int track)
{
    auto& place = players_[static_cast<std::size_t>(track & (kTracks - 1))];
    if (place.load(std::memory_order_acquire) != nullptr)
        return;
    if (! scratch_)
        scratch_ = std::make_unique<notes::NoteRouter>();     // rt-ok: message thread
    auto player = std::make_unique<DrumMachine>(sampleRate_); // rt-ok: message thread
    DrumMachine* none = nullptr;
    if (place.compare_exchange_strong(none, player.get(), std::memory_order_acq_rel))
        static_cast<void>(player.release());
}

bool DrumMachines::begin(const Sequencer& main, const PerfStage& rolls, const BlockBuffers::Timing& timing,
                         bool playing) noexcept
{
    playing_ = main.drumMachines(timing.scene);
    if ((playing_ | running_) == 0)
        return false;
    numKept_ = 0;
    unsigned running = 0;
    for (unsigned left = playing_ | running_; left != 0; left &= left - 1)
    {
        const int t = std::countr_zero(left);
        const auto bit = 1u << t;
        auto* player = players_[static_cast<std::size_t>(t)].load(std::memory_order_acquire);
        const bool ran = (running_ & bit) != 0;
        // A switch in this block still plays the kit it leaves up to there.
        if (player == nullptr || ((playing_ & bit) == 0 && ! timing.boundary.has && ! player->sounding()))
            continue;
        if (playing || ! ran || ! player->asleep())
            player->begin(main, rolls, kits_, keys_, t, timing, ! ran);
        running |= bit;
    }
    running_ = static_cast<std::uint16_t>(running);
    return running != 0;
}

void DrumMachines::collect(const BlockContext& ctx, const BlockBuffers::Timing& timing,
                           notes::NoteRouter& router) noexcept
{
    for (unsigned left = running_; left != 0; left &= left - 1)
    {
        auto& player = *players_[static_cast<std::size_t>(std::countr_zero(left))].load(std::memory_order_acquire);
        if (player.asleep())
            continue;
        player.collect(ctx, timing, *scratch_, router);
        router.countNoteIdsFrom(scratch_->lastNoteId());
    }
}

void DrumMachines::sendEnds(notes::NoteRouter& router) noexcept
{
    for (unsigned left = running_; left != 0; left &= left - 1)
    {
        const int t = std::countr_zero(left);
        players_[static_cast<std::size_t>(t)].load(std::memory_order_acquire)->sendEnds(t, router);
    }
}

bool DrumMachines::send(notes::NoteRouter& router) noexcept
{
    bool sent = false;
    for (unsigned left = running_; left != 0; left &= left - 1)
    {
        const int t = std::countr_zero(left);
        sent = players_[static_cast<std::size_t>(t)].load(std::memory_order_acquire)->send(t, router) || sent;
    }
    return sent;
}

bool DrumMachines::keep(notes::NoteEvent& e, int scene,
                        const std::array<std::int8_t, base::kMidiNotesPerStep>& keys) noexcept
{
    const auto now = keysOf(scene, e.track, e.locks);
    if (std::equal(keys.begin(), keys.end(), now.begin()))
        return true;
    if (numKept_ == kept_.size())
        return false;
    auto& notes = kept_[numKept_];
    notes.set = {};
    notes.set.values = notes.values.data();
    int root = -1;
    std::size_t n = 0;
    const auto lock = [&](int value) // NOTE is a note, NOTE2–8 lie from it, 0 = OFF
    {
        const auto slot = static_cast<std::size_t>(model::kNoteSlots[n++]);
        notes.values[slot] = static_cast<float>(value);
        notes.set.set(static_cast<int>(slot));
    };
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (keys[i] >= 0 && (e.restNotes >> i & 1) == 0)
        {
            lock(root < 0 ? keys[i] : keys[i] - root);
            root = root < 0 ? keys[i] : root;
        }
    if (root < 0)
        return false;
    while (n < keys.size())
        lock(0);
    e.locks = &notes.set;
    e.restNotes = 0;
    ++numKept_;
    return true;
}

std::uint8_t DrumMachines::resting(int scene, int track, GenClock clock, const notes::LockSet* locks) const noexcept
{
    const auto* player = players_[static_cast<std::size_t>(track)].load(std::memory_order_acquire);
    if (player == nullptr || (running_ >> track & 1u) == 0)
        return 0;
    const auto& kit = this->kit(scene, track);
    unsigned rests = 0;
    bool plays = false;
    int i = 0;
    for (const int key : keysOf(scene, track, locks))
    {
        const int d = kit.drumOf(key);
        const bool drops = d >= 0 && kit.plays(d) && ! player->sequencer().keepsWritten(scene, d, clock);
        rests |= drops ? 1u << i : 0u;
        plays = plays || (key >= 0 && ! drops);
        ++i;
    }
    return plays || rests == 0 ? static_cast<std::uint8_t>(rests) : notes::kEveryNote;
}

void DrumMachines::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    a &= kTracks - 1;
    b &= kTracks - 1;
    if (a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    auto& kits = kits_[static_cast<std::size_t>(scene & (kScenes - 1))];
    std::swap(kits[i], kits[j]);
    for (unsigned left = running_; left != 0; left &= left - 1) // as Sequencer::exchangeTracks does
        players_[static_cast<std::size_t>(std::countr_zero(left))].load(std::memory_order_acquire)->endGestures();
    // What sounds moves with its track. Both have a player when either plays a kit in the scene (Engine.h).
    auto *first = players_[i].load(std::memory_order_acquire), *second = players_[j].load(std::memory_order_acquire);
    if (! live || first == nullptr || second == nullptr)
        return;
    players_[i].store(second, std::memory_order_release);
    players_[j].store(first, std::memory_order_release);
    playing_ = exchangeBits(playing_, a, b);
    running_ = exchangeBits(running_, a, b);
}

void DrumMachines::addTo(std::array<std::uint16_t, kTracks>& played,
                         std::array<std::uint16_t, kTracks>& rolls) const noexcept
{
    for (unsigned left = running_ & playing_; left != 0; left &= left - 1)
    {
        const auto t = static_cast<std::size_t>(std::countr_zero(left));
        const auto* bar = players_[t].load(std::memory_order_acquire)->sequencer().lastGenBar();
        for (std::size_t d = 0; bar != nullptr && d < static_cast<std::size_t>(drums::kDrums); ++d)
        {
            played[t] |= bar->played[d];
            rolls[t] |= bar->rolls[d];
        }
    }
}

void DrumMachines::perform(Sequencer& main, int key, int value) noexcept
{
    constexpr int kFill = 2; // GenPerformance::control
    // These two take turns between on and off: a kit that missed one still ends up where `main` is.
    const auto on = [key](const Sequencer& s) { return key == kFill ? s.filled() : s.caught(); };
    main.perform(key, value);
    for (unsigned left = running_ & playing_; left != 0; left &= left - 1)
    {
        auto& kit = *players_[static_cast<std::size_t>(std::countr_zero(left))].load(std::memory_order_acquire);
        if (key < kFill || on(kit.sequencer()) != on(main))
            kit.perform(key, value);
        if (key > kFill && main.caught() && ! kit.sequencer().caught())
            kit.catchBar(main); // it came in during that bar: what it played of it
    }
}
} // namespace engine::seq
