#include "engine/seq/ChainPlayer.h"

#include <cmath>

namespace engine::seq
{
namespace
{
constexpr double kEps = 1e-9; // as ScenePatternSwitcher.cpp: double rounding of exact grid positions

int entryOf(const ChainPlan& plan, int pattern) noexcept // the pattern's first entry, −1 = not in the chain
{
    const int n = plan.length > kMaxChain ? kMaxChain : plan.length;
    for (int i = 0; i < n; ++i)
        if (plan.patterns[static_cast<std::size_t>(i)] == pattern)
            return i;
    return -1;
}
} // namespace

void ChainPlayer::reset() noexcept
{
    plan_ = nullptr;
    index_ = waiting_ = next_ = resume_ = detour_ = -1;
    active_ = suspended_ = false;
    advances_ = 0;
}

void ChainPlayer::install(const ChainPlan* plan, const ScenePatternSwitcher& switcher) noexcept
{
    plan_ = plan;
    ++installs_;
    index_ = waiting_ = next_ = resume_ = detour_ = -1;
    active_ = plan != nullptr && plan->length > 0 && plan->scene == switcher.state().scene;
    if (! active_)
        return;
    const SwitchState& st = switcher.state();
    if (st.pendingPattern >= 0)
    {
        if (st.pendingScene == plan->scene && entryOf(*plan, st.pendingPattern) >= 0)
            waiting_ = st.pendingPattern; // the chain's way in: continue from it once it plays
        return; // (a switch queued elsewhere: watch ends the chain)
    }
    index_ = entryOf(*plan, st.pattern); // continue from the current pattern's first entry
}

bool ChainPlayer::patternEndInBlock(const BlockContext& ctx, bool preCount, const ScenePatternSwitcher& sw,
                                           int& frame, double& ppq) noexcept
{
    frame = 0;
    ppq = 0.0;
    if (! ctx.playing || preCount)
        return false; // stopped / counting in: no pattern plays, so none ends
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (ctx.startedThisBlock && p0 <= kEps)
        return false; // PLAY from the top: the first pass starts here
    const double lenQ = static_cast<double>(sw.currentLength()) * kQuartersPerStep;
    if (! (lenQ > 0.0))
        return false;
    // The pass that contains p0 (ScenePatternSwitcher::advance's normalisation, before it runs this block).
    double start = sw.state().patternStartPpq;
    if (p0 >= 0.0 && p0 < start - kEps)
        start -= std::ceil((start - p0) / lenQ - kEps) * lenQ;
    if (p0 >= start + lenQ - kEps)
        start += std::floor((p0 - start) / lenQ + kEps) * lenQ;
    // The switcher's next pass-end boundary (requestAtPassEnd) is p0 itself when p0 sits on the pass start within its
    // tolerance (k = ceil((p0 − start) / lenQ − ε) = 0): the previous block ended exactly on the pattern end.
    const double b = (! ctx.startedThisBlock && p0 - start <= kEps * lenQ) ? start : start + lenQ;
    const double frames = ctx.frames > 0 ? static_cast<double>(ctx.frames) : static_cast<double>(kBlockFrames);
    const double ppqPerFrame = (p1 - p0) / frames;
    if (! (ppqPerFrame > 0.0) || (b - p0) / ppqPerFrame + 1e-6 >= frames)
        return false; // the next block (frame 0) or later
    frame = frameAt(b, p0, ppqPerFrame);
    ppq = b;
    return true;
}

void ChainPlayer::onPatternEnd(ScenePatternSwitcher& sw) noexcept
{
    // watch() passed this block: the chain's scene is current and no switch from elsewhere is queued or happened.
    if (waiting_ >= 0)
        return; // the switch the chain starts with has not landed yet: hold
    if (! sw.switchable())
        return; // SCN-023: switching blocked (SAMPLING / EDIT): hold the current entry
    const ChainPlan& plan = *plan_;
    const SwitchState& st = sw.state();
    const int n = plan.length > kMaxChain ? kMaxChain : plan.length;
    int target = next_;
    if (target >= 0) // SHIFT + a pattern key: that pattern next, the chain kept
    {
        target = takeNext(plan);
        index_ = entryOf(plan, target);
        detour_ = index_ < 0 ? target : -1; // from outside the chain: once, then resume_
    }
    else
    {
        index_ = index_ >= 0 ? (index_ + 1 < n ? index_ + 1 : 0) : (resume_ >= 0 ? resume_ : 0);
        resume_ = detour_ = -1;
        target = plan.patterns[static_cast<std::size_t>(index_)] & (kPatterns - 1);
    }
    ++advances_;
    if (target != st.pattern)
        sw.requestAtPassEnd(st.scene, target); // lands on this block's pass end (see the header)
}

bool ChainPlayer::watch(const ScenePatternSwitcher& sw) noexcept
{
    const ChainPlan& plan = *plan_;
    const SwitchState& st = sw.state();
    if (waiting_ >= 0)
    {
        if (st.scene == plan.scene && st.pendingScene == plan.scene && st.pendingPattern == waiting_)
            return true; // the chain's way in is still queued
        if (st.scene == plan.scene && st.pendingPattern < 0 && st.pattern == waiting_)
        {
            index_ = entryOf(plan, st.pattern); // it plays now: continue from it
            detour_ = index_ < 0 ? st.pattern : -1; // (SHIFT's pattern from outside, stopped: once, then resume_)
            waiting_ = -1;
            return true;
        }
        waiting_ = -1;
    }
    else
    {
        const int expected = index_ >= 0 ? plan.patterns[static_cast<std::size_t>(index_)] : detour_; // −1: any
        if (st.scene == plan.scene && st.pendingPattern < 0 && (expected < 0 || expected == st.pattern))
            return true;
    }
    active_ = false; // another scene, a switch queued from elsewhere, or one that replaced the chain's (SCN-030)
    return false;
}

void ChainPlayer::setNext(int scene, int pattern) noexcept
{
    if (active() && scene == plan_->scene)
        next_ = pattern & (kPatterns - 1);
}

bool ChainPlayer::hasNextOverride(const ScenePatternSwitcher& sw) const noexcept
{
    if (next() < 0 || suspended_ || sw.state().scene != plan_->scene || sw.state().pendingPattern >= 0)
        return false;
    const int expected = waiting_ >= 0 ? waiting_ :
                         index_ >= 0 ? plan_->patterns[static_cast<std::size_t>(index_)] : detour_;
    return expected < 0 || expected == sw.state().pattern;
}

int ChainPlayer::takeNext(const ChainPlan& plan) noexcept
{
    // Taken when it is requested, after watch has seen the chain's way in land, so index_ is the entry playing.
    // One of the chain: index_ follows it. One from outside while another plays (index_ < 0) keeps that one's resume_.
    const int n = plan.length > kMaxChain ? kMaxChain : plan.length;
    const int target = next_;
    next_ = -1;
    if (index_ >= 0 && entryOf(plan, target) < 0)
        resume_ = index_ + 1 < n ? index_ + 1 : 0; // from outside: then the entry after the one playing
    return target;
}

void ChainPlayer::process(const BlockContext& ctx, const BlockBuffers::Timing& timing,
                                 ScenePatternSwitcher& sw, const ChainPlan* plan) noexcept
{
    if (plan != plan_)
        install(plan, sw);
    if (! active() || suspended_ || ! watch(sw))
        return;
    if (next_ >= 0 && ! ctx.playing)
    {
        if (sw.switchable()) // stopped: SHIFT's pattern at once, as a selection; the chain waits for it to land
        {
            waiting_ = takeNext(*plan_);
            sw.request(plan_->scene, waiting_);
        }
        return;
    }
    int frame = 0;
    if (patternEndInBlock(ctx, timing.preCount, sw, frame))
        onPatternEnd(sw);
}
} // namespace engine::seq
