#include "engine/seq/Sequencer.h"
#include "engine/notes/PluginNotes.h"

#include "base/IntMath.h"
#include "base/NearMath.h"
#include "engine/ExchangeBits.h"
#include "engine/mod/AmpEnvelopeParams.h"
#include "engine/mod/LfoStage.h"
#include "engine/seq/DrumMachine.h"
#include "engine/seq/KitWindow.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "model/StepCondition.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>
#include <utility>

namespace engine::seq
{
namespace
{
// Membership tolerance in PPQ: constant, so consecutive blocks ([p0 − e, p1 − e)) still tile the timeline exactly.
// It moves an event that lies within 2·10⁻⁵ frames below a block start (accumulated PPQ rounding) into that block.
constexpr double kEpsPpq = 1e-9;
constexpr int kMaxGridPerSegment = 16; // lint-ok: ≥ (block + early + late window) / step at any tempo up to 999 BPM
constexpr float kMinGateSteps = 0.25f; // a track's LENGTH
constexpr float kMinLockSteps = static_cast<float>(model::kShortestNote); // a step's: as short as it was played

// Asked every block while a pattern plays. Each is the plain expression's value without the library call it was on
// the unit (a floor, a 64-bit division, a remainder): base/NearMath.h, base/IntMath.h.
int floorDiv(double x) noexcept { return static_cast<int>(base::floorExact(x)); } // (int) std::floor(x)
// a >= 0 ? a / b : −((−a + b − 1) / b)
long long floorDiv(long long a, long long b) noexcept { return base::floorDivNear(a, b); }
int wrapStep(int n, int len) noexcept // n % len, moved into 0 … len − 1
{
    return static_cast<int>(base::wrapNear(n, len));
}
bool laterOff(const auto& a, const auto& b) noexcept { return a.at > b.at; } // min-heap on the frame
constexpr int kAlways = 100; // seq.probability: every step plays

// SplitMix64's finaliser: a stateless 64-bit mix, so a roll depends only on what it is given.
std::uint64_t mix64(std::uint64_t z) noexcept
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
} // namespace

Sequencer::Sequencer() noexcept
{
    for (auto& scene : prob_)
        scene.fill(kAlways);
}

bool Sequencer::chanceWins(std::uint64_t seed, std::uint64_t starts, long long grid, int track, int percent) noexcept
{
    if (percent >= kAlways)
        return true;
    if (percent <= 0)
        return false;
    const auto key = static_cast<std::uint64_t>(grid) * kTracks + static_cast<std::uint64_t>(track & kTrackMask);
    const std::uint64_t h = mix64(seed ^ mix64(starts ^ mix64(key)));
    return ((h >> 32) * kAlways >> 32) < static_cast<std::uint64_t>(percent); // a uniform 0–99 below the chance
}

void Sequencer::setTrackCondition(int scene, int track, int value) noexcept
{
    condition_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        static_cast<std::uint8_t>(model::condition::checked(value));
}

bool Sequencer::conditionMet(const Where& w, int track, const notes::LockSet* locks, double gridPpq) const noexcept
{
    int value = condition_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(track)];
    float locked = 0;
    if (locks != nullptr && locks->values != nullptr && locks->get(static_cast<int>(model::LockSlot::Condition), locked))
        value = model::condition::fromLock(static_cast<double>(locked));
    if (value == model::condition::kAlways)
        return true;
    // Both grids count the playing pattern's passes. An early first step belongs to the next pass,
    // and a late last step belongs to the previous one, including at a split inside a block.
    const auto* pattern = installed(w.scene, w.pattern);
    const double length = std::max<int>(1, pattern->length) * kStepPpq;
    const int passes = pattern->grids[static_cast<std::size_t>(track)].conditionPasses;
    const auto pass = w.pass * passes + floorDiv((gridPpq - w.start + kEpsPpq) * passes / length);
    return model::condition::plays(value, pass);
}

bool Sequencer::stepWins(int scene, int track, const PatternData& pattern, const notes::LockSet* locks,
                         double gridPpq, double gridUnit) const noexcept
{
    float locked = 0.0f;
    int chance = prob_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    if (locks != nullptr && locks->values != nullptr && locks->get(static_cast<int>(model::LockSlot::Probability), locked))
        chance = locked == locked ? base::lroundExact(std::clamp(locked, 0.0f, static_cast<float>(kAlways))) : kAlways;
    if (stepLfos_ != nullptr && (pattern.frozenStepLfos & (1u << track)) == 0)
        chance = stepLfos_->stepChance(scene, lfoTrack(track), chance, starting_ ? cur_.runStart : p0_, gridPpq, ppf_,
                                       starting_);
    return chance >= kAlways ||
           (chance > 0 && chanceWins(seed_, starts_, std::llround(gridPpq / gridUnit), track, chance));
}

void Sequencer::setTrackProbability(int scene, int track, int percent) noexcept
{
    prob_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        static_cast<std::uint8_t>(std::clamp(percent, 0, kAlways));
}

void Sequencer::setGenerative(int scene, int track, const GenSpec& spec) noexcept
{
    GenSpec g = spec;
    g.role = model::kit::checked(g.role);
    g.sampleRole = model::kit::checked(g.sampleRole);
    g.hits = std::min<std::uint8_t>(g.hits, 32);
    g.length = std::min<std::uint8_t>(g.length, 32);
    g.rotate = std::min<std::uint8_t>(g.rotate, 31);
    g.part = std::min<std::uint8_t>(g.part, 3);
    g.woggle = std::min<std::uint8_t>(g.woggle, 100);
    g.rate = g.rate < kGenRates ? g.rate : static_cast<std::uint8_t>(kGenRates - 1);
    g.smooth = std::min<std::uint8_t>(g.smooth, 100);
    g.disturb = std::min<std::uint8_t>(g.disturb, 100);
    g.burst = std::min<std::uint8_t>(g.burst, 100);
    g.roll = std::min<std::uint8_t>(g.roll, 100);
    g.route = std::min<std::uint8_t>(g.route, 2);
    g.seed = std::min<std::uint8_t>(g.seed, 16);
    g.cell = std::min<std::uint8_t>(g.cell, static_cast<std::uint8_t>(model::kGenCells - 1));
    g.dest = static_cast<std::uint8_t>(g.dest & (kGenToHits | kGenToRotate | kGenToVel));
    g.input = std::min<std::uint8_t>(g.input, 1);
    g.drift = std::min<std::uint8_t>(g.drift, 100);
    g.amount = std::min<std::uint8_t>(g.amount, 100);
    g.feel = std::min<std::uint8_t>(g.feel, 100);
    g.style = std::min<std::uint8_t>(g.style, static_cast<std::uint8_t>(model::kGenStyles.size() - 1));
    g.beat = std::min<std::uint8_t>(g.beat, model::kGenBeatPicks - 1);
    g.nextBeat = std::min<std::uint8_t>(g.nextBeat, model::kGenBeatPicks - 1);
    g.morph = std::min<std::uint8_t>(g.morph, 100);
    g.travel = std::min<std::uint8_t>(g.travel, static_cast<std::uint8_t>(model::kGenTravels.size() - 1));
    g.clock = std::min<std::uint8_t>(g.clock, 1);
    g.fitNotes();
    g.freeRate = std::min<std::uint8_t>(g.freeRate, static_cast<std::uint8_t>(model::kGenFreeHz.size() - 1));
    g.freeSteps = freePeriod(g.freeRate, genBpm_);
    g.retimePocket(genBpm_);
    const auto s = static_cast<std::size_t>(scene & kSceneMask);
    const int t = track & kTrackMask;
    auto& previous = gen_[s][static_cast<std::size_t>(t)];
    const bool arrange = previous.role != g.role || previous.kitCell != g.kitCell || restyled(previous, g);
    if (std::ranges::any_of(kits_, [&](const auto& kit) { return kit.arrangement == arrangement_; }) &&
        ! arrangesAlike(previous, g))
        ++arrangement_;
    // The kit gives nothing to a voice without a role, and the flags below read what it gives before it is worked out.
    g.kit = g.role > model::kit::Auto ? previous.kit : KitPart{};
    previous = g;
    performance_.dirty = true;
    ++kitRevision_;
    // A KIT STYLE or BEAT for the whole kit arrives as a message per track: work the kit out once, when it next plays.
    if (arrange)
        unarranged_ |= 1u << s;
    const auto bit = static_cast<std::uint16_t>(1u << t);
    const auto other = static_cast<std::uint16_t>(~bit);
    if (g.readsSteps())
        genMine_[s] |= bit;
    else
        genMine_[s] &= other;
    if (g.plays())
        genEnabled_[s] |= bit;
    else
        genEnabled_[s] &= other;
    if (g.plays() && previous.reacts() && g.route != 1)
        kitVoices_[s] |= bit;
    else
        kitVoices_[s] &= other;
    // GATE only opens stored steps, so an empty pattern stays quiet. PLAY and ADD can sound on their own.
    if (g.plays() && g.route != 1)
        genVoice_[s] = static_cast<std::uint16_t>(genVoice_[s] | bit);
    else
        genVoice_[s] = static_cast<std::uint16_t>(genVoice_[s] & other);
    const bool machine = g.enabled && g.drums;
    genDrums_[s] = static_cast<std::uint16_t>(machine ? genDrums_[s] | bit : genDrums_[s] & other);
    genRests_[s] =
        static_cast<std::uint16_t>(machine && ! g.playsWritten() ? genRests_[s] | bit : genRests_[s] & other);
    // DRIFT and GROOVE time notes off the grid, like an OFF SET: the step loop looks around the block for them and
    // decides such a track's points before it places them (Sequencer.h GenStep), so a knob turned meanwhile neither
    // drops a note nor plays it twice.
    if (timesOffGrid(g))
        genOffGrid_[s] = static_cast<std::uint16_t>(genOffGrid_[s] | bit);
    else
        genOffGrid_[s] = static_cast<std::uint16_t>(genOffGrid_[s] & other);
}

// MY PARTS: the kit as it plays around the steps of this segment's pattern. Two are kept, for the pattern that plays
// and the one that follows it, and worked out again only when the generators or those steps change.
void Sequencer::arrangeAround(const Where& w, const PatternData& pattern) noexcept
{
    if (const Surroundings now{&pattern, w.scene, w.pattern, rowRevision_, kitRevision_}; now == around_)
        return;
    else
        around_ = now;
    const auto s = static_cast<std::size_t>(w.scene);
    const int before = std::exchange(arranged_, -1);
    if ((genMine_[s] & ~pattern.frozenGenerators) == 0)
    {
        if (unarranged_ >> s & 1u)
            arrangeKit(gen_[s]);
        unarranged_ &= ~(1u << s);
        performance_.dirty = performance_.dirty || before >= 0;
        return;
    }
    KitSteps steps = pattern.steps;
    for (unsigned mask = srcScene_ == w.scene && srcPattern_ == w.pattern ? srcMask_ : 0; mask; mask &= mask - 1)
    {
        const auto t = static_cast<std::size_t>(std::countr_zero(mask));
        if (const auto* source = installed(w.scene, src_[t] - 1))
            steps.take(source->steps, t);
    }
    for (int i = 0; i < static_cast<int>(kits_.size()); ++i)
    {
        auto& kit = kits_[static_cast<std::size_t>(i)];
        if (kit.scene == w.scene && kit.arrangement == arrangement_ && kit.steps == steps)
        {
            const bool turned = std::exchange(kit.revision, kitRevision_) != kitRevision_;
            for (std::size_t t = 0; turned && t < kit.tracks.size(); ++t) // a knob that leaves the arrangement alone
            {
                const auto part = kit.tracks[t].kit;
                kit.tracks[t] = gen_[s][t];
                kit.tracks[t].kit = part;
            }
            arranged_ = lastKit_ = i;
            performance_.dirty = performance_.dirty || turned || before != i;
            return;
        }
    }
    arranged_ = lastKit_ = 1 - lastKit_;
    auto& kit = kits_[static_cast<std::size_t>(arranged_)];
    kit = {gen_[s], steps, kitRevision_, arrangement_, w.scene};
    arrangeKit(kit.tracks, steps);
    performance_.dirty = true;
}

