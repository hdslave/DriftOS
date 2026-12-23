#include "engine/seq/Arranger.h"

#include "model/MusicTime.h"

#include <cmath>

namespace engine::seq
{
namespace
{
constexpr double kEps = 1e-9; // quarter notes: as ScenePatternSwitcher.cpp

int roundToInt(float v) noexcept
{
    return static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
}
} // namespace

void Arranger::HeldRow::follow(const model::RowEdit& e) noexcept
{
    if (row < 0)
        return;
    const bool deletes = e.to < 0;
    const bool undoesDeletion = e.from < 0 && e.deletion != 0;
    if (! deleted && e.from == row)
    {
        if (deletes)
        {
            deleted = true;
            deletion = e.deletion;
            above = 0;
        }
        else
            row = e.to;
        return;
    }
    if (deleted && undoesDeletion && e.deletion == deletion)
    {
        row = e.to;
        deleted = false;
        return;
    }
    const std::uint32_t bit = 1u << (e.deletion % 32);
    if (deletes)
        above = e.from < row ? above | bit : above & ~bit;
    if (e.from >= 0 && e.from < row)
        --row;
    // A row put where the deleted one stood takes its place, unless UNDO puts it back above.
    const bool takesPlace = deleted && ! (undoesDeletion && (above & bit) != 0);
    if (e.to >= 0 && (takesPlace ? e.to < row : e.to <= row))
        ++row;
}

void Arranger::reset() noexcept
{
    plan_ = nullptr;
    songMode_ = loop_ = active_ = playing_ = false;
    now_ = jump_ = cue_ = {};
    jumpAtRowEnd_ = false;
    passStart_ = lastPpq_ = 0.0;
    rowBegan_ = startEdge_ = passEnded_ = false;
    rowChanges_ = 0;
}

Arranger::HeldRow Arranger::cued() const noexcept
{
    if (cue_.row < 0 || plan_ == nullptr || cue_.row >= plan_->count)
        return {0};
    return {cue_.row, cue_.passes()};
}

bool Arranger::refusesSwitch(float queueValue) const noexcept
{
    return engaged() && roundToInt(queueValue) >= 0; // cancel / block / unblock (< 0) still pass
}

int Arranger::repeatsOf(int row) const noexcept
{
    const int r = plan_->rows[static_cast<std::size_t>(row)].repeats;
    return r < 1 ? 1 : r;
}

int Arranger::passAfter(const HeldRow& r) const noexcept
{
    const int last = repeatsOf(r.row) - 1;
    return r.done < last ? r.done : last; // its last one: REPEAT was turned below the passes played, or the row holds
}

void Arranger::install(const ArrangementPlan* plan) noexcept
{
    plan_ = plan;
    if (plan == nullptr || plan->count == 0)
    {
        active_ = false;
        jump_ = cue_ = {};
        return;
    }
    for (HeldRow* held : {&now_, &jump_, &cue_})
        for (const auto& e : plan->edits)
            held->follow(e);
    const int count = plan->count > kMaxRows ? kMaxRows : plan->count;
    for (HeldRow* held : {&jump_, &cue_})
        if (held->row >= count && ! held->deleted) // a deleted last row waits for its UNDO
            *held = {};
    if (active_ && now_.row >= count)
    {
        now_.row = count; // the last row, deleted: the song ends (or loops) at the next pattern end
        now_.deleted = true;
    }
}

void Arranger::setSongMode(bool on) noexcept
{
    if (on == songMode_)
        return;
    songMode_ = on;
    if (! on)
    {
        active_ = false; // the current pattern keeps playing (it loops)
        jump_ = {};
    }
}

void Arranger::setLoop(bool on) noexcept
{
    loop_ = on;
}

double Arranger::startFrom(int row, bool playing) noexcept
{
    row = row < 0 ? 0 : row;
    if (plan_ != nullptr && plan_->count > 0)
        row = row >= plan_->count ? plan_->count - 1 : row; // else: kept for its posted plan (install clamps)
    if (active_ && playing)
    {
        jump_ = {row};
        jumpAtRowEnd_ = true;
        return 0.0;
    }
    active_ = false;
    jump_ = {};
    cue_ = {row > 0 ? row : -1};
    return engaged() ? static_cast<double>(plan_->rows[static_cast<std::size_t>(row)].bpm) : 0.0;
}

void Arranger::locate16th(std::int64_t pos) noexcept
{
    if (plan_ == nullptr || plan_->count == 0)
        return;
    const std::int64_t total = plan_->startPpq16[plan_->count];
    pos = pos < 0 ? 0 : (pos >= total ? (total > 0 ? total - 1 : 0) : pos);
    const int row = total > 0 ? plan_->rowAt(pos) : 0;
    const std::int64_t len = plan_->passLength16(row);
    const int done = len > 0 ? static_cast<int>((pos - plan_->startPpq16[static_cast<std::size_t>(row)]) / len) : 0;
    if (active_ && playing_)
    {
        jump_ = {row, done};
        jumpAtRowEnd_ = false;
        return;
    }
    active_ = false;
    cue_ = {row > 0 || done > 0 ? row : -1, done};
}

void Arranger::cue(ScenePatternSwitcher& sw) noexcept
{
    const auto& s = plan_->rows[static_cast<std::size_t>(cued().row)];
    const SwitchState& st = sw.state();
    const bool current = st.scene == s.scene && st.pattern == s.pattern;
    const bool pending = st.pendingScene == s.scene && st.pendingPattern == s.pattern;
    if (current && st.pendingPattern >= 0)
        sw.cancel(); // a request made before song mode came on
    else if (! current && ! pending)
    {
        sw.request(s.scene, s.pattern); // stopped: immediate (SCN-024)
        rowBegan_ = true;               // its tempo (the scene BPM does not govern in song mode)
    }
    if (s.bpm > 0.0f)
        rowBegan_ = true; // a fixed BPM rules while the row is cued (afterSwitch sends it only when it differs)
}

void Arranger::enterRow(ScenePatternSwitcher& sw, int row, int done, double at) noexcept
{
    now_ = {row, done};
    jump_ = {}; // taken, or its row is gone
    passStart_ = at;
    rowBegan_ = true;
    ++rowChanges_;
    const auto& s = plan_->rows[static_cast<std::size_t>(row)];
    sw.requestAtPassEnd(s.scene, s.pattern); // lands on `at` (this block's pass end); the current one = cancel
}

bool Arranger::needsSwitch(const ScenePatternSwitcher& sw, int row) const noexcept
{
    const auto& s = plan_->rows[static_cast<std::size_t>(row)];
    return sw.state().scene != s.scene || sw.state().pattern != s.pattern;
}

bool Arranger::advance(const BlockContext& ctx, const BlockBuffers::Timing& timing,
                               ScenePatternSwitcher& sw) noexcept
{
    rowBegan_ = startEdge_ = passEnded_ = false;
    lastPpq_ = ctx.ppqEnd;
    playing_ = ctx.playing;
    if (! engaged())
    {
        active_ = false;
        return false;
    }
    if (! ctx.playing)
    {
        if (active_ && ctx.ppqStart > kEps)
            return false; // paused: the song holds its row and pass (CONTINUE resumes them)
        if (active_)
        {
            active_ = false; // stopped at the top: PLAY starts from row 1 again
            jump_ = cue_ = {};
        }
        cue(sw);
        return false;
    }
    if (! active_ && ctx.startedThisBlock)
    {
        // PLAY (from the top, after a pre-count) or CONTINUE: the cued row, which the stopped switcher already plays.
        active_ = true;
        startEdge_ = true;
        now_ = cued();
        cue_ = {};
        passStart_ = ctx.ppqStart > 0.0 ? ctx.ppqStart : 0.0; // provisional: afterSwitch reads the switcher's
        rowBegan_ = true;
        ++rowChanges_;
        const auto& s = plan_->rows[static_cast<std::size_t>(now_.row)];
        sw.request(s.scene, s.pattern); // apply the cue on the start boundary and replace any earlier request
    }
    if (! active_ && sw.state().pendingPattern >= 0)
        sw.cancel(); // song mode came on while playing: a request made before it does not land first
    int frame = 0;
    double at = 0.0;
    if (! ChainPlayer::patternEndInBlock(ctx, timing.preCount, sw, frame, at))
        return false;
    if (! active_)
    {
        // Song mode came on while playing: the cued row from this pattern end.
        passEnded_ = true;
        active_ = true;
        const auto first = cued();
        enterRow(sw, first.row, first.done, at);
        cue_ = {};
        return false;
    }
    return onPatternEnd(sw, at);
}

bool Arranger::onPatternEnd(ScenePatternSwitcher& sw, double at) noexcept
{
    passEnded_ = true;
    if (! active_ || plan_ == nullptr || plan_->count == 0)
        return false;
    ++now_.done;
    const bool rowEnds = now_.deleted || now_.done >= repeatsOf(now_.row);
    const bool jumping = jump_.row >= 0 && jump_.row < plan_->count && (! jumpAtRowEnd_ || rowEnds);
    if (! jumping && ! rowEnds)
    {
        passStart_ = at; // the next pass of the same row: the pattern wraps on `at`
        const auto& s = plan_->rows[static_cast<std::size_t>(now_.row)];
        if (needsSwitch(sw, now_.row))
            sw.requestAtPassEnd(s.scene, s.pattern); // the row was edited while playing
        return false;
    }
    int next = jumping ? jump_.row : (now_.deleted ? now_.row : now_.row + 1);
    if (next >= plan_->count)
    {
        if (! loop_)
        {
            active_ = false; // ARR-005 stop (default): the caller stops the transport
            jump_ = cue_ = {};
            return true;
        }
        next = 0; // ARR-005 loop
    }
    if (! sw.switchable() && needsSwitch(sw, next))
    {
        passStart_ = at; // SCN-023: switching is blocked (SAMPLING / EDIT): the row holds, one pass at a time
        return false;
    }
    enterRow(sw, next, jumping ? jump_.passes() : 0, at);
    return false;
}

bool Arranger::settle(const BlockContext& ctx, const BlockBuffers::Timing& timing,
                              double tempoBefore, double tempoNow, double& tempo) noexcept
{
    (void) ctx;
    if (startEdge_ && ! passEnded_)
        passStart_ = timing.patternStartPpq; // the pass the switcher started on the start edge
    if (! rowBegan_ || ! engaged())
        return false;
    const float bpm = plan_->rows[static_cast<std::size_t>(active_ ? now_.row : cued().row)].bpm;
    // ARR-002 / ARR-006: a fixed BPM steps; "--" keeps the tempo in force before the row (also against a scene BPM
    // the switcher applied at this switch, SCN-004).
    const double target = bpm > 0.0f
        ? model::musictime::clampBpm(static_cast<double>(bpm), model::musictime::kMinArrangementBpm) : tempoBefore;
    if (! (target > 0.0) || target == tempoNow)
        return false;
    tempo = target;
    return true;
}

RowState Arranger::playing() const noexcept
{
    RowState s;
    s.cued = static_cast<std::int16_t>(cued().row);
    if (active_ && now_.deleted)
        s.remaining = 1; // its last pass, of no row in the list
    else if (active_ && plan_ != nullptr && plan_->count > 0)
    {
        s.row = static_cast<std::int16_t>(now_.row);
        s.repeats = static_cast<std::uint8_t>(repeatsOf(now_.row));
        s.remaining = static_cast<std::uint8_t>(s.repeats - passAfter(now_));
    }
    return s;
}

std::int64_t Arranger::songPositionAt(double ppq) const noexcept
{
    if (plan_ == nullptr || plan_->count == 0)
        return 0;
    if (active_ && now_.deleted)
        return plan_->startPpq16[static_cast<std::size_t>(now_.row)]; // where the song goes on
    const HeldRow r = active_ ? now_ : cued();
    const std::int64_t base =
        plan_->startPpq16[static_cast<std::size_t>(r.row)] + passAfter(r) * plan_->passLength16(r.row);
    if (! active_)
        return base;
    // Sixteenths into the pass (negative just before a pass end inside this block: the previous pass's tail).
    const std::int64_t into =
        static_cast<std::int64_t>(std::floor((ppq - passStart_) / model::musictime::kQuartersPerStep + 1e-6));
    const std::int64_t pos = base + into;
    const std::int64_t last = plan_->startPpq16[plan_->count] - 1;
    return pos < 0 ? 0 : (pos > last ? last : pos);
}
} // namespace engine::seq
