// FOLLOW ACTIONS on the audio thread (ported from tristantinus's SP-16 APP, its own design): see FollowPlayer.h.
#include "engine/seq/FollowPlayer.h"

namespace engine::seq
{
namespace
{
// Patterns of `scene` with a trigger (on `track`, or on any track for −1).
std::uint16_t patternsWithSteps(const Sequencer& seq, int scene, int track) noexcept
{
    std::uint16_t m = 0;
    for (int p = 0; p < kPatterns; ++p)
        if (const auto* d = seq.installed(scene, p))
            if (track < 0 ? d->tracksWithSteps != 0 : (d->tracksWithSteps >> track & 1u) != 0)
                m = static_cast<std::uint16_t>(m | (1u << p));
    return m;
}
std::uint16_t scenesWithSteps(const Sequencer& seq) noexcept
{
    std::uint16_t m = 0;
    for (int s = 0; s < kScenes; ++s)
        if (patternsWithSteps(seq, s, -1) != 0)
            m = static_cast<std::uint16_t>(m | (1u << s));
    return m;
}
} // namespace

void FollowPlayer::restart() noexcept
{
    scene_ = pattern_ = -1;
    plays_ = scenePlays_ = chainCycles_ = 0;
    sceneBars_ = 0.0;
    chainSeen_ = 0;
    trackPlays_.fill(0);
    src_.fill(-1);
}

bool FollowPlayer::process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ScenePatternSwitcher& sw,
                           ChainPlayer& chain, bool arrangerEngaged, Sequencer& seq) noexcept
{
    if (! ctx.playing || arrangerEngaged)
    {
        if (running_ && arrangerEngaged)
            seq.clearTrackSources(); // song mode: every track is back on its own steps
        running_ = false;            // stopped / song mode: the next pass is counted from 1
        return false;
    }
    if (ctx.startedThisBlock || ! running_)
    {
        restart();
        seq.clearTrackSources(); // a restart without a stop (MIDI clock START) too
        running_ = true;
    }
    if (sw.state().scene != scene_ || sw.state().pattern != pattern_)
        enter(sw.state().scene, sw.state().pattern); // another pattern plays, even one that never ends a pass
    int frame = 0;
    double at = 0.0;
    if (! ChainPlayer::patternEndInBlock(ctx, timing.preCount, sw, frame, at))
        return false;
    return onPassEnd(sw, chain, seq, at);
}

void FollowPlayer::enter(int scene, int pattern) noexcept
{
    if (scene != scene_)
    {
        scenePlays_ = 0;
        sceneBars_ = 0.0;
    }
    plays_ = 0;
    trackPlays_.fill(0);
    src_.fill(-1); // every track is back on its own steps (as in the sequencer)
    scene_ = scene;
    pattern_ = pattern;
}

bool FollowPlayer::stop(ChainPlayer& chain, Sequencer& seq, double at) noexcept
{
    chain.end();
    seq.fenceAt(at);
    ++actions_;
    return true;
}

bool FollowPlayer::onPassEnd(ScenePatternSwitcher& sw, ChainPlayer& chain, Sequencer& seq, double at) noexcept
{
    const SwitchState& st = sw.state();
    const int scene = st.scene, pattern = st.pattern;
    // The pass that ended: another pattern or scene than the last one counted starts its counts again.
    if (scene != scene_ || pattern != pattern_)
        enter(scene, pattern);
    ++plays_;
    ++scenePlays_;
    for (auto& n : trackPlays_)
        ++n;
    const double passBars = static_cast<double>(sw.currentLength()) * kQuartersPerStep / kQuartersPerBar;
    const double barsBefore = sceneBars_;
    sceneBars_ += passBars;
    const ChainPlan* plan = chain.active() ? chain.plan() : nullptr;
    const bool inChain = plan != nullptr && plan->scene == scene && plan->length > 0;
    if (const auto seen = plan != nullptr ? chain.installs() : 0u; seen != chainSeen_)
    {
        chainCycles_ = 0;
        chainSeen_ = seen;
    }
    if (st.pendingScene >= 0 || st.pendingPattern >= 0 || ! sw.switchable())
        return false; // the user's request goes first; switching is blocked
    if (chain.hasNextOverride(sw))
        return false; // SHIFT + pattern is handled by the chain at this boundary, even on a repeat.

    // 1. SCENE
    const auto& sr = sceneRules_[static_cast<std::size_t>(scene)];
    if (sr.on() && (sr.bars ? follow::firesOnBars(sr, barsBefore, passBars, rng_)
                            : follow::firesOnPlay(sr, scenePlays_, rng_)))
    {
        if (sr.action == model::FollowAction::Stop)
            return stop(chain, seq, at);
        const int t = follow::pick(sr, follow::single(scene), scenesWithSteps(seq), rng_);
        if (t >= 0 && t != scene)
        {
            chain.end();
            sw.requestAtPassEnd(t, pattern);
            ++actions_;
            return false;
        }
    }

    // 2. PATTERN (a chain counts as one)
    const auto* pd = seq.installed(scene, pattern);
    model::FollowRule pr = pd != nullptr ? pd->follow : model::FollowRule {};
    follow::From from = follow::single(pattern);
    long long plays = plays_;
    bool decide = true;
    if (inChain)
    {
        const int n = plan->length > kMaxChain ? kMaxChain : plan->length;
        decide = chain.index() == n - 1; // the pass that ended is the chain's last entry: one cycle done
        if (decide)
        {
            from.first = plan->patterns[0] & (kPatterns - 1);
            from.last = plan->patterns[static_cast<std::size_t>(n - 1)] & (kPatterns - 1);
            from.set = 0;
            for (int i = 0; i < n; ++i)
                from.set = static_cast<std::uint16_t>(from.set | (1u << (plan->patterns[static_cast<std::size_t>(i)] &
                                                                         (kPatterns - 1))));
            const auto* fp = seq.installed(scene, from.first);
            pr = fp != nullptr ? fp->follow : model::FollowRule {};
            plays = ++chainCycles_;
        }
    }
    if (decide && pr.on() && follow::firesOnPlay(pr, plays, rng_))
    {
        if (pr.action == model::FollowAction::Stop)
            return stop(chain, seq, at);
        const int t = follow::pick(pr, from, patternsWithSteps(seq, scene, -1), rng_);
        if (t >= 0 && (inChain || t != pattern))
        {
            chain.end();
            if (t != pattern)
                sw.requestAtPassEnd(scene, t);
            ++actions_;
            return false;
        }
    }
    if (inChain)
        return false; // chains: no track rules

    // 3. TRACKS: the rule of the pattern each track plays now
    auto next = src_;
    bool any = false;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        const int k = src_[i] < 0 ? pattern : src_[i];
        const auto* kp = seq.installed(scene, k);
        if (kp == nullptr)
            continue;
        const auto& tr = kp->trackFollow[i];
        if (! tr.on() || tr.action == model::FollowAction::Stop || ! follow::firesOnPlay(tr, trackPlays_[i], rng_))
            continue;
        const int g = follow::pick(tr, follow::single(k), patternsWithSteps(seq, scene, t), rng_);
        if (g < 0 || g == k)
            continue;
        next[i] = static_cast<std::int8_t>(g == pattern ? -1 : g);
        trackPlays_[i] = 0; // the new steps count from 1
        any = true;
    }
    if (any)
    {
        src_ = next;
        seq.setTrackSources(scene, pattern, src_, at);
        ++actions_;
    }
    return false;
}
} // namespace engine::seq