// DRUM MACHINE: whether the drum lets a written step at the point sound: it kept it, or has not decided.
bool Sequencer::keepsWritten(int scene, int track, GenClock clock) const noexcept
{
    const auto t = static_cast<std::size_t>(track & kTrackMask);
    const auto& kept = genSteps_[t];
    const auto is = [&](const GenStep& m)
    { return m.epoch == genEpoch_ && m.phase >= 0 && m.clock.tick == clock.tick; };
    const auto& own = kept[static_cast<std::size_t>(clock.index() & (kGenSteps - 1))];
    const auto* m = is(own) ? &own : nullptr;
    for (auto it = kept.begin(); m == nullptr && it != kept.end(); ++it)
        if (is(*it))
            m = &*it;
    return m == nullptr || m->decision.kept || playingGenerators(scene)[t].route == 2;
}

// DRUM MACHINE: which notes of a step are not played here (NoteEvent::restNotes). On the kit's track, those whose drum
// drops the step. In the kit's own sequencer, all of a written step's: the engine's plays them, with their locks.
std::uint8_t Sequencer::restingNotes(int scene, int track, const GenSpec& spec, const GenDecision* d, bool stored,
                                     GenClock clock, const notes::LockSet* locks) const noexcept
{
    if (! stored)
        return 0;
    if (lfoTrack_ >= 0)
        return d == nullptr || d->kept || spec.route == 2 ? notes::kEveryNote : std::uint8_t{0};
    return drumMachines_ != nullptr && spec.drums && d != nullptr ? drumMachines_->resting(scene, track, clock, locks)
                                                                  : std::uint8_t{0};
}

void Sequencer::rememberHit(const Where& w, const GenSpec& spec, double at, const notes::NoteEvent& e, int step,
                            float gate, const GenNotes* sung) noexcept
{
    if (sung != nullptr && sung->count > 0)
        return performance_.remember(at - w.runStart, e, step, gate, sung->keys, sung->count);
    if (drumMachines_ == nullptr || ! spec.drums)
        return performance_.remember(at - w.runStart, e, step, gate);
    const auto keys = drumMachines_->keysOf(w.scene, e.track, e.locks);
    std::array<std::int8_t, base::kMidiNotesPerStep> kept{};
    std::transform(keys.begin(), keys.end(), kept.begin(), [](int key) { return static_cast<std::int8_t>(key); });
    performance_.remember(at - w.runStart, e, step, gate, kept, GenPerformance::kDrums);
}

// Where a track keeps the point. A loop that starts again within a step of its last one has two points on the same index,
// and each has to remember on its own that it sounded.
Sequencer::GenStep& Sequencer::keptStep(std::size_t track, GenClock clock) noexcept
{
    auto& kept = genSteps_[track];
    const auto away = [&](const GenStep& m) {
        return m.epoch == genEpoch_ && m.phase >= 0 ? std::abs(m.clock.tick - clock.tick)
                                                    : std::numeric_limits<long long>::max();
    };
    auto& own = kept[static_cast<std::size_t>(clock.index() & (kGenSteps - 1))];
    if (const auto d = away(own); d == 0 || d >= static_cast<long long>(clock.stride) * (kGenSteps / 2))
        return own;
    auto* place = &own;
    for (auto& m : kept)
    {
        if (away(m) == 0)
            return m;
        if (away(m) > away(*place))
            place = &m;
    }
    return *place;
}

Sequencer::GenStep& Sequencer::genStep(const GenSpec& spec, bool stored, int phase, int span, GenClock clock,
                                        int track) noexcept
{
    const auto t = static_cast<std::size_t>(track & kTrackMask);
    auto& m = keptStep(t, clock);
    const bool same = m.epoch == genEpoch_ && m.phase == phase && m.span == span && m.clock.tick == clock.tick &&
                      m.clock.stride == clock.stride && m.seed == seed_ && m.starts == starts_;
    auto& memory = kitMemory_[t];
    const auto version = memory.follow(spec, seed_, starts_, genRevision_);
    const auto decided = [&]
    {
        if (! stored && spec.linked())
        {
            if (memory.at(spec, phase, span, clock, seed_, starts_, &randomHalf_[t]).rests(spec))
                return GenDecision{}; // most steps of a kit
        }
        return decide(spec, stored, phase, span, clock, seed_, starts_, &randomHalf_[t], RollContext {.defer = true});
    };
    if (! same)
    {
        genPassed_ = static_cast<std::uint16_t>(genPassed_ | 1u << t);
        m = {clock, seed_, starts_, genEpoch_, version, phase, span, kNever, stored, false, false, decided()};
    }
    else if (! m.heard && (m.stored != stored || m.version != version))
    {
        // A knob moved before the point sounded: decide it again, as it now plays.
        m.version = version;
        m.stored = stored;
        m.decision = decided();
    }
    return m;
}

void Sequencer::retimeFree(double bpm) noexcept
{
    genBpm_ = bpm;
    performance_.dirty = true;
    ++kitRevision_;
    for (auto& scene : gen_)
        for (auto& g : scene)
        {
            if (freeClock(g))
                g.freeSteps = freePeriod(g.freeRate, bpm);
            if (g.pocket)
                g.retimePocket(bpm);
        }
}

const GenDecision& Sequencer::heardDecision(const GenStep& m, const GenSpec& spec, bool stored, int track,
                                            GenDecision& rest) const noexcept
{
    if (! m.decision.hit || ! spec.groove)
        return m.decision;
    const auto& h = heardSources_[static_cast<std::size_t>(track & kTrackMask)];
    if (h.epoch != genEpoch_ || ! h.has(m.clock.tick))
        return m.decision;
    auto& d = rest = m.decision;
    // The hit already sounded before the loop changed under it: only a programmed step ADD keeps.
    d.hit = false;
    d.bare = false;
    d.burst = d.ratchet = 0;
    d.rollSpeed = -1;
    d.rollShape = 0;
    d.play = stored && (spec.route == 2 || d.kept);
    if (! d.play)
        d.drift = 0;
    return d;
}

void Sequencer::markAhead(GenStep& m, const GenDecision& d, int track, double at) noexcept
{
    m.due = at;
    if (m.heard || d.drift == 0)
        return;
    m.off = true;
    genAhead_ = static_cast<std::uint16_t>(genAhead_ | 1u << (track & kTrackMask));
}

unsigned Sequencer::genPending() noexcept
{
    for (unsigned bits = genAhead_ & std::exchange(genPassed_, 0); bits != 0; bits &= bits - 1)
    {
        const int t = std::countr_zero(bits);
        bool pending = false;
        for (const auto& m : genSteps_[static_cast<std::size_t>(t)])
            pending = pending || (m.epoch == genEpoch_ && m.phase >= 0 && m.off && ! m.heard);
        if (! pending)
            genAhead_ = static_cast<std::uint16_t>(genAhead_ & ~(1u << t));
    }
    return genAhead_;
}

void Sequencer::markHeard(GenStep& m, const GenSpec& spec, const GenDecision& d, int track) noexcept
{
    m.heard = true;
    genPassed_ = static_cast<std::uint16_t>(genPassed_ | 1u << (track & kTrackMask));
    if (! d.hit || ! d.play || ! spec.groove)
        return;
    auto& h = heardSources_[static_cast<std::size_t>(track & kTrackMask)];
    if (h.epoch != genEpoch_)
        h = {.epoch = genEpoch_};
    h.latest = h.count == 0 ? m.clock.tick : std::max(h.latest, m.clock.tick);
    h.tick[h.next] = m.clock.tick;
    h.next = static_cast<std::uint8_t>((h.next + 1) % h.tick.size());
    h.count = static_cast<std::uint8_t>(std::min<std::size_t>(h.count + 1u, h.tick.size()));
}

// The cell's own hit sounds as a note: on an empty step, or (PLAY, ADD) a PARAM step dressed in its locks. A step MY
// PARTS keeps stays as it was written.
void Sequencer::dressStep(StepCell& cell, const GenSpec& spec, const GenDecision& d) noexcept
{
    if (d.bare || (d.hit && ! d.kept && spec.route != 1 && cell.kind == notes::NoteKind::LockOnly))
    {
        cell.kind = notes::NoteKind::On;
        cell.velocity = static_cast<std::uint8_t>(d.velocity);
        // PatternBuilder resolves the step's count lock and saved count. Only an unset count accepts rolls.
        if (cell.retrigCount == 0)
            cell.retrigCount = static_cast<std::uint8_t>(d.burst);
    }
}

// Between two steps: what one more track decides for the next step, and then where one more voice stands on the step
// after it. Both are remembered where the step loop and the kit look for them, and the same whenever they are worked
// out.
void Sequencer::workAhead(const Where& w, const PatternData& pattern, unsigned tracks) noexcept
{
    const int len = pattern.length > 0 ? pattern.length : 1;
    const bool deciding = (lull_.decide & tracks) != 0;
    auto& left = deciding ? lull_.decide : lull_.place;
    left &= deciding || kitVoices_[static_cast<std::size_t>(w.scene)] != 0 ? tracks : 0u;
    const int step = wrapStep(lull_.next, len);
    const auto stored = pattern.stepTracks[static_cast<std::size_t>(step)];
    if (deciding)
        left &= stored | pattern.clipTracks | genVoice_[static_cast<std::size_t>(w.scene)];
    if (left == 0)
        return;
    const int t = std::countr_zero(left);
    left &= left - 1;
    const auto i = static_cast<std::size_t>(t);
    const auto& spec = playingGenerators(w.scene)[i];
    if (! spec.plays())
        return;
    const auto clock = GenClock::at(w.start + lull_.next * kStepPpq - w.runStart);
    if (deciding)
        genStep(spec, (stored >> t & 1u) != 0, step, len, clock, t);
    else
    {
        auto& memory = kitMemory_[i];
        memory.follow(spec, seed_, starts_, genRevision_);
        if (! memory.idleAround(spec, step, len, clock, seed_, starts_, &randomHalf_[i]) &&
            memory.at(spec, step, len, clock, seed_, starts_, &randomHalf_[i]).hit)
            memory.rolls(spec, step, len, clock, seed_, starts_, &randomHalf_[i]);
        memory.at(spec, step + 1 == len ? 0 : step + 1, len, clock.advance(1), seed_, starts_, &randomHalf_[i]);
    }
}

// Only placement belongs in the lookahead memo. Decide the part and roll when
// the note is due, after its locks, condition and probability have been checked.
bool Sequencer::finishGenerated(const Where& w, const PatternData& pattern, const notes::NoteRouter& router,
                                const GenStep& point, GenDecision d, StepCell& cell, int track,
                                double gridPpq, bool swung) noexcept
{
    const auto t = static_cast<std::size_t>(track);
    const auto& spec = playingGenerators(w.scene)[t];
    if (spec.route == 1 || d.kept || cell.retrigCount || cell.zeroVelocity())
        return d.play;
    const auto& grid = pattern.grids[t];
    if (point.stored)
    {
        const auto& original = pattern.cells[static_cast<std::size_t>(grid.start + point.phase)][t];
        // PLAY can voice a PARAM step on a normal hit. A reply instead needs
        // an empty step or a previously written note, never a PARAM step.
        const bool param = original.kind == notes::NoteKind::LockOnly;
        if (d.option ? param : ! param)
            return d.play;
    }
    const int n = cellSteps(spec, point.span);
    const bool roll = d.hit && spec.rolls() && (n == 1 || point.phase % n);
    if ((! spec.reacts() && ! roll) || ! router.stepAudible(track, pattern.lockOf(cell)))
        return d.play;

    auto& cache = rollCache_;
    const auto scene = static_cast<std::size_t>(w.scene);
    const bool linked = kitVoices_[scene] != 0 || performance_.gesture == 3;
    // Direction changes where a peer plays. Only a linked kit may listen across different rates or spans.
    const bool byTime = linked || (pattern.directedTracks & (pattern.tracksWithSteps | genVoice_[scene])) != 0;
    if (cache.pattern != &pattern || cache.clock.tick != point.clock.tick ||
        cache.clock.stride != point.clock.stride || (! linked && (cache.phase != point.phase || cache.span != point.span)))
    {
        cache = {&pattern, point.clock, point.phase, point.span, {}};
        KitWindow window;
        const auto* playing = installed(w.scene, w.pattern);
        const unsigned sources = srcScene_ == w.scene && srcPattern_ == w.pattern ? srcMask_ : 0;
        unsigned candidates = linked ? playing->tracksWithSteps | genVoice_[scene] | sources
                                     : pattern.tracksWithSteps | genVoice_[scene];
        if (linked && !(sources & (1u << track)) && !(pattern.ownGridMask & (1u << track)))
        {
            window.mainPhase = point.phase;
            const auto phase = static_cast<std::size_t>(point.phase);
            const auto span = static_cast<std::size_t>(point.span);
            // Only the three relevant stored rows, plus independent grids
            // and tracks that can sound without a stored note.
            candidates &= genVoice_[scene] | sources | pattern.ownGridMask | pattern.stepTracks[phase] |
                          pattern.stepTracks[phase == 0 ? span - 1 : phase - 1] |
                          pattern.stepTracks[phase + 1 == span ? 0 : phase + 1];
        }
        const auto pass = GenClock::at(w.start - w.runStart).tick;
        const auto origin = GenClock::at(w.origin - w.runStart).tick;
        for (unsigned tracks = candidates; tracks; tracks &= tracks - 1)
        {
            const int other = std::countr_zero(tracks);
            const unsigned bit = 1u << other;
            const auto i = static_cast<std::size_t>(other);
            const bool fromSource = linked && (sources & bit);
            const auto* pat = fromSource ? installed(w.scene, src_[i] - 1) : linked ? playing : &pattern;
            if (! pat)
                continue;
            const auto& lane = pat->grids[i];
            if (! linked && (lane.length != grid.length || lane.step != grid.step))
                continue;
            const bool own = fromSource || (pat->ownGridMask & bit);
            const double unit = own ? kStepPpq / GenClock::kTicks : kStepPpq;
            const auto* playsAs = &playingGenerators(w.scene)[i];
            if (playsAs->tonal() || (playsAs->enabled && playsAs->drums && ! (pat->frozenGenerators & bit)))
                continue; // notes, or a kit of its own
            std::optional<GenSpec> frozen;
            if (playsAs->enabled && (pat->frozenGenerators & bit))
            {
                frozen = *playsAs;
                frozen->enabled = false;
                playsAs = &*frozen;
            }
            const auto& peer = *playsAs;
            // What the gates say of a step without locks of its own. It is the same at all three points.
            enum class Gate : std::uint8_t
            {
                Unknown,
                Shut,
                Open,
                Depends
            };
            auto plain = Gate::Unknown;
            const auto gate = [&]
            {
                if (! router.stepAudible(other, nullptr))
                    return Gate::Shut;
                const bool certain = condition_[scene][i] == model::condition::kAlways && prob_[scene][i] >= kAlways &&
                                     (stepLfos_ == nullptr || (pat->frozenStepLfos & bit) ||
                                      ! stepLfos_->movesSteps(w.scene, lfoTrack(other)));
                return certain ? Gate::Open : Gate::Depends;
            };
            const auto read = [&](int step, GenClock clock, KitStep& info) {
                const auto& c = pat->cells[static_cast<std::size_t>(step)][i];
                info.param = c.kind == notes::NoteKind::LockOnly;
                info.stored = c.velocity != 0 && ! info.param;
                info.manual = c.retrigCount != 0;
                if ((! info.stored && ! peer.enabled) || c.zeroVelocity())
                    return false;
                if (other == track && clock.tick == point.clock.tick)
                    return true; // the caller already checked mute, probability and condition
                const auto* locks = pat->lockOf(c);
                if (locks == nullptr)
                {
                    if (plain == Gate::Unknown)
                        plain = gate();
                    if (plain != Gate::Depends)
                        return plain == Gate::Open;
                }
                const double at = gridPpq + static_cast<double>(clock.tick - point.clock.tick) *
                                            (kStepPpq / GenClock::kTicks);
                return router.stepAudible(other, locks) && conditionMet(w, other, locks, at) &&
                       stepWins(w.scene, other, *pat, locks, at, unit);
            };
            if (byTime)
            {
                const auto base = ! own || playing->reset == model::PhaseReset::Pattern ? pass :
                                  fromSource ? GenClock::at(srcOrigin_[i] - w.runStart).tick : origin;
                if (fromSource)
                {
                    auto source = lane;
                    source.period = model::trackloop::resetQuarters(playing->reset, playing->length);
                    window.observe(other, peer, source, true, point.clock, base, seed_, starts_, read, &randomHalf_[i],
                                   &kitMemory_[i], genRevision_);
                }
                else
                    window.observe(other, peer, lane, own, point.clock, base, seed_, starts_, read, &randomHalf_[i],
                                   &kitMemory_[i], genRevision_);
            }
            else
                cache.row.observe(other, peer, point.phase, point.span, point.clock, seed_, starts_,
                    [&](int delta, bool& stored, bool& manual) {
                        KitStep info;
                        const bool plays = read(lane.stepOf(point.phase + delta), point.clock.advance(delta), info);
                        stored = info.stored;
                        manual = info.manual;
                        return plays;
                    }, &randomHalf_[i]);
        }
        if (byTime)
            cache.row = window.finish(playingGenerators(w.scene));
    }
    const auto swing = swung ? static_cast<int>(swing_ * model::musictime::kSwingPerStep / kStepPpq + 0.5) : 0;
    const auto parts = cache.row.forTrack(track, swing);
    const int level = d.velocity;
    applyKit(d, parts.action, point.stored);
    if (! d.play)
        return false;
    if (d.bare)
    {
        cell.kind = notes::NoteKind::On;
        cell.velocity = static_cast<std::uint8_t>(d.velocity);
    }
    if (roll)
    {
        // decide() works a roll out at the hit's own level, before another voice softens it.
        const int softened = std::exchange(d.velocity, parts.action == KitAction::Soften ? level : d.velocity);
        funkyRoll(d, spec, point.phase, point.span, point.clock, seed_, starts_, parts);
        d.velocity = softened;
        cell.retrigCount = static_cast<std::uint8_t>(d.burst);
        if (cell.retrigSpeed == 0 && d.rollSpeed >= 0)
        {
            cell.retrigSpeed = static_cast<std::uint8_t>(d.rollSpeed + 1);
            cell.setRollShape(d.rollShape);
        }
        if (d.rollVelocity && d.bare)
        {
            rollLevel(d, parts.action);
            cell.velocity = static_cast<std::uint8_t>(d.velocity);
        }
    }
    return true;
}

void Sequencer::clearSuppress() noexcept
{
    if (! suppressed_) // every stopped block asks
        return;
    suppressed_ = false;
    suppress_.fill(0);
    suppressNext_.fill(0);
    supBase_ = 0;
    for (auto& waiting : ownSuppress_)
        waiting.used = 0; // an unused time is never read before its slot is filled again
    ownFirst_ = 0;
}

void Sequencer::advancePass(long long pass) noexcept
{
    if (pass == supBase_)
        return;
    suppressed_ = true;
    if (pass == supBase_ + 1)
        suppress_ = suppressNext_;
    else
        suppress_.fill(0);
    suppressNext_.fill(0);
    supBase_ = pass;
}

void Sequencer::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    zeroFadeFrames_ = std::max(1, static_cast<int>(std::lround(sampleRate_ * static_cast<double>(mod::kStockZeroLockFadeMs) * 0.001)));
    clearSuppress();
    hasPrev_ = false;
    performance_.reset();
    startRequest_ = false;
    numOffs_ = stoppedOffs_ = 0;
    blockStart_ = clock_ = 0;
    heldKeys_ = {};
    starts_ = 0;
}

void Sequencer::setSwing(int percent) noexcept
{
    // 0 = straight; 100 (the unit's most) = the odd step waits a third of a step (a triplet shuffle), 150 half a
    // step (a dotted feel), 225 three quarters of one.
    static_assert(kMaxSwing <= UINT8_MAX);
    swingPercent_ = static_cast<std::uint8_t>(std::clamp(percent, 0, kMaxSwing));
    swing_ = swingPercent_ / static_cast<double>(model::musictime::kSwingPerStep) * kStepPpq;
    ++rowRevision_;
}

void Sequencer::setTrackOffset(int scene, int track, int offset48) noexcept
{
    const auto s = static_cast<std::size_t>(scene & kSceneMask);
    const auto t = static_cast<std::size_t>(track & kTrackMask);
    trackOffset_[s][t] = static_cast<std::int8_t>(std::clamp(offset48, -kMaxOffset, kMaxOffset));
    const unsigned bit = 1u << t;
    ++rowRevision_;
    offsetTracks_[s] = static_cast<std::uint16_t>(offset48 != 0 ? offsetTracks_[s] | bit : offsetTracks_[s] & ~bit);
}

void Sequencer::setGateSteps(int scene, int track, float steps) noexcept
{
    const float g = steps == steps && steps > 0.0f ? std::clamp(steps, kMinGateSteps, kMaxGateSteps) : 0.0f;
    gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] = g;
}

bool Sequencer::gatesSample(const notes::NoteEvent& e, model::TrackType type, float& steps) noexcept
{
    if (e.kind != notes::NoteKind::On || type != model::TrackType::Sample || e.locks == nullptr ||
        ! e.locks->has(static_cast<int>(model::LockSlot::Strum)) ||
        ! e.locks->get(static_cast<int>(model::LockSlot::MidiLength), steps))
        return false;
    steps = std::clamp(steps, kMinLockSteps, kMaxGateSteps);
    return true;
}

float Sequencer::gateOf(float trackGate, const notes::LockSet* locks) noexcept
{
    float locked = 0.0f;
    if (trackGate > 0.0f && locks != nullptr && locks->get(static_cast<int>(model::LockSlot::MidiLength), locked))
        return std::clamp(locked, kMinLockSteps, kMaxGateSteps);
    return trackGate;
}

double Sequencer::gatePpq(float steps, double swingDelay) noexcept
{
    return model::musictime::soundingLength(static_cast<double>(steps) * kStepPpq, swingDelay);
}

std::int32_t Sequencer::framesForGate(float steps, double swingDelay) const noexcept
{
    // Rounded down, as frameAt rounds the steps: rounded to the nearest frame, the Off of a one-step note came a frame
    // after the next step's note at every other step of 120 BPM, and a monophonic plug-in slid instead of striking.
    const double frames = gatePpq(steps, swingDelay) / ppf_ + 1e-6;
    return static_cast<std::int32_t>(std::clamp(frames, 1.0, static_cast<double>(INT32_MAX)));
}

std::int64_t Sequencer::gateFrames(const notes::NoteEvent& step) const noexcept
{
    if (step.gateFrames > 0)
        return step.gateFrames;
    if (! playing_ || ppf_ <= 0.0 || (step.kind != notes::NoteKind::On && step.kind != notes::NoteKind::Half))
        return 0;
    // A repeat reads the gate of the pattern that is playing at its frame.
    const int scene = boundary_ && step.frame < boundaryFrame_ ? prev_.scene : cur_.scene;
    const auto sceneIndex = static_cast<std::size_t>(scene & kSceneMask);
    const auto track = static_cast<std::size_t>(step.track & kTrackMask);
    const float gate = gateOf(gate_[sceneIndex][track], step.locks);
    return gate > 0.0f ? framesForGate(gate) : 0;
}

void Sequencer::clampOff(std::int32_t noteId, std::int64_t at) noexcept
{
    for (int i = 0; i < numOffs_; ++i)
    {
        auto& o = offs_[static_cast<std::size_t>(i)];
        if (o.noteId != noteId)
            continue;
        if (o.at > at)
        {
            o.at = at < clock_ ? clock_ : at;
            o.onGrid = false;
            std::make_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
        }
        return;
    }
}

void Sequencer::setRecordArmed(bool armed) noexcept
{
    // REC ends the take, but playback can continue. An early strike still owns its upcoming
    // grid point until the playhead passes it or the transport ends the run.
    if (armed_ != armed)
        heldKeys_ = {}; // a key released after REC off records nothing
    armed_ = armed;
}

void Sequencer::setErase(int track, bool held) noexcept
{
    const auto bit = static_cast<std::uint16_t>(1u << (track & kTrackMask));
    erase_ = static_cast<std::uint16_t>(held ? (erase_ | bit) : (erase_ & ~bit));
}

void Sequencer::push(EngineEvent::Kind kind, int track, int step, int value, int offset48, std::uint8_t origin,
                     RecordPitch pitch, int scene, int pattern, double plays, double played) noexcept
{
    if (events_ == nullptr)
        return;
    EngineEvent e;
    e.kind = kind;
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.step = static_cast<std::uint8_t>(step & (base::kStepsPerPattern - 1));
    e.value = static_cast<std::int16_t>(value);
    e.offset48 = static_cast<std::int8_t>(offset48);
    e.origin = origin;
    e.semitones = pitch.semitones;
    e.pitched = pitch.pitched;
    e.slice = pitch.slice;
    e.ownTranspose = pitch.ownTranspose;
    e.scene = static_cast<std::int8_t>(scene);
    e.pattern = static_cast<std::int8_t>(pattern);
    e.plays = static_cast<float>(plays);
    e.played = static_cast<float>(played);
    events_->pushEvent(e); // a full queue counts the drop
}

// ---- pending Offs ----

void Sequencer::heapPush(const PendingOff& o) noexcept
{
    offs_[static_cast<std::size_t>(numOffs_++)] = o;
    std::push_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
}

Sequencer::PendingOff Sequencer::heapPop() noexcept
{
    std::pop_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
    return offs_[static_cast<std::size_t>(--numOffs_)];
}

bool Sequencer::pushOff(int track, std::int32_t noteId, int frame, notes::NoteRouter& router, bool dry) noexcept
{
    notes::NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.kind = notes::NoteKind::Off;
    e.source = notes::NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, kBlockFrames - 1));
    e.noteId = noteId;
    e.dry = dry;
    if (router.push(e))
    {
        ++pushed_;
        return true;
    }
    ++routerDropped_;
    return false;
}

void Sequencer::scheduleOff(int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router, bool dry) noexcept
{
    schedule({at, noteId, static_cast<std::uint8_t>(track & kTrackMask), dry}, router);
}

void Sequencer::schedule(PendingOff o, notes::NoteRouter& router) noexcept
{
    if (o.at < clock_ && pushOff(o.track, o.noteId, static_cast<int>(o.at - blockStart_), router, o.dry))
        return; // inside this block
    if (o.at < clock_)
        o.at = clock_; // refused: retried at the next block start
    if (pendingOffs() >= kMaxPendingOffs)
        forceOff(router); // refused by a router that is full too: this one waits in the spare room
    if (pendingOffs() == static_cast<int>(offs_.size()))
        pushOff(o.track, o.noteId, kBlockFrames - 1, router, o.dry); // (a block's notes cannot fill the spare room)
    else
        heapPush(o);
}

// Release a note left from STOP before forcing a live gate to end early.
bool Sequencer::forceOff(notes::NoteRouter& router) noexcept
{
    if (stoppedOffs_ != 0)
    {
        const auto& off = offs_[offs_.size() - static_cast<std::size_t>(stoppedOffs_)];
        if (! pushOff(off.track, off.noteId, 0, router, off.dry))
            return false;
        --stoppedOffs_;
        return true;
    }
    const PendingOff& first = offs_[0];
    if (! pushOff(first.track, first.noteId, 0, router, first.dry))
        return false;
    ++offsForced_;
    heapPop();
    return true;
}

void Sequencer::drainStopped(notes::NoteRouter& router) noexcept
{
    while (stoppedOffs_ != 0 && router.pending() < notes::NoteRouter::kMaxEvents && forceOff(router))
    {
    }
}

// The steps' frames follow the tempo from block to block. So does the end of a note that still sounds, or the next
// step's note would start before it as the tempo rises, by a few frames at every step under a followed clock. Past a
// locate there is no step to end at: the notes keep the frames they had.
void Sequencer::retimeOffs(double p0, bool located) noexcept
{
    const bool moved = located || std::abs(p0 - offsPpq_) > kEpsPpq ||
                       std::abs(ppf_ - offsPpf_) > offsPpf_ * 1e-9; // (rounding: far below a frame in any gate)
    if (numOffs_ > 0 && moved)
    {
        for (int i = 0; i < numOffs_; ++i)
        {
            auto& o = offs_[static_cast<std::size_t>(i)];
            if (located)
                o.onGrid = false;
            if (o.onGrid)
                o.at = std::max(blockStart_ + framesUntil(o.until, p0, ppf_), o.from);
        }
        std::make_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
    }
    if (numOffs_ == 0 || moved)
        offsPpf_ = ppf_;
    offsPpq_ = p1_;
}

void Sequencer::flushOffs(notes::NoteRouter& router, std::int64_t until, bool all) noexcept
{
    while (numOffs_ > 0 && (all || offs_[0].at < until))
    {
        const PendingOff& o = offs_[0];
        const int frame = all ? 0 : static_cast<int>(o.at > blockStart_ ? o.at - blockStart_ : 0);
        if (! pushOff(o.track, o.noteId, frame, router, o.dry))
            return; // the router is full: the rest go at the next block start
        heapPop();
    }
    while (pendingOffs() > kMaxPendingOffs && forceOff(router))
    {
    }
}

// ---- playback ----

// The transport moves a WAV read head independently of musical notes. An empty
// downbeat can start a recording without choking another track or changing its mixer locks.
void Sequencer::startPrints(const PatternData& pd, unsigned lanes, int frame, double fraction, bool wrap) noexcept
{
    for (; lanes; lanes &= lanes - 1)
    {
        const int track = __builtin_ctz(lanes);
        const auto region = pd.prints[track];
        const int offset = fraction == 0.0 ? 0 : static_cast<int>(std::llround(fraction * region.length));
        if ((region.length == 0 || offset < region.length) && numPrintStarts_ < printStarts_.size())
        {
            float bpm = region.tempo;
            if (bpm <= 0 && region.length > 0)
                bpm = static_cast<float>(15.0 * base::kEngineRate * pd.length / region.length);
            printStarts_[numPrintStarts_++] = {track, frame, region.start, region.length, offset, bpm, wrap};
        }
    }
}

void Sequencer::joinFrozen(const BlockContext& ctx, const BlockBuffers::Timing& timing, unsigned rejoin) noexcept
{
    const auto arrived = arrivedTracks_;
    arrivedTracks_ = 0;
    const auto* pd = installed(timing.scene, timing.pattern);
    if (! pd || ! ctx.playing || timing.preCount)
        return;
    const auto& boundary = timing.boundary;
    const int frame = boundary.has ? boundary.frame : 0;
    const double at = boundary.has ? boundary.ppq : ctx.ppqStart;
    unsigned lanes = pd->frozenTracks;
    if (! boundary.has && ! ctx.startedThisBlock)
        lanes &= (timing.scene == arrivedScene_ ? arrived : 0u) | rejoin;
    if (lanes == 0)
        return;
    const double bars = (at - timing.patternStartPpq) / (kStepPpq * pd->length);
    const double fraction = bars - std::floor(bars);
    if (fraction <= kEpsPpq)
        return;
    startPrints(*pd, lanes, frame, fraction);
}

void Sequencer::collect(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept
{
    previousClips_ = clipTracks_;
    clipTracks_ = 0;
    for (auto mask = previousClips_; mask; mask &= mask - 1)
        clips_[static_cast<unsigned>(std::countr_zero(mask))] = {};
    pushed_ = 0;
    numZeroFades_ = 0;
    lentNotes_.begin();
    numPrintStarts_ = 0;
    top_ = {};
    if (ctx.startedThisBlock)
        ++starts_; // a new start rolls its steps anew
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    blockStart_ = clock_;
    clock_ += frames;
    // A running locate (including MIDI song position) can move within the same pattern.
    unsigned rejoin = ctx.locatedThisBlock ? 0xffffu : 0u;
    if (arrivedTracks_ || timing.boundary.has || ctx.startedThisBlock || rejoin)
        joinFrozen(ctx, timing, rejoin);
    ctxReset_ = rejoin || ctx.startedThisBlock || timing.scene != cur_.scene || timing.pattern != cur_.pattern;
    if (ctxReset_ || (! ctx.playing && playing_))
        performance_.reset();
    if (ctxReset_ || ! ctx.playing)
    {
        ++genEpoch_; // GENERATE's kept decisions and heard hits belong to the run that took them (GenStep)
        genPassed_ = 0xffff;
    }
    genPending_ = static_cast<std::uint16_t>(genAhead_ != 0 ? genPending() : 0u);
    const Where now = follow(ctx, timing);
    if (ctx.startedThisBlock)
        decidedValid_ = false; // a start: SHIFT's steps are taken afresh (a locate breaks the chain at decidedEnd_)
    // The run before a pattern switch, for hits heard before it and taken after it (onLiveHit).
    if (ctx.startedThisBlock || ! ctx.playing)
        hasOlder_ = false;
    else if (hasPrev_ && now.first &&
             (now.scene != cur_.scene || now.pattern != cur_.pattern || now.start != cur_.start))
    {
        older_ = cur_;
        hasOlder_ = true;
    }
    // A new run (another pattern, a locate) drops the "recorded this pass" bits of the one that was recording; a start
    // edge keeps them (stopping cleared them; PAD STARTS SEQ set step 1's while stopped).
    if (hasPrev_ && (now.scene != cur_.scene || now.pattern != cur_.pattern ||
                     (now.first && ! ctx.startedThisBlock && now.start != cur_.start)))
        clearSuppress();
    prev_ = cur_;
    const bool hadPrev = hasPrev_;
    cur_ = now;
    hasPrev_ = true;

    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    const bool wasPlaying = playing_;
    playing_ = ctx.playing && p1 > p0;
    preCount_ = timing.preCount;
    starting_ = ctx.startedThisBlock;
    p0_ = p0;
    p1_ = p1;
    firstFrame_ = ctx.startedThisBlock ? ctx.startFrame : 0;
    // Include the start PPQ exactly once. Keep p0_ as the origin for timing subsequent steps.
    const double from = playbackBegin(ctx);
    ppf_ = playing_ ? (p1 - p0) / frames : ctx.bpm / (60.0 * sampleRate_);
    if (ctx.bpm > 0.0 && std::abs(ctx.bpm - genBpm_) > genBpm_ * 0.002)
        retimeFree(ctx.bpm);
    boundary_ = false;
    if (ctx.stoppedThisBlock)
        heldKeys_ = {}; // stop ends the take's held keys (the recorder's pass has closed)
    else if (keysWait_ && playing_)
    {
        keysWait_ = false;
        for (auto& k : heldKeys_)
            if (k.noteId != notes::kNoNote && k.waitsForStart)
            {
                k.onPpq = from; // PAD STARTS SEQ: the key's step starts with the pass
                k.waitsForStart = false;
            }
    }
    if (! playing_)
    {
        decidedValid_ = false;
        clearSources(); // FOLLOW ACTIONS: stopped, every track is back on its own steps
        fenced_ = false;
        flushOffs(router, 0, true); // stop / pause: every note the sequencer started ends now
        drainStopped(router);
        if (! ctx.playing && ! preCount_)
            clearSuppress(); // stop ends the pass (the count-in keeps a hit recorded onto step 1)
        return;
    }
    if (hadPrev && ! wasPlaying && numOffs_ != 0)
    {
        // STOP filled the router. These gates no longer follow the song clock. Keep their IDs in the
        // unused end of the same array so a restart can schedule new notes before filling spare slots.
        if (pendingOffs() < static_cast<int>(offs_.size()))
            std::move_backward(offs_.begin(), offs_.begin() + numOffs_, offs_.end() - stoppedOffs_);
        stoppedOffs_ += numOffs_;
        numOffs_ = 0;
    }
    retimeOffs(p0, ctx.startedThisBlock || ctx.locatedThisBlock);
    flushOffs(router, clock_, false);

    if (const auto* pd = installed(cur_.scene, cur_.pattern))
    {
        const int len = pd->length > 0 ? pd->length : 1;
        const int n = floorDiv((from - cur_.start + kEpsPpq) / kStepPpq);
        playStep_ = n >= 0 ? base::modNear(n, len) : (cur_.first ? 0 : wrapStep(n, len));
    }
    else
        playStep_ = 0;

    if (preCount_)
    {
        drainStopped(router);
        return; // the transport plays the count-in, no pattern (SEQ-044)
    }

    // FOLLOW ACTIONS: a STOP's pass end ends this block's events.
    const double end = fenced_ && fence_ < p1 ? std::max(fence_, from) : p1;
    zeroLockUntil_ = timing.nextSwitchPpq;
    if (fenced_)
        zeroLockUntil_ = std::min(zeroLockUntil_, fence_);
    if (cutPending_ && cutAt_ >= p1)
        zeroLockUntil_ = std::min(zeroLockUntil_, cutAt_);
    fenced_ = false;
    const auto& b = timing.boundary;
    if (b.has && b.ppq < end) // a switch landing (on the block's first frame too); CONTINUE's keeps the pass's phase
        markTop(b.frame, b.ppq, false, b.ppq - timing.patternStartPpq > kEpsPpq);
    if (b.has && hadPrev && b.ppq > from && b.ppq < end)
    {
        // Old pattern: [p0, B) and frames [0, boundary.frame); new pattern: [B, p1), from boundary.frame on.
        boundary_ = true;
        boundaryFrame_ = b.frame;
        emit(prev_, from, b.ppq, false, router, b.frame);
        emit(cur_, b.ppq, end, true, router, kBlockFrames);
    }
    else if (cutPending_ && cutAt_ > from && cutAt_ < end)
    {
        // FOLLOW ACTIONS: tracks take another pattern's steps at this pass end, split like a switch.
        emit(cur_, from, cutAt_, true, router, kBlockFrames);
        applyCut();
        emit(cur_, cutAt_, end, true, router, kBlockFrames);
    }
    else
    {
        if (cutPending_ && cutAt_ <= from)
            applyCut();
        emit(cur_, from, end, true, router, kBlockFrames);
    }
    if (srcMask_ != 0 && (cur_.scene != srcScene_ || cur_.pattern != srcPattern_))
        clearSources(); // another pattern plays: every track is back on its own steps
    drainStopped(router);
}

void Sequencer::setTrackSources(int scene, int pattern, const std::array<std::int8_t, kTracks>& sources,
                                double at) noexcept
{
    if ((scene & kSceneMask) != srcScene_ || (pattern & kPatternMask) != srcPattern_)
    {
        clearSources();
        srcScene_ = scene & kSceneMask;
        srcPattern_ = pattern & kPatternMask;
    }
    for (int t = 0; t < kTracks; ++t)
    {
        const int k = sources[static_cast<std::size_t>(t)];
        srcNext_[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(k < 0 ? 0 : (k & kPatternMask) + 1);
    }
    cutAt_ = at;
    cutPending_ = true;
}

void Sequencer::applyCut() noexcept
{
    cutPending_ = false;
    std::uint16_t mask = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        if (srcNext_[i] != src_[i])
            srcOrigin_[i] = cutAt_; // FREE / N BARS count from the take-over
        src_[i] = srcNext_[i];
        if (src_[i] != 0)
            mask = static_cast<std::uint16_t>(mask | (1u << t));
    }
    srcMask_ = mask;
    ++rowRevision_;
}

void Sequencer::clearSources() noexcept
{
    src_.fill(0);
    srcNext_.fill(0);
    srcMask_ = 0;
    srcScene_ = srcPattern_ = -1;
    cutPending_ = false;
    ++rowRevision_;
}

// Some callers start at the block origin without supplying a separate edge. A real count-in
// may put the target just before the block, by strictly less than one frame.
double Sequencer::playbackBegin(const BlockContext& ctx) noexcept
{
    if (! ctx.startedThisBlock)
        return ctx.ppqStart;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    const double ppf = (ctx.ppqEnd - ctx.ppqStart) / frames;
    return ctx.startPpq > ctx.ppqStart - ppf && ctx.startPpq < ctx.ppqEnd ? ctx.startPpq : ctx.ppqStart;
}

// The switcher's pass start moves forward by whole passes at every wrap (ScenePatternSwitcher.h, boundary contract):
// the same run, one pass number further per pass. Anything else — another scene or pattern, a start edge, a locate
// backwards, a pass start that is not whole passes later (a length edit the switcher saw first) — begins a new run.
Sequencer::Where Sequencer::follow(const BlockContext& ctx, const BlockBuffers::Timing& timing) const noexcept
{
    Where w {timing.scene & kSceneMask, timing.pattern & kPatternMask, timing.patternStartPpq, 0, true};
    w.origin = w.start;
    // A new run plays from the switch's boundary (CONTINUE: a pass that began before it), else from this block's start
    // (a start edge, a locate), never before its pass (the pre-count).
    w.runStart = std::max(timing.boundary.has ? timing.boundary.ppq : playbackBegin(ctx), w.start);
    // POLYMETER: a start edge on the same pattern (CONTINUE after a pause, play from the top) keeps the phase origin
    // when it is not later than the pass it starts in.
    if (hasPrev_ && ctx.startedThisBlock && w.scene == cur_.scene && w.pattern == cur_.pattern &&
        cur_.origin <= w.start + kEpsPpq)
        w.origin = cur_.origin;
    if (! hasPrev_ || w.scene != cur_.scene || w.pattern != cur_.pattern || ctx.startedThisBlock)
        return w;
    if (w.start == cur_.start)
    {
        w.pass = cur_.pass;
        w.first = cur_.first;
        w.origin = cur_.origin;
        w.runStart = cur_.runStart;
        return w;
    }
    const PatternData* pd = installed(w.scene, w.pattern);
    const double passPpq = (pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength) * kStepPpq;
    const double passes = (w.start - cur_.start) / passPpq;
    const double whole = std::floor(passes + 0.5);
    if (whole >= 1.0 && std::fabs(passes - whole) < 1e-6)
    {
        w.pass = cur_.pass + static_cast<long long>(whole);
        w.first = false;
        w.origin = cur_.origin;
        w.runStart = cur_.runStart;
    }
    return w;
}

double Sequencer::zeroLockScanEnd(double end, double epsilon, bool hasZeroLocks) const noexcept
{
    // Earlier segments in a split already have a different pattern or track source after their end.
    return (hasZeroLocks && end == p1_ ? std::min(end + zeroFadeFrames_ * ppf_, zeroLockUntil_) : end) - epsilon;
}

void Sequencer::queueZeroLockFade(int scene, int track, double at, double from, const notes::LockSet* locks) noexcept
{
    // Use the same rounding as frameAt without clamping a trigger from the next block.
    const int trigger = static_cast<int>((at - p0_) / ppf_ + 1e-6);
    // VoiceHead applies the first gain decrement on the first fade frame.
    const int start = trigger - zeroFadeFrames_ + 1;
    if (start >= frameAt(from, p0_, ppf_) && start < kBlockFrames && numZeroFades_ < zeroFades_.size())
        zeroFades_[numZeroFades_++] = {static_cast<std::uint8_t>(scene), static_cast<std::uint8_t>(track),
                                     static_cast<std::uint8_t>(start), locks};
}

// Recreate the held onsets in PPQ. Tempo and mixer mutes stay live. Rebind
// the current pattern's locks and issue fresh note IDs and gate releases.
void Sequencer::replayBar(const Where& w, double a, double b, notes::NoteRouter& router, int frameEnd) noexcept
{
    const auto& bar = performance_.bank(performance_.held);
    const auto first = GenPerformance::barOf(a - w.runStart);
    for (auto number = first; number <= first + 1; ++number)
    {
        const double base = w.runStart + 4.0 * static_cast<double>(number);
        if (base >= b - kEpsPpq)
            break;
        const auto end = bar.hits.begin() + static_cast<std::ptrdiff_t>(bar.used);
        const auto begin = std::lower_bound(bar.hits.begin(), end, a - base - kEpsPpq,
                                            [](const auto& h, double t) { return h.time < t; });
        for (auto it = begin; it != end && base + it->time < b - kEpsPpq; ++it)
        {
            const auto& h = *it;
            const int frame = std::max(firstFrame_, frameAt(base + h.time, p0_, ppf_));
            if (frame >= frameEnd)
                continue;
            const int source = sourced(w, h.track) ? src_[h.track] - 1 : w.pattern;
            const auto* pd = installed(w.scene, source);
            if (! pd || (pd->frozenTracks & (1u << h.track)))
                continue;
            notes::NoteEvent e{};
            e.track = h.track;
            e.velocity = h.velocity;
            e.kind = h.kind;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = h.kind != notes::NoteKind::LockOnly;
            e.locks = pd->lockOf(pd->cells[h.step][h.track]);
            e.dry = h.dry;
            e.ratchet = h.count;
            e.ratchetSpeed = h.speed;
            e.rollShape = h.shape;
            e.restNotes = h.rests;
            e.swung = h.swung;
            const auto type = router.settings(w.scene, h.track).type;
            if (h.notes == GenPerformance::kDrums && drumMachines_ != nullptr &&
                ! drumMachines_->keep(e, w.scene, h.keys))
                continue;
            GenNotes sung{h.keys, h.notes, h.gate};
            sung.whole = playingGenerators(w.scene)[h.track].sounds == Sounds::OneSample || sliced(e.locks);
            if (sung.count > 0 && lentNotes_.lend(e, sung, sung.length, type) <= 0.0f)
            {
                ++routerDropped_;
                continue;
            }
            if (h.gate > 0.0f)
            {
                e.noteId = router.newNoteId();
                e.gateFrames = framesForGate(h.gate, 0.0);
                e.gate = e.gate || (e.kind == notes::NoteKind::On && type == model::TrackType::Sample && e.locks &&
                                    e.locks->has(static_cast<int>(model::LockSlot::Strum)));
            }
            if (! router.push(e))
            {
                ++routerDropped_;
                continue;
            }
            ++pushed_;
            if (e.gateFrames > 0)
            {
                const auto last = router.lastNote(w.scene, e);
                const auto later = static_cast<std::int32_t>(static_cast<double>(last.steps) * kStepPpq / ppf_ + 1e-6);
                schedule({blockStart_ + frame + e.gateFrames, e.noteId, h.track, e.dry, true,
                          base + h.time + gatePpq(h.gate, 0.0), blockStart_ + frame + last.frames + later + 1}, router);
            }
        }
    }
}

void Sequencer::emit(const Where& w, double a, double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept
{
    rollCache_.pattern = nullptr; // never reuse peer gates across audio blocks or pattern switches
    const PatternData* pd = installed(w.scene, w.pattern);
    if (pd == nullptr)
    {
        decidedValid_ = false;
        return;
    }
    const int len = pd->length > 0 ? pd->length : 1;
    const double lo = a - kEpsPpq, hi = b - kEpsPpq;
    // The segment's pattern top (top()): the grid step a frozen print starts on below, steps or none.
    const auto first = static_cast<long long>(std::ceil((lo - w.start) / (len * kStepPpq))) - 1;
    for (auto k = first; k <= first + 1; ++k)
    {
        const auto n = static_cast<int>(k * len);
        if (const double grid = w.start + n * kStepPpq; grid >= lo && grid < hi)
        {
            if (const int frame = frameAt(grid, p0_, ppf_); frame < frameEnd)
                markTop(frame, grid, ! ctxReset_);
            break;
        }
    }
    const unsigned sources = w.scene == srcScene_ && w.pattern == srcPattern_ ? srcMask_ : 0;
    if (current)
    {
        for (auto mask = unsigned(pd->clipTracks) | sources; mask; mask &= mask - 1)
        {
            const unsigned t = static_cast<unsigned>(std::countr_zero(mask));
            const auto* source = (sources & (1u << t)) ? installed(w.scene, src_[t] - 1) : pd;
            auto& block = clips_[t];
            if (source && ! source->clips[t].empty())
            {
                clipTracks_ |= 1u << t;
                block.lanes = source->clips[t];
                block.revision = source->clipRevision;
                block.reset = ctxReset_;
            }
        }
    }
    const unsigned gen = genVoice_[static_cast<std::size_t>(w.scene)] & ~static_cast<unsigned>(pd->frozenGenerators);
    const unsigned recording = generators(w.scene) & ~static_cast<unsigned>(pd->frozenGenerators);
    if (! recording && performance_.bar >= 0)
        performance_.reset();
    arrangeAround(w, *pd); // also without a generator, so another scene's kit never reads these steps
    if (recording)
        performance_.begin(w.scene, a - w.runStart, arrangedGenerators(w.scene), genBpm_);
    followGenerators(w.scene); // also when the last generator goes off: the steps written under it may be due sooner
    if (recording && performance_.held >= 0)
    {
        replayBar(w, a, b, router, frameEnd);
        decidedValid_ = false;
        return;
    }
    const unsigned voiced = pd->tracksWithSteps | pd->clipTracks | gen;
    const unsigned ownTracks = (pd->ownGridMask | stretchMask(w)) & voiced;
    const unsigned mainTracks = voiced & ~(ownTracks | sources);
    const double scanHi = zeroLockScanEnd(b, kEpsPpq, (pd->zeroVelocityTracks & mainTracks) != 0);
    const auto dryTracks = midiFxOff_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(w.pattern)];
    // MIDI FX SHIFT: each track's steps from where the segment before took them to (decided_), when this one continues it.
    const bool carry = decidedValid_ && w.scene == decidedScene_ && w.pattern == decidedPattern_ &&
                       std::fabs(a - decidedEnd_) < kEpsPpq;
    std::array<double, kTracks> shift {};
    // An unshifted track normally ends at b. Only carry individual end points while SHIFT is active
    // or until playback catches up with points sounded early before the shift was removed.
    const unsigned previous = carry ? aheadTracks_ : 0;
    unsigned ahead = 0, movedTracks = 0;
    double early = 0.0;
    for (unsigned pending = earlyTracks_ | previous; pending != 0; pending &= pending - 1)
    {
        const int t = std::countr_zero(pending);
        const auto i = static_cast<std::size_t>(t);
        const auto bit = 1u << t;
        shift[i] = shiftOf(w, t);
        early = std::max(early, -shift[i]);
        const double from = a - shift[i];
        const double last = (previous & bit) != 0 ? decided_[i] : decidedEnd_;
        const bool moved = carry && decidedSrc_[i] == src_[i] && std::fabs(last - from) > kEpsPpq;
        if (moved)
        {
            segFrom_[i] = last;
            movedTracks |= bit;
        }
        decided_[i] = std::max(moved ? last : from, b - shift[i]);
        if (decided_[i] > b)
            ahead |= bit;
    }
    aheadTracks_ = static_cast<std::uint16_t>(ahead);
    segMoved_ = static_cast<std::uint16_t>(movedTracks);
    decidedSrc_ = src_;
    // Grid steps that can land in [lo, hi): a step fires less than 1 step early (offset −47/48) and less than swing +
    // 1 step late.
    int nLo = static_cast<int>(base::ceilExact((lo - w.start - swing_ - kStepPpq) / kStepPpq));
    int nHi = static_cast<int>(base::ceilExact((scanHi - w.start + kStepPpq + early) / kStepPpq)); // exclusive
    const int nMin = w.first ? 0 : -len; // nothing fires before the run's first pass; else the previous pass's tail
    if (nLo < nMin)
        nLo = nMin;
    const bool crowded = nHi - nLo > kMaxGridPerSegment;
    if (crowded)
        nHi = nLo + kMaxGridPerSegment;
    if (current)
        advancePass(w.pass + floorDiv(static_cast<long long>(nLo), len)); // the oldest grid pass that can still fire
    const double p0 = p0_, ppf = ppf_;
    const double offsetPpq = kStepPpq / kOffsetsPerStep;
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const auto& gates = gate_[static_cast<std::size_t>(w.scene)];
    const bool stockMidiGateTiming = stockMidiGateTiming_[static_cast<std::size_t>(w.scene)];

    // GENERATE tracks timed by DRIFT or GROOVE, and any with a point seen ahead that has not sounded: a knob can move such a
    // note off its step, or back from after this block to before it (Sequencer.h GenStep).
    const unsigned displaced = pd->stepOffsetTracks | offsetTracks_[static_cast<std::size_t>(w.scene)] | movedTracks |
                               genOffGrid_[static_cast<std::size_t>(w.scene)] | genPending_ |
                               (performance_.gesture == 2 ? gen : 0u);
    auto& lull = lull_;
    const Lull::Playing playing{pd,        w.start, w.runStart, w.origin, rowRevision_, genRevision_,
                                genEpoch_, w.scene, w.pattern,  w.first,  current};
    const bool held =
        std::exchange(lull.holds, scanHi == hi && ! crowded && ! ctxReset_ && (earlyTracks_ | previous) == 0);
    lull.goesOn = held && lull.holds && lull.end == a && lull.playing == playing;
    lull.end = b;
    const bool lulls = lull.goesOn && hi <= lull.until;
    if (! lull.goesOn)
    {
        lull.playing = playing;
        lull.rows = {};
        lull.ownUntil.fill(a); // each looks again
    }
    if (lulls)
        workAhead(w, *pd, mainTracks & recording);
    else
    {
        // The next step comes into view a step before its time, and nothing on it can sound sooner.
        lull.until = w.start + (nHi - 1) * kStepPpq - kEpsPpq;
        lull.next = nHi - 1;
        lull.decide = lull.place = mainTracks & recording;
    }
    for (int n = nLo; ! lulls && (mainTracks != 0 || pd->frozenTracks != 0) && n < nHi; ++n)
    {
        const int s = wrapStep(n, len);
        unsigned tracks = (pd->stepTracks[static_cast<std::size_t>(s)] | pd->clipTracks | gen) & mainTracks;
        const bool downbeat = s == 0 && pd->frozenTracks != 0;
        if (tracks == 0 && ! downbeat)
            continue;
        const double gridAt = w.start + n * kStepPpq;
        const double swingDelay = (s & 1) != 0 ? swing_ : 0.0;
        const double grid = gridAt + swingDelay;
        if (downbeat && grid >= lo && grid < hi)
        {
            const int frame = frameAt(grid, p0, ppf);
            if (frame < frameEnd)
                startPrints(*pd, pd->frozenTracks, frame, 0.0, ! ctxReset_);
        }
        // GENERATE can voice every track on every row. Only offsets and moving shifts can
        // bring an older point into this block. A steady negative SHIFT can pull a future point in.
        if (grid < lo)
            tracks &= displaced;
        else if (grid >= scanHi)
        {
            lull.until = std::min(lull.until, grid);
            tracks &= displaced | earlyTracks_;
        }
        auto& seen = lull.row(n);
        tracks &= ~seen.done;
        if (tracks == 0)
            continue;
        const auto& row = pd->cells[static_cast<std::size_t>(s)];
        const auto clock = (tracks & recording) != 0 ? GenClock::at(gridAt - w.runStart) : GenClock{};
        const long long pass = current ? w.pass + floorDiv(static_cast<long long>(n), len) : 0;
        auto* suppress = ! current ? nullptr
                         : pass == supBase_ ? &suppress_
                         : pass == supBase_ + 1 ? &suppressNext_ : nullptr;
        GenDecision rest; // for heardDecision, which fills it in first (one a track would be cleared for each)
        for (; tracks != 0; tracks &= tracks - 1)
        {
            const int t = std::countr_zero(tracks);
            const bool stored = (pd->stepTracks[static_cast<std::size_t>(s)] >> t & 1u) != 0;
            StepCell c = row[static_cast<std::size_t>(t)];
            const auto& spec = playingGenerators(w.scene)[static_cast<std::size_t>(t)];
            const bool generate = spec.decides() && (pd->frozenGenerators & (1u << t)) == 0;
            const int own = c.ownOffset() ? c.offset48 : offsets[static_cast<std::size_t>(t)];
            if (lull.holds && generate && gridAt >= hi)
            {
                // Too far off to sound in this block whatever is decided: leave it for a quieter one. SWING can still
                // be turned back to the straight grid, so a step is looked at from there on.
                const double soonest = grid + std::clamp(own - mostEarly(spec), -kMaxOffset, kMaxOffset) * offsetPpq;
                if (soonest >= hi)
                {
                    lull.until = std::min(lull.until, soonest);
                    continue;
                }
            }
            const unsigned done = lull.holds ? 1u << t : 0u;
            // GENERATE decides the point before the block places it (DRIFT and GROOVE time the note off its step),
            // and keeps that decision until the point's time comes, so a knob turned meanwhile neither drops the note
            // nor plays it twice.
            GenStep* gs = generate ? &genStep(spec, stored, s, len, clock, t) : nullptr;
            if (gs != nullptr && gs->heard)
            {
                seen.done |= done;
                continue;
            }
            const auto& d = gs != nullptr ? heardDecision(*gs, spec, stored, t, rest) : kNoDecision;
            if (gs != nullptr)
                dressStep(c, spec, d);
            // DRIFT is finer than OFF SET (kGenDriftUnits): keep its fraction, so the note follows the woggle smoothly.
            const double off = d.drift == 0 ? static_cast<double>(std::clamp(own, -kMaxOffset, kMaxOffset))
                                            : std::clamp(own + static_cast<double>(d.drift) / kGenDriftPerOffset,
                                                         static_cast<double>(-kMaxOffset), static_cast<double>(kMaxOffset));
            const bool dry = (dryTracks >> t & 1u) != 0;
            const double u = grid + off * offsetPpq; // the step without SHIFT
            double at = u + shift[static_cast<std::size_t>(t)];
            const bool future = at >= hi;
            if (gs != nullptr && future && gridAt < hi)
                markAhead(*gs, d, t, at);
            if (future)
                lull.until = std::min(lull.until, at);
            else
                seen.done |= done;
            if (future && (! c.zeroVelocity() || at >= scanHi))
                continue;
            if ((segMoved_ >> t & 1u) == 0)
            {
                // A GENERATE point that was still to come (as last seen, or its step is in this block) and that a knob has
                // since moved before this block plays now, late, rather than not at all.
                if (at < lo)
                {
                    if (gs == nullptr || ! (gs->due >= lo || (grid >= lo && ! ctxReset_)))
                        continue;
                    at = a;
                }
            }
            else if (u < segFrom_[static_cast<std::size_t>(t)] - kEpsPpq)
                continue;
            else
                at = std::max(at, a); // moved before the segment by a SHIFT made earlier: now
            if (gs != nullptr && ! future)
                markHeard(*gs, spec, d, t);
            // Advance STEP even on a rest. Never synthesize a trigger, which would also fire dormant native locks.
            base::ClipBlock::Edge* clipEdge = nullptr;
            if (! future && current && (clipTracks_ & (1u << t)))
            {
                const auto clipFrame = std::max(firstFrame_, frameAt(at, p0_, ppf_));
                if (clipFrame < frameEnd)
                    clipEdge = clips_[static_cast<unsigned>(t)].add(s, clipFrame, ! stored);
            }
            const bool play = gs != nullptr ? d.play || d.option : stored && ! restsWritten(w.scene, *pd, t, c.kind);
            const bool zeroVelocity = c.kind == notes::NoteKind::On && c.zeroVelocity();
            if ((! stored && ! play) || (future && ! zeroVelocity))
                continue;
            if (current)
            {
                if (suppress != nullptr && (*suppress)[static_cast<std::size_t>(t)][s])
                {
                    if (! future)
                        (*suppress)[static_cast<std::size_t>(t)][s] = false; // the live hit already sounded this pass
                    continue;
                }
                if (stored && (erase_ >> t & 1u) != 0)
                {
                    if (! future)
                        push(EngineEvent::Kind::ErasedStep, t, s, 0, 0);
                    continue;
                }
            }
            if (! play)
                continue;
            const auto rests = restingNotes(w.scene, t, spec, gs != nullptr ? &d : nullptr,
                                            stored && c.kind != notes::NoteKind::LockOnly, clock, pd->lockOf(c));
            if (rests == notes::kEveryNote && (drumMachines_ != nullptr || gs == nullptr))
                continue;
            const int frame = std::max(firstFrame_, frameAt(at, p0, ppf)); // the switcher's rounding (boundary contract)
            if (! future && frame >= frameEnd)
                continue; // the old pattern's events stop before the boundary frame
            const auto* locks = pd->lockOf(c);
            if (! conditionMet(w, t, locks, gridAt))
                continue;
            if (! stepWins(w.scene, t, *pd, locks, gridAt, kStepPpq))
            {
                if (! future && ! d.option) // an unused reply slot is a rest
                    ++chanceSkipped_;
                continue; // this pass the step stays silent: no note, no locks, no Off
            }
            if (future)
            {
                queueZeroLockFade(w.scene, t, at, a, locks);
                continue;
            }
            if (gs != nullptr && (d.option || (d.hit && (spec.rolls() || spec.reacts()))) &&
                ! finishGenerated(w, *pd, router, *gs, d, c, t, gridAt, grid != gridAt))
                continue;
            if (clipEdge)
                clipEdge->play = true;
            notes::NoteEvent e = blankStep_; // a constant GCC would clear with a call and fill in field by field
            e.track = static_cast<std::uint8_t>(t);
            e.velocity = c.velocity;
            e.semitones = 0;
            e.kind = c.kind;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = c.kind != notes::NoteKind::LockOnly;
            e.locks = locks;
            e.dry = dry;
            e.ratchet = c.retrigCount;
            e.ratchetSpeed = c.retrigSpeed;
            e.rollShape = c.rollShape();
            e.restNotes = rests;
            // The step's gate: its LENGTH lock, else the track's; a gated note carries its own id for the Off.
            const auto trackType = router.settings(w.scene, t).type;
            float gate = c.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(gates[static_cast<std::size_t>(t)], e.locks);
            double heard = 0.0; // quarter notes it sounds for, not rounded to this tempo's frames
            std::int32_t lastNote = 0; // frames after the trigger
            GenNotes sung;
            if (spec.tonal())
                sung = notesFor(spec, d, e, trackType, len, clock, kStepPpq, true,
                                [&](int i)
                                {
                                    const int next = wrapStep(s + i, len);
                                    const double swung = (next & 1) != 0 ? swingFraction() : 0.0;
                                    return gridStep(*pd, next, t, clock.advance(i), next,
                                                    offsets[static_cast<std::size_t>(t)], swung);
                                });
            if (sung.count > 0)
            {
                gate = lentNotes_.lend(e, sung, sung.length, trackType);
                if (gate <= 0.0f)
                {
                    ++routerDropped_;
                    continue;
                }
            }
            else if (gatesSample(e, trackType, gate))
                e.gate = true;
            if (gate > 0.0f)
            {
                e.noteId = router.newNoteId();
                const auto hasLength = [&]
                { return locks != nullptr && locks->has(static_cast<int>(model::LockSlot::MidiLength)); };
                // GENERATE's own notes last their whole LENGTH: a rhythm's the track's, a line's the one it brings.
                const bool written = ! generate || (sung.count == 0 && (spec.tonal() || hasLength()));
                const auto type = stockMidiGateTiming && written ? trackType : model::TrackType::Sample;
                const bool stockMidi = type == model::TrackType::Midi || type == model::TrackType::As1;
                const double gateDelay = stockMidi ? swingDelay : 0.0;
                e.swung = gateDelay > 0.0 ? swingPercent_ : std::uint8_t {0};
                const auto last = router.lastNote(w.scene, e);
                const double later = static_cast<double>(last.steps) * kStepPpq;
                lastNote = last.frames + static_cast<std::int32_t>(later / ppf_ + 1e-6);
                e.gateFrames = framesForGate(gate, gateDelay) + lastNote;
                heard = gatePpq(gate, gateDelay) + last.frames * ppf_ + later;
            }
            if (! router.push(e))
            {
                ++routerDropped_;
                continue;
            }
            ++pushed_;
            if (recording && ! zeroVelocity && router.stepAudible(t, e.locks))
                rememberHit(w, spec, at, e, s, static_cast<float>(heard / kStepPpq), &sung);
            if (zeroVelocity)
                queueZeroLockFade(w.scene, t, at, a, locks);
            if (e.gateFrames > 0)
                schedule({blockStart_ + frame + e.gateFrames, e.noteId, static_cast<std::uint8_t>(t), dry, true,
                          at + heard, blockStart_ + frame + lastNote + 1},
                         router);
        }
    }
    if ((ownTracks | sources) != 0)
        emitOwn(w, *pd, sources, a, b, current, router, frameEnd); // POLYMETER, FOLLOW ACTIONS' track sources
    decidedEnd_ = b;
    decidedScene_ = w.scene;
    decidedPattern_ = w.pattern;
    decidedValid_ = true;
}

// ---- recording ----

void Sequencer::onLiveHit(const notes::NoteEvent& e, bool pitched) noexcept
{
    // Plug-in thru is for monitoring. Capture has its own destination and records exactly once.
    if (e.source == notes::NoteSource::Midi && e.port >= notes::kPluginPort)
        return;
    if (! armed_ || e.kind != notes::NoteKind::On)
        return;
    const bool repeat = e.source == notes::NoteSource::Repeat;
    if (e.source != notes::NoteSource::Pad && e.source != notes::NoteSource::Midi && ! repeat)
        return; // SEQ-016: pad and MIDI hits are recorded, and the touch strip's REPEAT hits (ours, RIB-008)
    const int track = e.track & kTrackMask;
    // A pitched hit (a MIDI note, a SCALE pad or the touch strip's REPEAT of a held SCALE pad) keeps its semitones.
    RecordPitch pitch {pitched, pitched ? e.semitones : std::int8_t {0}};
    pitch.ownTranspose = e.ownTranspose;
    // A SLICE-mode pad carries its slice as a slice-number lock (voice/SlicePadLocks.h): the step records it, so that
    // it replays the slice that was heard.
    if (e.deck == notes::DeckPad::HotCue)
        pitch.slice = static_cast<std::int8_t>(e.hotCuePad());
    else if (float slice = 0.0f;
             e.locks != nullptr && e.locks->get(static_cast<int>(model::LockSlot::Slice), slice) && slice >= 0.0f)
        pitch.slice = static_cast<std::int8_t>(std::min(static_cast<int>(slice + 0.5f), 127));
    // A repeat is recorded into the running pass only: it never starts the transport or fills a count-in. Its
    // recordFrames is 0, or (a quantised pad press played late) back to the grid line it belongs to.
    if (repeat && (! playing_ || preCount_))
        return;
    const bool midi = e.source == notes::NoteSource::Midi;
    const std::uint8_t origin = repeat ? EngineEvent::kOriginRepeat
                                : midi ? EngineEvent::kOriginMidi
                                       : EngineEvent::kOriginLive;
    if (preCount_)
    {
        // SEQ-044 (our choice): a hit late in the count-in (closer to step 1 than to the count-in's last grid point) is
        // recorded onto step 1 of the first pass, which starts at PPQ 0.
        const Where first {cur_.scene, cur_.pattern, 0.0, 0, true};
        const double hit = p0_ + (e.frame + e.recordFrames) * ppf_; // where it was heard
        holdKey(e, record(track, e.velocity, hit, first, true, origin, pitch), first, hit, false, pitch);
        return;
    }
    if (! playing_)
    {
        if (! padStarts_)
            return;
        // SEQ-047: the first hit while stopped starts the transport and is recorded on step 1 (it sounded now, so
        // step 1 must not sound again when the pass starts).
        startRequest_ = true;
        suppressed_ = true;
        if (const auto* pd = installed(cur_.scene, cur_.pattern); ownGrid(pd, track)) // POLYMETER: the loop's start
        {
            ownFirst_ = static_cast<std::uint16_t>(ownFirst_ | (1u << track));
            const int first = pd->grids[static_cast<std::size_t>(track)].stepOf(0);
            push(EngineEvent::Kind::RecordedHit, track, first, e.velocity, 0, origin, pitch, cur_.scene, cur_.pattern);
            holdKey(e, first, cur_, 0.0, true, pitch); // a MIDI key's length counts from the pass's start
            return;
        }
        suppress_[static_cast<std::size_t>(track)][0] = true;
        push(EngineEvent::Kind::RecordedHit, track, 0, e.velocity, 0, origin, pitch, cur_.scene, cur_.pattern);
        holdKey(e, 0, cur_, 0.0, true, pitch);
        return;
    }
    // Where the hit was heard (a pad's recordFrames: the output latency back, Engine::heardOffset), not where the
    // render is when the engine takes it.
    const int at = e.frame + e.recordFrames;
    const double hit = p0_ + at * ppf_;
    const bool before = boundary_ && at < boundaryFrame_; // recorded into the old pattern's grid
    if (! before && hasOlder_ && cur_.first && hit < cur_.start - kEpsPpq)
    {
        // heard before the switch
        holdKey(e, record(track, e.velocity, hit, older_, false, origin, pitch), older_, hit, false, pitch);
        return;
    }
    const Where& w = before ? prev_ : cur_;
    holdKey(e, record(track, e.velocity, hit, w, ! before, origin, pitch), w, hit, false, pitch);
}

void Sequencer::holdKey(const notes::NoteEvent& e, int step, const Where& w, double onPpq, bool waitsForStart,
                        RecordPitch pitch) noexcept
{
    const bool pad = e.source == notes::NoteSource::Pad;
    if (step < 0 || (e.source != notes::NoteSource::Midi && ! pad) || e.noteId == notes::kNoNote ||
        gate_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(e.track & kTrackMask)] <= 0.0f)
        return; // not a note track's key or pad (a sample track has no LENGTH)
    for (auto& k : heldKeys_)
        if (k.noteId == notes::kNoNote)
        {
            keysWait_ = keysWait_ || waitsForStart;
            k = HeldKey {e.noteId,
                         onPpq,
                         static_cast<std::uint8_t>(e.track & kTrackMask),
                         static_cast<std::uint8_t>(step),
                         static_cast<std::int8_t>(w.scene),
                         static_cast<std::int8_t>(w.pattern),
                         waitsForStart,
                         pad ? EngineEvent::kOriginLive : EngineEvent::kOriginMidi,
                         pitch};
            return;
        }
}

int Sequencer::heldNotes(int scene, int pattern, std::span<HeldNote> out) const noexcept
{
    if (! armed_ || ! playing_)
        return 0;
    std::size_t n = 0;
    for (const auto& k : heldKeys_)
    {
        if (k.noteId == notes::kNoNote || k.waitsForStart || k.scene != scene || k.pattern != pattern)
            continue;
        std::size_t i = 0;
        while (i < n && (out[i].track != k.track || out[i].step != k.step || out[i].pitched != k.pitch.pitched ||
                         out[i].semitones != k.pitch.semitones))
            ++i;
        if (i < n)
            out[i].onPpq = std::min(out[i].onPpq, k.onPpq); // the same note from a pad and a key
        else if (n < out.size())
            out[n++] = {k.track, k.step, k.pitch.semitones, k.pitch.pitched, k.pitch.ownTranspose, k.onPpq};
    }
    return static_cast<int>(n);
}

void Sequencer::onLiveRelease(const notes::NoteEvent& e) noexcept
{
    if (e.noteId == notes::kNoNote)
        return;
    for (auto& k : heldKeys_)
    {
        if (k.noteId != e.noteId)
            continue;
        if (armed_ && playing_ && events_ != nullptr && ! k.waitsForStart)
        {
            EngineEvent ev;
            ev.kind = EngineEvent::Kind::RecordedLength;
            ev.track = k.track;
            ev.step = k.step;
            ev.semitones = k.pitch.semitones;
            ev.pitched = k.pitch.pitched;
            ev.ownTranspose = k.pitch.ownTranspose;
            ev.origin = k.origin; // a MIDI IN key's, or a pad's (the recorder sets the step's LENGTH from it)
            ev.scene = k.scene;
            ev.pattern = k.pattern;
            const double released = p0_ + (e.frame + e.recordFrames) * ppf_;
            ev.amount = static_cast<float>((released - k.onPpq) / kStepPpq);
            events_->pushEvent(ev);
        }
        k = HeldKey {};
        return;
    }
}

int Sequencer::record(int track, int velocity, double hitPpq, const Where& w, bool current, std::uint8_t origin,
                      RecordPitch pitch) noexcept
{
    const PatternData* pd = installed(w.scene, w.pattern);
    if (ownGrid(pd, track) || (stretchMask(w) & (1u << track)))
        return recordOwn(track, velocity, hitPpq, w, *pd, current, origin, pitch); // POLYMETER
    const int len = pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength;
    const double steps = (hitPpq - w.start) / kStepPpq;
    // Before the run's first step (the count-in's end, the sub-frame before a RESTART boundary): quantised as the end
    // of a "pass −1", kept only when it lands on step 1 (wrapped); up to one step early. In a later pass a hit before
    // the pass start (heard before the wrap, taken after it) is the previous pass's: the grid continues.
    const bool early = steps < 0.0 && w.first;
    if (early && steps < -1.0)
        return -1;
    const double passBase = early ? -static_cast<double>(len) : std::floor(steps / len) * len;
    const double pos = steps - passBase; // 0 ≤ pos < len
    const double swingSteps = swing_ / kStepPpq;
    const int grid48 = gridIn48ths(quantize_, len);
    const auto q = quantizeHit(pos, len, grid48, swingSteps);
    if (early && ! q.wrapped)
        return -1; // closer to the count-in than to step 1: nothing to record into

    // When does the stored trigger play? (in steps from this pass's start; a wrapped one in the next pass)
    const bool offsetLocked = q.offset48 != 0; // the recorder writes an OFF SET lock only for a non-zero offset
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const int off = offsetLocked ? q.offset48 : offsets[static_cast<std::size_t>(track)];
    const double plays = (q.wrapped ? len : 0) + q.step + ((q.step & 1) != 0 ? swingSteps : 0.0) +
                         static_cast<double>(off) / kOffsetsPerStep;
    // DRIFT and GROOVE can play it later than that (timingReach): treat it as still to come.
    const auto& gen = generative(w.scene, track);
    const double moves = (genOffGrid_[static_cast<std::size_t>(w.scene)] >> track & 1u) == 0 ? 0.0
                         : timingReach(gen);
    // (early: a negative offset never plays in pass 0)
    if (current && plays + moves > pos + 1e-9 && ! (early && plays < len))
    {
        const long long n = static_cast<long long>(passBase) + q.step + (q.wrapped ? len : 0); // its grid index
        const long long pass = w.pass + floorDiv(n, len);
        suppressed_ = true;
        if (pass == supBase_)
            suppress_[static_cast<std::size_t>(track)][q.step] = true;
        else if (pass == supBase_ + 1)
            suppressNext_[static_cast<std::size_t>(track)][q.step] = true;
    }
    const double played = pos - (q.wrapped ? len : 0) - q.step - ((q.step & 1) != 0 ? swingSteps : 0.0);
    push(EngineEvent::Kind::RecordedHit, track, q.step, velocity, q.offset48, origin, pitch, w.scene, w.pattern,
         grid48 <= 1 ? played : static_cast<double>(q.offset48) / kOffsetsPerStep, played);
    return q.step;
}
void Sequencer::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    const auto s = static_cast<std::size_t>(scene & kSceneMask);
    a &= kTrackMask;
    b &= kTrackMask;
    if (a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    std::swap(trackOffset_[s][i], trackOffset_[s][j]);
    offsetTracks_[s] = exchangeBits(offsetTracks_[s], a, b);
    std::swap(gate_[s][i], gate_[s][j]);
    std::swap(condition_[s][i], condition_[s][j]);
    std::swap(prob_[s][i], prob_[s][j]);
    performance_.reset();
    std::swap(gen_[s][i], gen_[s][j]);
    unarranged_ |= 1u << s;
    ++kitRevision_;
    ++arrangement_;
    genMine_[s] = exchangeBits(genMine_[s], a, b);
    genEnabled_[s] = exchangeBits(genEnabled_[s], a, b);
    genVoice_[s] = exchangeBits(genVoice_[s], a, b);
    kitVoices_[s] = exchangeBits(kitVoices_[s], a, b);
    genOffGrid_[s] = exchangeBits(genOffGrid_[s], a, b);
    genDrums_[s] = exchangeBits(genDrums_[s], a, b);
    genRests_[s] = exchangeBits(genRests_[s], a, b);
    genAhead_ = static_cast<std::uint16_t>(exchangeBits(genAhead_, a, b));
    genPassed_ = static_cast<std::uint16_t>(exchangeBits(genPassed_, a, b));
    ++rowRevision_;
    genPending_ = static_cast<std::uint16_t>(exchangeBits(genPending_, a, b));
    // GENERATE's kept decisions go with the settings they were taken from.
    std::swap(genSteps_[i], genSteps_[j]);
    std::swap(kitMemory_[i], kitMemory_[j]); // the versions the decisions name
    std::swap(randomHalf_[i], randomHalf_[j]);
    std::swap(heardSources_[i], heardSources_[j]);
    if (! live)
        return;
    std::swap(suppress_[i], suppress_[j]);
    std::swap(suppressNext_[i], suppressNext_[j]);
    std::swap(ownSuppress_[i], ownSuppress_[j]);
    aheadTracks_ = exchangeBits(aheadTracks_, a, b);
    std::swap(decided_[i], decided_[j]); // what SHIFT took of the steps goes with them
    ownFirst_ = exchangeBits(ownFirst_, a, b);
    if (srcScene_ == static_cast<int>(s)) // FOLLOW ACTIONS: the steps each track plays move with it
    {
        std::swap(src_[i], src_[j]);
        std::swap(srcNext_[i], srcNext_[j]);
        std::swap(srcOrigin_[i], srcOrigin_[j]);
        std::swap(decidedSrc_[i], decidedSrc_[j]);
        srcMask_ = exchangeBits(srcMask_, a, b);
    }
    for (int k = 0; k < numOffs_; ++k) // the heap orders by time only: renaming tracks keeps it valid
    {
        auto& o = offs_[static_cast<std::size_t>(k)];
        o.track = static_cast<std::uint8_t>(exchangedTrack(o.track, a, b));
    }
    for (auto it = offs_.end() - stoppedOffs_; it != offs_.end(); ++it)
        it->track = static_cast<std::uint8_t>(exchangedTrack(it->track, a, b));
    for (auto& k : heldKeys_)
        if (k.noteId != notes::kNoNote && k.scene == scene)
            k.track = static_cast<std::uint8_t>(exchangedTrack(k.track, a, b));
}
} // namespace engine::seq
